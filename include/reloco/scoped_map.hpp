// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file scoped_map.hpp
 * @brief Names with a scope: what is added after `push_scope` hides what had the same name before, until `pop_scope`.
 * For the variables of a program, nested settings, and the like.
 *
 * @code
 * reloco::scoped_map<string_interner::symbol, variable> names(alloc);
 * auto ok = names.try_insert(x, global);
 * ok = names.push_scope();                                 // a block begins
 * ok = names.try_insert(x, local);
 * names.find(x);                                       // optional<variable &>: the local one
 * names.pop_scope();
 * names.find(x);                                       // the global one again
 * @endcode
 *
 * Leaving a scope takes time for what was added in it, no matter how much there is outside.
 */

#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>

namespace reloco {

/** @brief A map with scopes; see the file comment. The outermost scope is always there. Move-only. */
template <typename Key, typename T, typename Hash = std::hash<Key>, typename Equal = std::equal_to<>>
class RELOCO_OWNER scoped_map {
public:
  explicit scoped_map(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator(), Hash hash = Hash(),
                      Equal equal = Equal()) noexcept
      : entries_(alloc), heads_(alloc), scopes_(alloc), hash_(std::move(hash)), equal_(std::move(equal)) {}

  /** @brief Adds @p key to the innermost scope. `already_exists` if it is in that one. */
  [[nodiscard]] result<void> try_insert(Key key, T value) noexcept {
    if (find_here(key).has_value()) {
      return reloco::unexpected(error::already_exists);
    }
    if (entries_.size() >= UINT32_MAX - 1) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const std::uint32_t hash = hash_of(key);
    if (entries_.size() >= heads_.size()) {
      RELOCO_RETURN_IF_ERROR(try_grow());
    }
    RELOCO_RETURN_IF_ERROR(entries_.try_push_back(entry{std::move(key), std::move(value), hash, 0}));
    link(entries_.size() - 1);
    return {};
  }

  /** @brief The value of @p key in the innermost scope that has it. */
  template <typename K> [[nodiscard]] optional<T &> find(const K &key) & noexcept RELOCO_LIFETIMEBOUND {
    const std::size_t at = look_up(key);
    return at < entries_.size() ? optional<T &>(entries_[at].value) : optional<T &>();
  }
  template <typename K> [[nodiscard]] optional<const T &> find(const K &key) const & noexcept RELOCO_LIFETIMEBOUND {
    const std::size_t at = look_up(key);
    return at < entries_.size() ? optional<const T &>(entries_[at].value) : optional<const T &>();
  }
  /** @brief The same, but only if the scope that is open now has it. */
  template <typename K>
  [[nodiscard]] optional<const T &> find_here(const K &key) const & noexcept RELOCO_LIFETIMEBOUND {
    const std::size_t at = look_up(key); // the innermost one is found first
    return at < entries_.size() && at >= scope_begin() ? optional<const T &>(entries_[at].value)
                                                       : optional<const T &>();
  }
  template <typename K> [[nodiscard]] bool contains(const K &key) const noexcept {
    return look_up(key) < entries_.size();
  }

  /** @brief Begins a scope inside of the one that is open. */
  [[nodiscard]] result<void> push_scope() noexcept {
    return scopes_.try_push_back(static_cast<std::uint32_t>(entries_.size()));
  }
  /** @brief Forgets all that was added since the last `push_scope`; asserts that there was one. */
  void pop_scope() noexcept {
    RELOCO_ASSERT(scopes_.size() != 0, "scoped_map: there is no scope to leave");
    const std::size_t keep = scope_begin();
    while (entries_.size() > keep) {
      const entry &last = entries_[entries_.size() - 1];
      heads_[last.hash & (heads_.size() - 1)] = last.next; // the newest is always the first
      entries_.pop_back();
    }
    scopes_.pop_back();
  }
  /** @brief How many scopes there are in the outermost one, inside of each other. */
  [[nodiscard]] std::size_t depth() const noexcept { return scopes_.size(); }
  /** @brief How many there are in all scopes, hidden ones as well. */
  [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }

private:
  struct entry {
    Key key;
    T value;
    std::uint32_t hash;
    std::uint32_t next; // of the same head, plus 1
  };
  template <typename K> [[nodiscard]] std::uint32_t hash_of(const K &key) const noexcept {
    // Many hashes of integers are the integer: spread them over all bits.
    const std::uint64_t h = static_cast<std::uint64_t>(hash_(key)) * 0x9E3779B97F4A7C15U;
    return static_cast<std::uint32_t>(h >> 32U);
  }
  [[nodiscard]] std::size_t scope_begin() const noexcept {
    return scopes_.size() == 0 ? 0 : scopes_[scopes_.size() - 1];
  }
  template <typename K> [[nodiscard]] std::size_t look_up(const K &key) const noexcept {
    if (heads_.size() != 0) {
      const std::uint32_t hash = hash_of(key);
      for (std::uint32_t n = heads_[hash & (heads_.size() - 1)]; n != 0; n = entries_[n - 1].next) {
        if (entries_[n - 1].hash == hash && equal_(entries_[n - 1].key, key)) {
          return n - 1;
        }
      }
    }
    return entries_.size();
  }
  void link(std::size_t at) noexcept {
    entry &e = entries_[at];
    std::uint32_t &head = heads_[e.hash & (heads_.size() - 1)];
    e.next = head;
    head = static_cast<std::uint32_t>(at + 1);
  }
  [[nodiscard]] result<void> try_grow() noexcept {
    if (heads_.size() > SIZE_MAX / 2 / sizeof(std::uint32_t)) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_RETURN_IF_ERROR(heads_.try_resize(heads_.size() == 0 ? 16 : heads_.size() * 2));
    for (std::uint32_t &head : heads_) {
      head = 0;
    }
    for (std::size_t i = 0; i < entries_.size(); ++i) {
      link(i);
    }
    return {};
  }

  vector<entry> entries_;       // the newest last
  vector<std::uint32_t> heads_; // of the lists of entries with the same low bits of the hash, plus 1
  vector<std::uint32_t> scopes_;
  Hash hash_;
  Equal equal_;
};

} // namespace reloco
