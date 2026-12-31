// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file s3_fifo_cache.hpp
 * @brief `s3_fifo_cache<Key, Mapped>`: a cache of a fixed size that keeps what is used again and again, even while a
 * lot goes by that is used once (S3-FIFO, Yang and others, 2023). For the same purpose as `lru_cache`, which throws
 * everything out for one long scan.
 *
 * @code
 * RELOCO_ASSIGN_OR_RETURN(auto blocks, reloco::s3_fifo_cache<block_number, block>::try_create(1000, alloc));
 * if (auto hit = blocks.try_get(17)) return hit->data;
 * RELOCO_RETURN_IF_ERROR(blocks.try_put(17, read(17)));      // may throw another one out
 * @endcode
 *
 * What is new first goes to a small queue, a tenth of the places. Who leaves it without having been used twice is
 * gone, but remembered for a while; who comes back, or has been used, goes to the main queue, where each use, up to
 * three, is another round. A hit only counts: nothing moves, so it is faster than with `lru_cache`, too.
 *
 * All memory is taken by `try_create`. As with `lru_cache`, `Key` is copied once for the index.
 */

#include "bit_ops.hpp"
#include "default_allocator.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "flat_hash_map.hpp"
#include "hash.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <tuple>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

/** @brief The hashes of the last so many that left, in groups of four, of which the oldest makes room. */
class RELOCO_OWNER cache_ghosts {
public:
  cache_ghosts() noexcept = default;

  [[nodiscard]] static result<cache_ghosts> try_create(std::size_t count,
                                                       allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::size_t groups, next_power_of_two(count / 4U + 1U));
    if (groups > ~std::uint32_t{0} / 4U || count > ~std::uint32_t{0} / 2U) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    cache_ghosts g;
    RELOCO_ASSIGN_OR_RETURN(g.places_, vector<place>::try_allocate_sized(alloc, groups * 4U));
    g.count_ = static_cast<std::uint32_t>(count);
    return g;
  }
  void add(std::uint64_t hash) noexcept {
    const std::uint32_t now = now_++;
    const span<place> group = group_of(hash);
    std::size_t oldest = 0;
    for (std::size_t i = 1; i < 4 && group[oldest].mark != 0; ++i) {
      oldest = group[i].mark == 0 || now - group[i].time > now - group[oldest].time ? i : oldest;
    }
    group[oldest] = {mark_of(hash), now};
  }
  /** @brief Whether @p hash is one of them; it is forgotten then. */
  [[nodiscard]] bool take(std::uint64_t hash) noexcept {
    const std::uint32_t now = now_;
    const std::uint32_t count = count_;
    for (place &p : group_of(hash)) {
      if (p.mark == mark_of(hash) && now - p.time <= count) {
        p.mark = 0;
        return true;
      }
    }
    return false;
  }
  void clear() noexcept { span<place>(places_).fill(place{}); }

private:
  struct place {
    std::uint32_t mark{0};
    std::uint32_t time{0};
  };
  [[nodiscard]] static std::uint32_t mark_of(std::uint64_t hash) noexcept {
    return static_cast<std::uint32_t>(hash >> 32U) | 1U;
  }
  [[nodiscard]] span<place> group_of(std::uint64_t hash) noexcept RELOCO_LIFETIMEBOUND {
    const std::size_t groups = places_.size() / 4U;
    return span<place>(places_).subspan(4U * (static_cast<std::size_t>(hash & 0xFFFFFFFFU) & (groups - 1U)), 4);
  }

  vector<place> places_{};
  std::uint32_t count_{0};
  std::uint32_t now_{0};
};

} // namespace detail

/** @brief See the file comment. Move-only. */
template <typename Key, typename Mapped, typename Hash = std::hash<Key>, typename KeyEqual = std::equal_to<Key>>
class RELOCO_OWNER s3_fifo_cache {
  static_assert(std::is_copy_constructible_v<Key>, "s3_fifo_cache: the index holds a copy of each key");

public:
  using key_type = Key;
  using mapped_type = Mapped;
  using size_type = std::size_t;

  s3_fifo_cache(const s3_fifo_cache &) = delete;
  s3_fifo_cache &operator=(const s3_fifo_cache &) = delete;
  s3_fifo_cache(s3_fifo_cache &&) noexcept = default;
  s3_fifo_cache &operator=(s3_fifo_cache &&) noexcept = default;

  /** @brief A cache for @p capacity entries; `invalid_argument` for 0. @p hash may hold a key (`keyed_hash`). */
  [[nodiscard]] static result<s3_fifo_cache> try_create(size_type capacity,
                                                        allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator(),
                                                        Hash hash = Hash{}) noexcept {
    if (capacity == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    s3_fifo_cache cache;
    RELOCO_ASSIGN_OR_RETURN(cache.nodes_, vector<optional<node>>::try_allocate(alloc, capacity));
    RELOCO_RETURN_IF_ERROR(cache.nodes_.try_resize(capacity));
    RELOCO_ASSIGN_OR_RETURN(cache.free_, vector<size_type>::try_allocate(alloc, capacity));
    for (size_type i = capacity; i != 0; --i) {
      std::ignore = cache.free_.try_push_back(i - 1U);
    }
    cache.index_ = flat_hash_map<Key, size_type, Hash, KeyEqual>(std::move(hash), alloc);
    RELOCO_RETURN_IF_ERROR(cache.index_.try_reserve(capacity));
    RELOCO_ASSIGN_OR_RETURN(cache.ghosts_, detail::cache_ghosts::try_create(capacity - capacity / 10U, alloc));
    return cache;
  }

  [[nodiscard]] size_type size() const noexcept { return index_.size(); }
  [[nodiscard]] size_type capacity() const noexcept { return nodes_.size(); }
  [[nodiscard]] bool empty() const noexcept { return size() == 0; }
  [[nodiscard]] bool is_full() const noexcept { return size() == capacity(); }

  /** @brief Stores @p value for @p key, in place of what was there, which counts as a use. If it is new and the cache
   * full, another one goes. */
  [[nodiscard]] result<void> try_put(Key key, Mapped value) & noexcept {
    if (const auto existing = index_.try_at(key)) {
      node &n = nodes_[*existing].value();
      n.value = std::move(value);
      n.uses = n.uses < most_uses ? static_cast<std::uint8_t>(n.uses + 1U) : n.uses;
      return {};
    }
    const std::uint64_t hash = hash_of(key);
    const bool returns = ghosts_.take(hash);
    if (free_.empty()) {
      make_room();
    }
    const size_type at = free_.back();
    std::ignore = free_.try_pop_back();
    if (const auto added = index_.try_insert(Key(key), at); !added) {
      const error failure = added.error();
      std::ignore = free_.try_push_back(at);
      return reloco::unexpected(failure);
    }
    nodes_[at].emplace(std::move(key), std::move(value));
    push(at, returns);
    return {};
  }
  /** @brief The value for @p key, which is used now; `not_found` if there is none. */
  template <typename K> [[nodiscard]] result<Mapped &> try_get(const K &key) & noexcept RELOCO_LIFETIMEBOUND {
    const auto found = index_.try_at(key);
    if (!found) {
      return reloco::unexpected(found.error());
    }
    node &n = nodes_[*found].value();
    n.uses = n.uses < most_uses ? static_cast<std::uint8_t>(n.uses + 1U) : n.uses;
    return n.value;
  }
  /** @brief The value for @p key, without using it. */
  template <typename K>
  [[nodiscard]] result<const Mapped &> try_peek(const K &key) const & noexcept RELOCO_LIFETIMEBOUND {
    const auto found = index_.try_at(key);
    if (!found) {
      return reloco::unexpected(found.error());
    }
    return nodes_[*found].value().value;
  }
  template <typename K> [[nodiscard]] bool contains(const K &key) const noexcept { return index_.contains(key); }

  /** @brief Takes @p key and its value out; `not_found` if there is none. */
  template <typename K> [[nodiscard]] result<Mapped> try_remove(const K &key) & noexcept {
    const auto found = index_.try_remove_entry(key);
    if (!found) {
      return reloco::unexpected(found.error());
    }
    const size_type at = found->second;
    unlink(at);
    RELOCO_UNSAFE("moves the value out of its node, which is reset right after; nothing reads the moved-from value") {
      Mapped value(std::move(nodes_[at].value().value));
      nodes_[at].reset();
      std::ignore = free_.try_push_back(at);
      return value;
    }
  }
  /** @brief Drops all entries, and what is remembered of others. */
  void clear() noexcept {
    index_.clear();
    ghosts_.clear();
    free_.clear();
    for (size_type i = capacity(); i != 0; --i) {
      nodes_[i - 1U].reset();
      std::ignore = free_.try_push_back(i - 1U);
    }
    small_ = queue{};
    main_ = queue{};
  }
  /** @brief Calls `visit(key, value)` for each entry, in no particular order. */
  template <typename Visit> void for_each(Visit &&visit) const noexcept {
    for (const optional<node> &n : nodes_) {
      if (n) {
        visit(std::as_const(n->key), std::as_const(n->value));
      }
    }
  }

private:
  static constexpr size_type npos = static_cast<size_type>(-1);
  static constexpr std::uint8_t most_uses = 3;

  struct node {
    Key key;
    Mapped value;
    size_type older{npos};
    size_type newer{npos};
    std::uint8_t uses{0};
    bool in_main{false};
    node(Key k, Mapped v) noexcept : key(std::move(k)), value(std::move(v)) {}
  };
  struct queue {
    size_type oldest{npos};
    size_type newest{npos};
    size_type size{0};
  };

  s3_fifo_cache() noexcept = default;

  template <typename K> [[nodiscard]] std::uint64_t hash_of(const K &key) const noexcept {
    return hash_one(static_cast<std::uint64_t>(index_.hash_function()(key)));
  }
  void push(size_type at, bool in_main) noexcept {
    queue &q = in_main ? main_ : small_;
    const size_type older = q.newest;
    q.newest = at;
    q.oldest = older != npos ? q.oldest : at;
    ++q.size;
    if (older != npos) {
      nodes_[older].value().newer = at;
    }
    node &n = nodes_[at].value();
    n.in_main = in_main;
    n.older = older;
    n.newer = npos;
  }
  void unlink(size_type at) noexcept {
    const size_type older = nodes_[at].value().older;
    const size_type newer = nodes_[at].value().newer;
    queue &q = nodes_[at].value().in_main ? main_ : small_;
    if (older != npos) {
      nodes_[older].value().newer = newer;
    } else {
      q.oldest = newer;
    }
    if (newer != npos) {
      nodes_[newer].value().older = older;
    } else {
      q.newest = older;
    }
    --q.size;
  }
  /** @brief Throws one out. Each step takes one from the small queue, or a use from one in the main queue. */
  void make_room() noexcept {
    for (;;) {
      const bool from_small = main_.size == 0 || small_.size > capacity() / 10U;
      const size_type at = from_small ? small_.oldest : main_.oldest;
      const std::uint8_t uses = nodes_[at].value().uses;
      if (uses > (from_small ? 1U : 0U)) {
        nodes_[at].value().uses = from_small ? std::uint8_t{0} : static_cast<std::uint8_t>(uses - 1U);
        unlink(at);
        push(at, true);
        continue;
      }
      if (from_small) {
        const std::uint64_t hash = hash_of(nodes_[at].value().key);
        ghosts_.add(hash);
      }
      std::ignore = index_.try_remove(nodes_[at].value().key);
      unlink(at);
      nodes_[at].reset();
      std::ignore = free_.try_push_back(at);
      return;
    }
  }

  vector<optional<node>> nodes_{};
  vector<size_type> free_{};
  flat_hash_map<Key, size_type, Hash, KeyEqual> index_{};
  detail::cache_ghosts ghosts_{};
  queue small_{};
  queue main_{};
};

} // namespace reloco
