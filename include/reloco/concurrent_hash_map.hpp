// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file concurrent_hash_map.hpp
 * @brief A hash map that many threads use at once: looking up takes no lock, and writers seldom wait for each other.
 *
 * @code
 * reloco::epoch_collector collector;                       // see epoch_reclaim.hpp
 * reloco::concurrent_hash_map<user_id, session> sessions(collector);
 * // each thread:
 * auto thread = collector.try_register();
 * {
 *   const auto pin = thread->pin();
 *   if (const auto s = sessions.find(pin, id)) use(*s);    // a reference, good until pin ends
 *   auto s = sessions.try_get_or_insert_with(pin, id, [&]() noexcept { return open_session(id); });
 *   auto n = sessions.try_update(pin, id, [](const session &old) noexcept { return next_of(old); });
 * }
 * auto added = sessions.try_insert(id, std::move(s));      // already_exists if there is one
 * sessions.erase(id);
 * @endcode
 *
 * A value never changes once it is in the map, as others may be looking at it. It is replaced by a new one, and the
 * old one is freed by the collector once nobody can be reading it. For values that change in place, let `V` be an
 * atomic or a `guarded_mutex`. `K` and `V` must be Send and Sync, and borrow nothing.
 *
 * Every operation is `const`: the map is made to be shared. It has @p Shards parts, each with a lock for its writers.
 * While one is held no memory is allocated, no value destroyed and no function of yours called, but `Hash` and
 * `Equal`. When a part is full its writer moves the links to a larger table meanwhile; readers do not notice.
 *
 * `for_each`, `size` and `clear` see the parts one after the other. What others change meanwhile may be seen or not.
 *
 * If others choose the keys, use a `Hash` that they cannot foresee: `keyed_hash.hpp`. For integers that are close
 * together `radix_map.hpp` needs less memory; for a table that rarely changes, see `arc_swap.hpp`.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "cache_line.hpp"
#include "epoch_reclaim.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hash.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "mutex.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "send_sync.hpp"
#include "sync_atomic.hpp"
#include "unique_lock.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <new>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

/** @brief A place in a table. The hash is written once, before the first entry can be seen. */
struct concurrent_slot {
  sync_atomic<std::size_t> hash{0};
  RELOCO_UNSAFE("null: never used; the table itself: its entry was erased; else an entry that the map owns")
  sync_atomic<epoch_retired *> entry{nullptr};
};

/** @brief The places of one part of a map, right after this header. */
struct concurrent_table : epoch_retired {
  explicit concurrent_table(std::size_t places) noexcept : mask(places - 1) {}

  std::size_t mask;    // their number, a power of two, less 1
  std::size_t used{0}; // places with a hash; only for writers

  [[nodiscard]] RELOCO_UNSAFE("callers pass at <= mask, of a table that try_make made") const concurrent_slot &slot(
      std::size_t at) const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("this function's contract; the slots begin at the end of the header, whose alignment suits them") {
      return *std::launder(reinterpret_cast<const concurrent_slot *>(this + 1) + at);
    }
  }
  [[nodiscard]] RELOCO_UNSAFE("callers pass at <= mask, of a table that try_make made")
      concurrent_slot &slot(std::size_t at) noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("this function's contract; the slots begin at the end of the header, whose alignment suits them") {
      return *std::launder(reinterpret_cast<concurrent_slot *>(this + 1) + at);
    }
  }

  /** @brief A table for @p places, a power of two, which `destroy` frees. */
  [[nodiscard]] static result<concurrent_table *> try_make(std::size_t places, allocator_ref alloc) noexcept {
    const auto slots = checked_mul(places, sizeof(concurrent_slot));
    const auto size = slots ? checked_add(*slots, sizeof(concurrent_table)) : slots;
    if (!size) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_UNSAFE("a fresh block with room for the header and its slots, which are all made here") {
      auto block = alloc.allocate(*size, alignof(concurrent_table));
      if (!block) {
        return reloco::unexpected(block.error());
      }
      auto *const made = ::new (block->ptr) concurrent_table(places);
      auto *const first = reinterpret_cast<concurrent_slot *>(made + 1);
      for (std::size_t i = 0; i < places; ++i) {
        ::new (static_cast<void *>(first + i)) concurrent_slot();
      }
      made->destroy = &free;
      return made;
    }
  }

private:
  RELOCO_UNSAFE("callers pass a table from alloc that nothing refers to, once")
  static void free(epoch_retired &retired, allocator_ref alloc) noexcept {
    RELOCO_UNSAFE("this function's contract; the slots own nothing") {
      auto &table = static_cast<concurrent_table &>(retired);
      const std::size_t mask = table.mask;
      for (std::size_t i = 0; i <= mask; ++i) {
        table.slot(i).~concurrent_slot();
      }
      table.~concurrent_table();
      // As large as try_make found it to be.
      alloc.deallocate(&table,
                       saturating_sum(sizeof(concurrent_table), saturating_product(mask + 1, sizeof(concurrent_slot))));
    }
  }
};
static_assert(alignof(concurrent_table) >= alignof(concurrent_slot), "the slots begin where the header ends");

} // namespace detail

/** @brief A map from `K` to `V` for many threads; see the file comment. */
template <typename K, typename V, typename Hash = reloco::hash<K>, typename Equal = std::equal_to<>,
          std::size_t Shards = 16>
class RELOCO_POINTER concurrent_hash_map : private detail::requires_explicit_send_sync {
  static_assert(std::is_nothrow_move_constructible_v<K> && std::is_nothrow_move_constructible_v<V>,
                "concurrent_hash_map: K and V must be nothrow move constructible");
  static_assert(Shards != 0 && (Shards & (Shards - 1)) == 0, "concurrent_hash_map: Shards must be a power of two");

public:
  using key_type = K;
  using mapped_type = V;

  /** @brief An empty map; allocates nothing. It takes its memory from the allocator of @p collector. */
  explicit concurrent_hash_map(const epoch_collector &collector RELOCO_LIFETIMEBOUND, Hash hash = Hash(),
                               Equal equal = Equal()) noexcept
      : collector_(collector), hash_(std::move(hash)), equal_(std::move(equal)) {
    static_assert(is_send_v<K> && is_sync_v<K> && is_send_v<V> && is_sync_v<V>,
                  "concurrent_hash_map: other threads read the keys and values and may destroy them, so they must be "
                  "Send and Sync (see send_sync.hpp)");
  }
  concurrent_hash_map(const concurrent_hash_map &) = delete;
  concurrent_hash_map &operator=(const concurrent_hash_map &) = delete;

  /** @brief Frees everything at once: what the map returned borrows it, so nobody can be reading. */
  ~concurrent_hash_map() {
    for (shard &s : shards_) {
      table *const last = s.now.load(std::memory_order_acquire);
      if (last != nullptr) {
        RELOCO_UNSAFE("the map owns the table and its entries, and no reference to them is left") {
          for (std::size_t i = 0; i <= last->mask; ++i) {
            detail::epoch_retired *const e = last->slot(i).entry.load(std::memory_order_relaxed);
            if (e != nullptr && e != last) {
              e->destroy(*e, collector_.alloc_);
            }
          }
          last->destroy(*last, collector_.alloc_);
        }
      }
    }
  }

  /** @brief The value of @p key, if any, for as long as @p pin lives. @p pin must be of the map's collector. @p key is
   * a `K`, or what `Hash` and `Equal` take in its place. */
  template <typename Q>
  [[nodiscard]] optional<const V &> find(const epoch_pin &pin RELOCO_LIFETIMEBOUND,
                                         const Q &key) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(pin.belongs_to(collector_), "concurrent_hash_map::find: pin of another collector");
    const std::size_t hash = hash_of(key);
    RELOCO_UNSAFE("the thread was pinned before these loads, so nothing they give is freed while pin lives") {
      const node *const found = look_up(shard_of(hash).now.load(std::memory_order_seq_cst), hash, key);
      if (found == nullptr) {
        return nullopt;
      }
      return epoch_pin::keep(pin, found->value.value);
    }
  }
  template <typename Q> optional<const V &> find(const epoch_pin &, const Q &) const && = delete;

  template <typename Q> [[nodiscard]] bool contains(const epoch_pin &pin, const Q &key) const noexcept {
    return find(pin, key).has_value();
  }

  /** @brief Adds @p value; `already_exists` if @p key has one. Otherwise fails only to allocate. */
  [[nodiscard]] result<void> try_insert(K key RELOCO_REQUIRE_STATIC, V value RELOCO_REQUIRE_STATIC) const noexcept {
    return put(std::move(key), std::move(value), false);
  }
  /** @brief Adds @p value, or replaces the one that @p key has. Fails only to allocate. */
  [[nodiscard]] result<void> try_insert_or_assign(K key RELOCO_REQUIRE_STATIC,
                                                  V value RELOCO_REQUIRE_STATIC) const noexcept {
    return put(std::move(key), std::move(value), true);
  }
  /**
   * @brief The value of @p key, or else what @p make returns, a `V` or a `result<V>`, which is added first. If another
   * thread adds one meanwhile, that one stays and is returned: all threads get the same.
   */
  template <typename Make>
  [[nodiscard]] result<const V &> try_get_or_insert_with(const epoch_pin &pin RELOCO_LIFETIMEBOUND,
                                                         K key RELOCO_REQUIRE_STATIC,
                                                         Make &&make) const & noexcept RELOCO_LIFETIMEBOUND {
    if (const auto found = find(pin, key); found.has_value()) {
      return *found;
    }
    result<V> value = std::invoke(make);
    if (!value) {
      return reloco::unexpected(value.error());
    }
    const std::size_t hash = hash_of(key);
    fresh added(collector_.alloc_);
    RELOCO_RETURN_IF_ERROR(added.make(std::move(key), std::move(*value)));
    RELOCO_UNSAFE("the thread was pinned before the entry was linked or found, so it is not freed while pin lives") {
      result<const node *> kept = link(hash, added, [](const node *old) noexcept { return old == nullptr; });
      if (!kept) {
        return reloco::unexpected(kept.error());
      }
      return epoch_pin::keep(pin, (*kept)->value.value);
    }
  }
  template <typename Make> result<const V &> try_get_or_insert_with(const epoch_pin &, K, Make &&) const && = delete;

  /**
   * @brief Replaces the value of @p key with what @p f makes of it: `f(const V &)` returns a `V` or a `result<V>`. If
   * someone replaces the value meanwhile, @p f runs again on the newer one. `not_found` if there is none.
   */
  template <typename F>
  [[nodiscard]] result<void> try_update(const epoch_pin &pin, const K &key, F &&f) const noexcept {
    static_assert(std::is_nothrow_copy_constructible_v<K>,
                  "concurrent_hash_map::try_update: the new entry has a copy of the key");
    RELOCO_ASSERT(pin.belongs_to(collector_), "concurrent_hash_map::try_update: pin of another collector");
    const std::size_t hash = hash_of(key);
    for (;;) {
      RELOCO_UNSAFE("the thread was pinned before these loads, so what they give is not freed, nor its address used "
                    "again, while pin lives") {
        const node *const seen = look_up(shard_of(hash).now.load(std::memory_order_seq_cst), hash, key);
        if (seen == nullptr) {
          return reloco::unexpected(error::not_found);
        }
        result<V> value = std::invoke(f, seen->value.value);
        if (!value) {
          return reloco::unexpected(value.error());
        }
        fresh added(collector_.alloc_);
        RELOCO_RETURN_IF_ERROR(added.make(K(key), std::move(*value)));
        RELOCO_RETURN_IF_ERROR(link(hash, added, [seen](const node *old) noexcept { return old == seen; }));
        if (!added.has()) {
          return {};
        }
      }
    }
  }

  /** @brief Removes @p key; whether it was there. */
  template <typename Q> bool erase(const Q &key) const noexcept {
    return erase_if(key, [](const V &) noexcept { return true; });
  }
  /** @brief Removes @p key if `test(const V &)` says so of its value; whether it did. @p test runs with a lock held,
   * so it must not use the map. */
  template <typename Q, typename Test> bool erase_if(const Q &key, Test &&test) const noexcept {
    const std::size_t hash = hash_of(key);
    const shard &s = shard_of(hash);
    node *dead = nullptr;
    {
      const unique_lock<mutex> locked(s.lock);
      RELOCO_UNSAFE("the lock is held, so the table and its entries stay") {
        table *const now = s.now.load(std::memory_order_relaxed);
        if (now == nullptr) {
          return false;
        }
        const place at = place_of(*now, hash, key);
        if (at.found == nullptr || !std::invoke(test, std::as_const(at.found->value.value))) {
          return false;
        }
        dead = at.found;
        now->slot(at.index).entry.store(now, std::memory_order_seq_cst);
        s.size.fetch_sub(1, std::memory_order_relaxed);
      }
    }
    RELOCO_UNSAFE("this thread unlinked it, and no other can do that again") { collector_.retire(*dead); }
    return true;
  }
  /** @brief Removes all that are there. */
  void clear() const noexcept {
    for (const shard &s : shards_) {
      table *old = nullptr;
      {
        const unique_lock<mutex> locked(s.lock);
        old = s.now.exchange(nullptr, std::memory_order_seq_cst);
        s.size.store(0, std::memory_order_relaxed);
      }
      if (old != nullptr) {
        RELOCO_UNSAFE(
            "this thread unlinked the table and all that it links; it goes last, as its links are read here") {
          for (std::size_t i = 0; i <= old->mask; ++i) {
            detail::epoch_retired *const e = old->slot(i).entry.load(std::memory_order_relaxed);
            if (e != nullptr && e != old) {
              collector_.retire(*e);
            }
          }
          collector_.retire(*old);
        }
      }
    }
  }

  /** @brief Calls `f(const K &, const V &)` for each entry, in no particular order. No lock is held: @p f may change
   * the map. */
  template <typename F> void for_each(const epoch_pin &pin, F &&f) const noexcept {
    RELOCO_ASSERT(pin.belongs_to(collector_), "concurrent_hash_map::for_each: pin of another collector");
    for (const shard &s : shards_) {
      RELOCO_UNSAFE("the thread was pinned before these loads, so nothing they give is freed while pin lives") {
        const table *const now = s.now.load(std::memory_order_seq_cst);
        for (std::size_t i = 0; now != nullptr && i <= now->mask; ++i) {
          const detail::epoch_retired *const e = now->slot(i).entry.load(std::memory_order_seq_cst);
          if (e != nullptr && e != now) {
            const entry &one = static_cast<const node *>(e)->value;
            std::invoke(f, one.key, one.value);
          }
        }
      }
    }
  }

  [[nodiscard]] std::size_t size() const noexcept {
    std::size_t n = 0;
    for (const shard &s : shards_) {
      n += s.size.load(std::memory_order_relaxed);
    }
    return n;
  }
  [[nodiscard]] bool empty() const noexcept { return size() == 0; }

private:
  using table = detail::concurrent_table;
  struct entry {
    entry(K k, V v) noexcept : key(std::move(k)), value(std::move(v)) {}
    K key;
    V value;
  };
  using node = detail::epoch_node<entry>;
  using fresh = detail::epoch_fresh<node>;

  static constexpr std::size_t least_places = 8;

  struct alignas(cache_line_size) shard {
    mutable sync_atomic<table *> now{nullptr}; // changed only under the lock
    mutable sync_atomic<std::size_t> size{0};
    RELOCO_UNSAFE("a lock: it synchronizes itself") mutable mutex lock {};
  };
  struct place {
    std::size_t index;
    node *found; // or null: index is where it could go
  };

  // Many hashes of integers are the integer: spread them over all bits. The high ones choose the shard.
  template <typename Q> [[nodiscard]] std::size_t hash_of(const Q &key) const noexcept {
    std::uint64_t h = static_cast<std::uint64_t>(hash_(key));
    h = (h ^ h >> 32U) * 0x9E3779B97F4A7C15U;
    return static_cast<std::size_t>(h ^ h >> 32U);
  }
  [[nodiscard]] const shard &shard_of(std::size_t hash) const noexcept RELOCO_LIFETIMEBOUND {
    constexpr unsigned digits = std::numeric_limits<std::size_t>::digits;
    if constexpr (Shards == 1) {
      return shards_[0];
    } else {
      return shards_[hash >> (digits - static_cast<unsigned>(trailing_zeros(Shards)))];
    }
  }

  // There is always a place that was never used, so the searches end.
  template <typename Q>
  RELOCO_UNSAFE("callers are pinned, or hold the lock, since before they loaded now")
  [[nodiscard]] const node *look_up(const table *now, std::size_t hash, const Q &key) const noexcept {
    RELOCO_UNSAFE("this function's contract; indexes are masked") {
      if (now == nullptr) {
        return nullptr;
      }
      for (std::size_t at = hash & now->mask;; at = (at + 1) & now->mask) {
        const detail::concurrent_slot &slot = now->slot(at);
        const detail::epoch_retired *const e = slot.entry.load(std::memory_order_seq_cst);
        if (e == nullptr) {
          return nullptr;
        }
        if (e != now && slot.hash.load(std::memory_order_relaxed) == hash) {
          const auto *const candidate = static_cast<const node *>(e);
          if (equal_(candidate->value.key, key)) {
            return candidate;
          }
        }
      }
    }
  }
  /** @brief Where @p key is, or can go: a place whose erased entry had the same hash, or one that was never used. The
   * hash of a place never changes, as a reader may have seen its entry and look at the hash later. */
  template <typename Q>
  RELOCO_UNSAFE("callers hold the lock of now's shard")
  [[nodiscard]] place place_of(table &now, std::size_t hash, const Q &key) const noexcept {
    RELOCO_UNSAFE("this function's contract; indexes are masked") {
      optional<std::size_t> room;
      for (std::size_t at = hash & now.mask;; at = (at + 1) & now.mask) {
        detail::concurrent_slot &slot = now.slot(at);
        detail::epoch_retired *const e = slot.entry.load(std::memory_order_relaxed);
        if (e == nullptr) {
          return {room.value_or(at), nullptr};
        }
        if (slot.hash.load(std::memory_order_relaxed) != hash) {
          continue;
        }
        if (e == &now) {
          room = room.value_or(at);
        } else if (auto *const candidate = static_cast<node *>(e); equal_(candidate->value.key, key)) {
          return {at, candidate};
        }
      }
    }
  }

  [[nodiscard]] result<void> put(K key, V value, bool replace) const noexcept {
    const std::size_t hash = hash_of(key);
    fresh added(collector_.alloc_);
    RELOCO_RETURN_IF_ERROR(added.make(std::move(key), std::move(value)));
    RELOCO_UNSAFE("the entry that link returns is not looked at") {
      RELOCO_RETURN_IF_ERROR(link(hash, added, [replace](const node *old) noexcept { return replace || !old; }));
    }
    if (added.has()) {
      return reloco::unexpected(error::already_exists);
    }
    return {};
  }

  /** @brief Links @p added in its place if `may(old)` allows it, where `old` is the entry that its key has, or null;
   * else
   * @p added keeps it. The entry that is there then. Fails only to allocate. */
  template <typename May>
  RELOCO_UNSAFE("callers use the result only if they were pinned before")
  [[nodiscard]] result<const node *> link(std::size_t hash, fresh &added, May may) const noexcept {
    const shard &s = shard_of(hash);
    detail::epoch_fresh<table> larger(collector_.alloc_);
    for (;;) {
      detail::epoch_retired *dead = nullptr;
      const node *now_there = nullptr;
      std::size_t wanted = 0; // places of a larger table
      {
        const unique_lock<mutex> locked(s.lock);
        RELOCO_UNSAFE("the lock is held, so the table and its entries stay; both are complete before they are linked") {
          table *now = s.now.load(std::memory_order_relaxed);
          const std::size_t size = s.size.load(std::memory_order_relaxed);
          if (now == nullptr || now->used > now->mask / 4 * 3) {
            wanted = places_for(size);
            if (larger.has() && larger.peek().mask >= wanted - 1) {
              dead = now;
              now = larger.take();
              if (dead != nullptr) {
                move_links(static_cast<const table &>(*dead), *now);
              }
              s.now.store(now, std::memory_order_seq_cst);
              wanted = 0;
            }
          }
          if (wanted == 0) {
            const place at = place_of(*now, hash, added.peek().value.key);
            now_there = at.found;
            if (may(at.found)) {
              detail::concurrent_slot &slot = now->slot(at.index);
              if (at.found == nullptr) {
                now->used += slot.entry.load(std::memory_order_relaxed) == nullptr ? 1U : 0U;
                slot.hash.store(hash, std::memory_order_relaxed);
                s.size.store(size + 1, std::memory_order_relaxed);
              }
              node *const taken = added.take();
              slot.entry.store(taken, std::memory_order_seq_cst);
              now_there = taken;
              if (at.found != nullptr) {
                at.found->next = dead; // a table goes with it
                dead = at.found;
              }
            }
          }
        }
      }
      RELOCO_UNSAFE("this thread unlinked them, and no other can do that again") {
        while (dead != nullptr) {
          detail::epoch_retired &one = *dead;
          dead = one.next;
          collector_.retire(one);
        }
      }
      if (wanted == 0) {
        return now_there;
      }
      // Without the lock, so another writer may do it first, or fill the table further.
      RELOCO_UNSAFE("the table is new, and from the same allocator") {
        RELOCO_RETURN_IF_ERROR(larger.adopt(table::try_make(wanted, collector_.alloc_)));
      }
    }
  }
  // So that half of it is free: those that were erased are left behind.
  [[nodiscard]] static std::size_t places_for(std::size_t size) noexcept {
    std::size_t places = least_places;
    while (places / 2 <= size && places <= std::numeric_limits<std::size_t>::max() / 2) {
      places = saturating_product(places, std::size_t{2});
    }
    return places;
  }
  RELOCO_UNSAFE("callers hold the lock of from's shard; to is empty and has more places than from has entries")
  static void move_links(const table &from, table &to) noexcept {
    RELOCO_UNSAFE("this function's contract; indexes are masked") {
      for (std::size_t i = 0; i <= from.mask; ++i) {
        detail::epoch_retired *const e = from.slot(i).entry.load(std::memory_order_relaxed);
        if (e == nullptr || e == &from) {
          continue;
        }
        const std::size_t hash = from.slot(i).hash.load(std::memory_order_relaxed);
        std::size_t at = hash & to.mask;
        while (to.slot(at).entry.load(std::memory_order_relaxed) != nullptr) {
          at = (at + 1) & to.mask;
        }
        to.slot(at).hash.store(hash, std::memory_order_relaxed);
        to.slot(at).entry.store(e, std::memory_order_relaxed);
        ++to.used;
      }
    }
  }

  const epoch_collector &collector_;
  Hash hash_;
  Equal equal_;
  array<shard, Shards> shards_{};
};

template <typename K, typename V, typename H, typename E, std::size_t S>
struct RELOCO_UNSAFE("links are atomic, writers hold a lock, and what they take out is freed only when no thread can "
                     "read it") is_sync<concurrent_hash_map<K, V, H, E, S>>
    : std::bool_constant<is_send_v<K> && is_sync_v<K> && is_send_v<V> && is_sync_v<V> && is_sync_v<H> && is_sync_v<E>> {
};
template <typename K, typename V, typename H, typename E, std::size_t S>
struct is_send<concurrent_hash_map<K, V, H, E, S>> : std::false_type {};

} // namespace reloco
