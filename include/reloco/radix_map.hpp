// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file radix_map.hpp
 * @brief A sparse map from integers to values that threads read without a lock (Linux's XArray).
 *
 * @code
 * reloco::epoch_collector collector;
 * reloco::radix_map<page> cache(collector);
 * (void)cache.try_insert(index, std::move(p));
 *
 * auto handle = collector.try_register();           // once for each thread (epoch_reclaim.hpp)
 * {
 *   const auto guard = handle->pin();
 *   if (const auto found = cache.find(guard, index)) use(*found);        // valid until guard ends
 *   for (auto e = cache.next(guard, first); e && e->key <= last; e = cache.next(guard, e->key + 1)) use(*e->value);
 * }
 * @endcode
 *
 * For keys that come in groups, such as page numbers, file offsets and handles: a tree of nodes with 64 places, as deep
 * as the largest key needs. Looking a key up takes one step for each 6 bits. Neighbours share a node; a key far from
 * all others costs a node for each step, some 550 bytes each, so a hash map suits scattered keys better.
 *
 * Every operation is `const`: the map is made to be shared. Readers never wait. Writers wait for each other, but no
 * memory is allocated, no value destroyed, and nothing freed, while they do. What is removed or replaced is freed by
 * the collector once nobody can be reading it, so `T` must be Send and Sync, and borrow nothing. All memory comes from
 * the collector's allocator.
 */

#include "array.hpp"
#include "default_allocator.hpp"
#include "epoch_reclaim.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "mutex.hpp"
#include "optional.hpp"
#include "send_sync.hpp"
#include "sync_atomic.hpp"
#include "unique_lock.hpp"
#include "value_ref.hpp"

#include <atomic>
#include <cstddef>
#include <limits>
#include <new>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

/** @brief 64 places: for nodes below, or at shift 0 for values (`epoch_node`). */
struct radix_node : epoch_retired {
  static constexpr unsigned bits = 6;
  static constexpr std::size_t places = std::size_t{1} << bits;
  static constexpr unsigned key_bits = static_cast<unsigned>(std::numeric_limits<std::size_t>::digits);
  static constexpr std::size_t max_depth = (key_bits + bits - 1U) / bits;

  unsigned shift{0};   // of the key, for this node's place; constant once the node can be reached
  std::size_t used{0}; // places in use; only for writers
  RELOCO_UNSAFE("null, or what this place links: owned by the map, and freed through its collector")
  array<sync_atomic<epoch_retired *>, places> slots{};

  [[nodiscard]] bool covers(std::size_t key) const noexcept {
    return shift + bits >= key_bits || key >> (shift + bits) == 0;
  }
  [[nodiscard]] std::size_t place_of(std::size_t key) const noexcept { return key >> shift & (places - 1U); }
};

} // namespace detail

/** @brief A sparse map from `std::size_t` to `T`; see the file comment. */
template <typename T> class RELOCO_POINTER radix_map : private detail::requires_explicit_send_sync {
  static_assert(std::is_nothrow_move_constructible_v<T>, "radix_map<T>: T must be nothrow move constructible");

public:
  using key_type = std::size_t;
  using mapped_type = T;

  /** @brief A key and its value, for as long as the guard it was found under. */
  struct RELOCO_POINTER entry {
    std::size_t key;
    value_ref<const T> value;
  };

  /** @brief An empty map; allocates nothing. */
  explicit radix_map(const epoch_collector &collector RELOCO_LIFETIMEBOUND) noexcept : collector_(collector) {
    static_assert(is_send_v<T> && is_sync_v<T>, "radix_map<T>: other threads read the values and may destroy them, so "
                                                "T must be Send and Sync (see send_sync.hpp)");
  }
  radix_map(const radix_map &) = delete;
  radix_map &operator=(const radix_map &) = delete;

  /** @brief Frees everything at once: what the map returned borrows it, so nobody can be reading. */
  ~radix_map() {
    node *const root = root_.load(std::memory_order_acquire);
    if (root == nullptr) {
      return;
    }
    RELOCO_UNSAFE("the map owns the nodes and values, each linked once, and no reference to them is left; no path is "
                  "longer than max_depth") {
      array<node *, node::max_depth> path{};
      path[0] = root;
      root->used = 0; // from here on, the next place to look at
      for (std::size_t depth = 1; depth != 0;) {
        node &at = *path[depth - 1U];
        if (at.used == node::places) {
          at.destroy(at, collector_.alloc_);
          --depth;
          continue;
        }
        detail::epoch_retired *const below = at.slots[at.used].load(std::memory_order_relaxed);
        ++at.used;
        if (below == nullptr) {
          continue;
        }
        if (at.shift == 0) {
          below->destroy(*below, collector_.alloc_);
        } else {
          path[depth] = static_cast<node *>(below);
          path[depth]->used = 0;
          ++depth;
        }
      }
    }
  }

  /** @brief The value of @p key, if any, for as long as @p guard lives. @p guard must be of the map's collector. */
  [[nodiscard]] optional<const T &> find(const epoch_pin &guard RELOCO_LIFETIMEBOUND,
                                         std::size_t key) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(guard.belongs_to(collector_), "radix_map::find: guard of another collector");
    RELOCO_UNSAFE("the thread was pinned before these loads, so nothing they give is freed while guard lives") {
      const node *at = root_.load(std::memory_order_seq_cst);
      if (at == nullptr || !at->covers(key)) {
        return nullopt;
      }
      for (;;) {
        const detail::epoch_retired *const below = at->slots[at->place_of(key)].load(std::memory_order_seq_cst);
        if (below == nullptr) {
          return nullopt;
        }
        if (at->shift == 0) {
          return epoch_pin::keep(guard, static_cast<const leaf *>(below)->value);
        }
        at = static_cast<const node *>(below);
      }
    }
  }
  optional<const T &> find(const epoch_pin &, std::size_t) const && = delete;

  /** @brief The first key that is @p from or greater, with its value. What other threads add or remove meanwhile may be
   * seen or not. */
  [[nodiscard]] optional<entry> next(const epoch_pin &guard RELOCO_LIFETIMEBOUND,
                                     std::size_t from) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(guard.belongs_to(collector_), "radix_map::next: guard of another collector");
    std::size_t key = from;
    RELOCO_UNSAFE("the thread was pinned before these loads, so nothing they give is freed while guard lives") {
      for (;;) { // from the root, each time a node has nothing more
        const node *at = root_.load(std::memory_order_seq_cst);
        if (at == nullptr || !at->covers(key)) {
          return nullopt;
        }
        for (bool more = true; more;) {
          const detail::epoch_retired *below = nullptr;
          std::size_t place = at->place_of(key);
          while (place < node::places) {
            below = at->slots[place].load(std::memory_order_seq_cst);
            if (below != nullptr) {
              break;
            }
            key = ((key >> at->shift) + 1U) << at->shift; // the first key of the next place
            if (key == 0) {
              return nullopt; // that was the last there can be
            }
            ++place;
          }
          if (below == nullptr) {
            more = false;
          } else if (at->shift == 0) {
            return entry{key, value_ref<const T>(epoch_pin::keep(guard, static_cast<const leaf *>(below)->value))};
          } else {
            at = static_cast<const node *>(below);
          }
        }
      }
    }
  }
  optional<entry> next(const epoch_pin &, std::size_t) const && = delete;

  /** @brief Adds @p value; `already_exists` if @p key has one. Otherwise fails only to allocate. */
  [[nodiscard]] result<void> try_insert(std::size_t key, T value RELOCO_REQUIRE_STATIC) const noexcept {
    return put(key, std::move(value), false);
  }
  /** @brief Adds @p value, or replaces the one that @p key has. Fails only to allocate. */
  [[nodiscard]] result<void> try_insert_or_assign(std::size_t key, T value RELOCO_REQUIRE_STATIC) const noexcept {
    return put(key, std::move(value), true);
  }

  /** @brief Removes @p key; whether it was there. */
  bool erase(std::size_t key) const noexcept {
    detail::epoch_retired *dead = nullptr;
    bool found = false;
    {
      unique_lock<mutex> locked(lock_);
      found = unlink(key, dead);
    }
    if (found) {
      size_.fetch_sub(1, std::memory_order_relaxed);
    }
    retire_all(dead);
    return found;
  }

  [[nodiscard]] std::size_t size() const noexcept { return size_.load(std::memory_order_relaxed); }
  [[nodiscard]] bool empty() const noexcept { return size() == 0; }

private:
  using node = detail::radix_node;
  using leaf = detail::epoch_node<T>;

  template <typename N>
  RELOCO_UNSAFE("callers pass an N from alloc that nothing refers to, once")
  static void destroy(detail::epoch_retired &retired, allocator_ref alloc) noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass an N from alloc that nothing refers to, once") {
      auto *const made = static_cast<N *>(&retired);
      made->~N();
      alloc.deallocate(made, sizeof(N));
    }
  }

  /** @brief A node or value that is not in the tree (yet). */
  template <typename N> class RELOCO_OWNER fresh {
  public:
    explicit fresh(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : alloc_(alloc) {}
    fresh(const fresh &) = delete;
    fresh &operator=(const fresh &) = delete;
    ~fresh() {
      if (made_ != nullptr) {
        RELOCO_UNSAFE("it was never linked, so nothing refers to it") { made_->destroy(*made_, alloc_); }
      }
    }

    template <typename... Args> [[nodiscard]] result<void> make(Args &&...args) noexcept {
      RELOCO_UNSAFE("a fresh block of N's size and alignment, which destroy gives back") {
        auto block = alloc_.allocate(sizeof(N), alignof(N));
        if (!block) {
          return reloco::unexpected(block.error());
        }
        made_ = ::new (block->ptr) N(std::forward<Args>(args)...);
        made_->destroy = &radix_map::destroy<N>;
      }
      return {};
    }
    [[nodiscard]] bool has() const noexcept { return made_ != nullptr; }
    RELOCO_UNSAFE("callers link it in the tree, which then owns it") [[nodiscard]] N *take() noexcept {
      return std::exchange(made_, nullptr);
    }

  private:
    allocator_ref alloc_;
    N *made_{nullptr};
  };

  enum class put_state : unsigned char { done, exists, needs_node };

  [[nodiscard]] result<void> put(std::size_t key, T value, bool replace) const noexcept {
    fresh<leaf> added(collector_.alloc_);
    if (auto r = added.make(std::move(value)); !r) {
      return r;
    }
    fresh<node> spare(collector_.alloc_);
    for (;;) {
      detail::epoch_retired *dead = nullptr;
      put_state state = put_state::done;
      {
        unique_lock<mutex> locked(lock_);
        state = link(key, added, spare, replace, dead);
      }
      retire_all(dead);
      if (state == put_state::done) {
        return {};
      }
      if (state == put_state::exists) {
        return reloco::unexpected(error::already_exists);
      }
      // Without the lock, so another writer may get ahead: the next round looks again from the root.
      if (auto r = spare.make(); !r) {
        {
          unique_lock<mutex> locked(lock_);
          prune(key, dead); // the nodes that earlier rounds added
        }
        retire_all(dead);
        return r;
      }
    }
  }

  /** @brief One round of adding a value, as far as it gets with one more node. */
  [[nodiscard]] put_state link(std::size_t key, fresh<leaf> &added, fresh<node> &spare, bool replace,
                               detail::epoch_retired *&dead) const noexcept {
    RELOCO_UNSAFE("lock_ is held, so what the tree links stays; nodes are complete before they are linked") {
      node *at = root_.load(std::memory_order_relaxed);
      while (at == nullptr || !at->covers(key)) {
        if (!spare.has()) {
          return put_state::needs_node;
        }
        node *const above = spare.take();
        if (at == nullptr) {
          while (!above->covers(key)) {
            above->shift += node::bits;
          }
        } else {
          above->shift = at->shift + node::bits;
          above->slots[0].store(at, std::memory_order_relaxed);
          above->used = 1;
        }
        root_.store(above, std::memory_order_seq_cst);
        at = above;
      }
      for (; at->shift != 0;) {
        sync_atomic<detail::epoch_retired *> &slot = at->slots[at->place_of(key)];
        detail::epoch_retired *below = slot.load(std::memory_order_relaxed);
        if (below == nullptr) {
          if (!spare.has()) {
            return put_state::needs_node;
          }
          node *const made = spare.take();
          made->shift = at->shift - node::bits;
          slot.store(made, std::memory_order_seq_cst);
          ++at->used;
          below = made;
        }
        at = static_cast<node *>(below);
      }
      sync_atomic<detail::epoch_retired *> &slot = at->slots[at->place_of(key)];
      detail::epoch_retired *const old = slot.load(std::memory_order_relaxed);
      if (old != nullptr && !replace) {
        return put_state::exists;
      }
      slot.store(added.take(), std::memory_order_seq_cst);
      if (old != nullptr) {
        bury(*old, dead);
      } else {
        ++at->used;
        size_.fetch_add(1, std::memory_order_relaxed);
      }
      return put_state::done;
    }
  }

  /** @brief Takes the value of @p key out of the tree. Callers hold `lock_`. */
  [[nodiscard]] bool unlink(std::size_t key, detail::epoch_retired *&dead) const noexcept {
    RELOCO_UNSAFE("lock_ is held, so what the tree links stays") {
      node *at = root_.load(std::memory_order_relaxed);
      if (at == nullptr || !at->covers(key)) {
        return false;
      }
      for (;;) {
        sync_atomic<detail::epoch_retired *> &slot = at->slots[at->place_of(key)];
        detail::epoch_retired *const below = slot.load(std::memory_order_relaxed);
        if (below == nullptr) {
          return false;
        }
        if (at->shift == 0) {
          slot.store(nullptr, std::memory_order_seq_cst);
          --at->used;
          bury(*below, dead);
          break;
        }
        at = static_cast<node *>(below);
      }
    }
    prune(key, dead);
    return true;
  }

  /** @brief Takes the empty nodes on the way to @p key out, and roots that only have a first place. Callers hold
   * `lock_`. */
  void prune(std::size_t key, detail::epoch_retired *&dead) const noexcept {
    RELOCO_UNSAFE("lock_ is held, so what the tree links stays; no path is longer than max_depth") {
      node *root = root_.load(std::memory_order_relaxed);
      if (root == nullptr) {
        return;
      }
      if (root->covers(key)) {
        array<node *, node::max_depth> path{};
        std::size_t depth = 0;
        for (node *at = root; at != nullptr;) {
          path[depth] = at;
          ++depth;
          at = at->shift == 0 ? nullptr
                              : static_cast<node *>(at->slots[at->place_of(key)].load(std::memory_order_relaxed));
        }
        while (depth != 0 && path[depth - 1U]->used == 0) {
          --depth;
          if (depth == 0) {
            root_.store(nullptr, std::memory_order_seq_cst);
          } else {
            node &above = *path[depth - 1U];
            above.slots[above.place_of(key)].store(nullptr, std::memory_order_seq_cst);
            --above.used;
          }
          bury(*path[depth], dead);
        }
        root = root_.load(std::memory_order_relaxed);
      }
      // A thread may still go through a root taken out here: what it leads to is freed later than the root.
      while (root != nullptr && root->shift != 0 && root->used == 1) {
        detail::epoch_retired *const only = root->slots[0].load(std::memory_order_relaxed);
        if (only == nullptr) {
          break;
        }
        root_.store(static_cast<node *>(only), std::memory_order_seq_cst);
        bury(*root, dead);
        root = static_cast<node *>(only);
      }
    }
  }

  /** @brief Notes something taken out of the tree, for `retire_all` once the lock is released. */
  static void bury(detail::epoch_retired &taken RELOCO_LIFETIME_CAPTURE_BY(dead),
                   detail::epoch_retired *&dead) noexcept {
    RELOCO_UNSAFE("taken was just unlinked, so its link is this writer's until it is retired") { taken.next = dead; }
    dead = &taken;
  }
  void retire_all(detail::epoch_retired *dead RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    RELOCO_UNSAFE("the list has what this writer unlinked, and nobody else retires it") {
      while (dead != nullptr) {
        detail::epoch_retired &taken = *dead;
        dead = taken.next;
        collector_.retire(taken);
      }
    }
  }

  const epoch_collector &collector_;
  mutable sync_atomic<node *> root_{nullptr}; // changed only under lock_
  mutable sync_atomic<std::size_t> size_{0};
  RELOCO_UNSAFE("a lock: it synchronizes itself") mutable mutex lock_ {};
};

template <typename T>
struct RELOCO_UNSAFE("links are atomic, writers hold a lock, and what they take out is freed only when no thread can "
                     "read it") is_sync<radix_map<T>> : std::bool_constant<is_send_v<T> && is_sync_v<T>> {};
template <typename T> struct is_send<radix_map<T>> : std::false_type {};

} // namespace reloco
