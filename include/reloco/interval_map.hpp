// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file interval_map.hpp
 * @brief Values for whole ranges of keys: `interval_map` and, without allocating, `inline_interval_map`. For address
 * ranges, tables of what belongs to whom, and what is free between them.
 *
 * @code
 * reloco::inline_interval_map<std::uint32_t, access, 16> regions;
 * (void)regions.try_assign({0x2000'0000, 0x2001'FFFF}, access::read_write);
 * (void)regions.try_assign({0x2000'0000, 0x2000'00FF}, access::none);   // cuts the first one
 *
 * auto here = regions.find(address);                                    // optional: its range and value
 * bool all = regions.covers({from, from + size - 1});
 * auto place = regions.find_gap(0x100, {0x2000'0000, 0x2FFF'FFFF}, 0x100);
 * @endcode
 *
 * - Both ends belong to a range, so that one can have the last key there is.
 * - Ranges do not overlap. Those beside each other that have the same value become one, if values can be compared.
 * - The entries are sorted and beside each other in memory: `find` is a binary search, a change moves those after it.
 * - A change fails before anything is changed.
 */

#include "expected.hpp"
#include "inline_vector.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "range.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief The keys from `first` to `last`, both included, and their value. */
template <typename Key, typename T> struct interval_entry {
  Key first;
  Key last;
  T value;

  [[nodiscard]] constexpr range_inclusive<Key> keys() const noexcept { return {first, last}; }
};

namespace detail {
template <typename T, typename = void> struct has_equal : std::false_type {};
template <typename T>
struct has_equal<T, std::void_t<decltype(static_cast<bool>(std::declval<const T &>() == std::declval<const T &>()))>>
    : std::true_type {};
} // namespace detail

/** @brief The operations, on entries in a @p Storage: `vector` or `inline_vector`. Use the aliases. */
template <typename Key, typename T, typename Storage> class basic_interval_map {
  static_assert(std::is_integral_v<Key> && !std::is_same_v<Key, bool>, "interval_map: keys are integers");
  static_assert(std::is_nothrow_copy_constructible_v<T> && std::is_nothrow_move_assignable_v<T>,
                "interval_map: the value of a range that is cut in two is copied, which must not fail");

public:
  using key_type = Key;
  using mapped_type = T;
  using value_type = interval_entry<Key, T>;
  using range_type = range_inclusive<Key>;

  basic_interval_map() noexcept = default;
  /** @brief With memory from @p alloc. */
  template <typename S = Storage, std::enable_if_t<std::is_constructible_v<S, allocator_ref>, int> = 0>
  explicit basic_interval_map(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : entries_(alloc) {}

  [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
  [[nodiscard]] bool empty() const noexcept { return entries_.empty(); }
  RELOCO_REINITIALIZES void clear() noexcept { entries_.clear(); }
  /** @brief All of them, sorted. */
  [[nodiscard]] span<const value_type> entries() const noexcept RELOCO_LIFETIMEBOUND { return entries_; }
  [[nodiscard]] auto begin() const noexcept RELOCO_LIFETIMEBOUND { return entries().begin(); }
  [[nodiscard]] auto end() const noexcept RELOCO_LIFETIMEBOUND { return entries().end(); }

  /** @brief The range that @p key is in. */
  [[nodiscard]] optional<const value_type &> find(Key key) const noexcept RELOCO_LIFETIMEBOUND {
    const span<const value_type> all = entries();
    const std::size_t i = ending_at(key);
    if (i == all.size() || key < all[i].first) {
      return nullopt;
    }
    return all[i];
  }
  [[nodiscard]] bool contains(Key key) const noexcept { return find(key).has_value(); }
  /** @brief The ranges that have a key in @p keys, which may go beyond it. */
  [[nodiscard]] span<const value_type> overlapping(range_type keys) const noexcept RELOCO_LIFETIMEBOUND {
    if (keys.end < keys.start) {
      return {};
    }
    const std::size_t i = ending_at(keys.start);
    return entries().subspan(i, starting_after(keys.end) - i);
  }
  /** @brief Whether all of @p keys have a value. */
  [[nodiscard]] bool covers(range_type keys) const noexcept {
    const span<const value_type> parts = overlapping(keys);
    if (parts.empty() || keys.start < parts[0].first || parts[parts.size() - 1].last < keys.end) {
      return false;
    }
    for (std::size_t i = 1; i < parts.size(); ++i) {
      if (!are_neighbors(parts[i - 1].last, parts[i].first)) {
        return false;
      }
    }
    return true;
  }
  /** @brief The first of @p count keys within @p within that have no value, where it is a multiple of @p alignment, a
   * power of two. */
  [[nodiscard]] optional<Key> find_gap(std::make_unsigned_t<Key> count, range_type within,
                                       std::make_unsigned_t<Key> alignment = 1) const noexcept {
    using number = std::make_unsigned_t<Key>;
    RELOCO_ASSERT(alignment != 0 && (alignment & static_cast<number>(alignment - 1U)) == 0,
                  "interval_map: the alignment is not a power of two");
    if (count == 0 || within.end < within.start) {
      return nullopt;
    }
    const span<const value_type> used = overlapping(within);
    Key from = within.start;
    for (std::size_t i = 0; i <= used.size(); ++i) {
      if (i == used.size() || from < used[i].first) { // what is free goes up to `to`
        const Key to = i == used.size() ? within.end : static_cast<Key>(used[i].first - 1);
        const auto off = static_cast<number>(static_cast<number>(from) & static_cast<number>(alignment - 1U));
        const auto skip = static_cast<number>(off == 0 ? 0U : alignment - off);
        const auto more = static_cast<number>(static_cast<number>(to) - static_cast<number>(from)); // than one
        if (skip <= more && static_cast<number>(count - 1U) <= static_cast<number>(more - skip)) {
          return static_cast<Key>(static_cast<number>(static_cast<number>(from) + skip));
        }
      }
      if (i == used.size() || used[i].last >= within.end) {
        break;
      }
      from = static_cast<Key>(used[i].last + 1);
    }
    return nullopt;
  }

  /** @brief Gives @p keys a value, whatever they had. `invalid_argument` if the range ends before it starts, or the
   * error of the storage: `capacity_exceeded`, `allocation_failed`. */
  [[nodiscard]] result<void> try_assign(range_type keys, T value) noexcept {
    if (keys.end < keys.start) {
      return reloco::unexpected(error::invalid_argument);
    }
    cut c = cut_at(keys);
    value_type fresh{keys.start, keys.end, std::move(value)};
    join_neighbors(c, fresh);
    const std::size_t kept = (c.left ? 1U : 0U) + (c.right ? 1U : 0U);
    if (auto r = make_room(c.to - c.from, kept + 1U); !r) {
      return r;
    }
    const std::size_t at = make_hole(c, keys);
    if (at < c.to) { // one of those it replaces makes room for it
      entries_[at] = std::move(fresh);
      drop(at + 1U, c.to);
      return {};
    }
    return insert(at, std::move(fresh));
  }
  /** @brief The same, but `already_exists` if any of @p keys has a value. */
  [[nodiscard]] result<void> try_insert(range_type keys, T value) noexcept {
    if (!overlapping(keys).empty()) {
      return reloco::unexpected(error::already_exists);
    }
    return try_assign(keys, std::move(value));
  }
  /** @brief Takes their values from @p keys. That can fail, too, as what is cut in two becomes one more. */
  [[nodiscard]] result<void> try_erase(range_type keys) noexcept {
    if (keys.end < keys.start) {
      return reloco::unexpected(error::invalid_argument);
    }
    cut c = cut_at(keys);
    if (auto r = make_room(c.to - c.from, (c.left ? 1U : 0U) + (c.right ? 1U : 0U)); !r) {
      return r;
    }
    const std::size_t at = make_hole(c, keys);
    drop(at, c.to);
    return {};
  }

private:
  /** @brief What a range has to do with the entries: it meets those from `from` to before `to`; and whether something
   * is left of the first before it, and of the last after it. */
  struct cut {
    std::size_t from;
    std::size_t to;
    bool left;
    bool right;
  };

  [[nodiscard]] static constexpr bool are_neighbors(Key last, Key first) noexcept {
    return last < first && static_cast<Key>(last + 1) == first;
  }
  /** @brief The first entry that ends at @p key or after it. */
  [[nodiscard]] std::size_t ending_at(Key key) const noexcept {
    return search([&key](const value_type &e) noexcept { return e.last < key; });
  }
  /** @brief The first entry that starts after @p key. */
  [[nodiscard]] std::size_t starting_after(Key key) const noexcept {
    return search([&key](const value_type &e) noexcept { return !(key < e.first); });
  }
  /** @brief How many entries, from the first on, are before what is looked for. */
  template <typename Before> [[nodiscard]] std::size_t search(Before before) const noexcept {
    std::size_t low = 0;
    std::size_t count = entries_.size();
    while (count != 0) {
      const std::size_t half = count / 2;
      if (before(entries_[low + half])) {
        low += half + 1;
        count -= half + 1;
      } else {
        count = half;
      }
    }
    return low;
  }

  [[nodiscard]] cut cut_at(const range_type &keys) const noexcept {
    cut c{ending_at(keys.start), 0, false, false};
    c.to = starting_after(keys.end);
    if (c.from < c.to) {
      c.left = entries_[c.from].first < keys.start;
      c.right = keys.end < entries_[c.to - 1U].last;
    }
    return c;
  }
  /** @brief Makes @p fresh larger by what has the same value and is beside it, which it then replaces. */
  void join_neighbors(cut &c, value_type &fresh) const noexcept {
    if constexpr (detail::has_equal<T>::value) {
      if (c.left ? entries_[c.from].value == fresh.value
                 : c.from != 0 && are_neighbors(entries_[c.from - 1U].last, fresh.first) &&
                       entries_[c.from - 1U].value == fresh.value) {
        c.from -= c.left ? 0U : 1U;
        c.left = false;
        fresh.first = entries_[c.from].first;
      }
      if (c.right ? entries_[c.to - 1U].value == fresh.value
                  : c.to != entries_.size() && are_neighbors(fresh.last, entries_[c.to].first) &&
                        entries_[c.to].value == fresh.value) {
        c.to += c.right ? 0U : 1U;
        c.right = false;
        fresh.last = entries_[c.to - 1U].last;
      }
    }
  }
  /** @brief So that nothing fails from here on: @p after entries come instead of @p before. */
  [[nodiscard]] result<void> make_room(std::size_t before, std::size_t after) noexcept {
    if (after <= before) {
      return {};
    }
    const std::size_t wanted = saturating_sum(entries_.size(), after - before);
    if constexpr (is_inline) {
      if (wanted > entries_.capacity()) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      return {};
    } else {
      return entries_.try_reserve(wanted);
    }
  }
  /** @brief Shortens those that are kept in part; where the hole begins, which goes up to `c.to`. There is room. */
  [[nodiscard]] std::size_t make_hole(cut &c, const range_type &keys) noexcept {
    if (c.left && c.right && c.to - c.from == 1U) { // one becomes two
      value_type rest = entries_[c.from];
      rest.first = static_cast<Key>(keys.end + 1);
      entries_[c.from].last = static_cast<Key>(keys.start - 1);
      c.to = c.from + 1U;
      (void)insert(c.to, std::move(rest));
      return c.to;
    }
    if (c.right) {
      --c.to;
      entries_[c.to].first = static_cast<Key>(keys.end + 1);
    }
    if (c.left) {
      entries_[c.from].last = static_cast<Key>(keys.start - 1);
    }
    return c.from + (c.left ? 1U : 0U);
  }
  [[nodiscard]] result<void> insert(std::size_t at, value_type &&e) noexcept {
    if (auto r = entries_.try_insert_at(at, std::move(e)); !r) {
      return reloco::unexpected(r.error());
    }
    return {};
  }
  void drop(std::size_t from, std::size_t to) noexcept {
    if (from >= to) {
      return;
    }
    for (std::size_t i = to; i < entries_.size(); ++i) {
      entries_[from + (i - to)] = std::move(entries_[i]);
    }
    for (std::size_t n = to - from; n != 0; --n) {
      (void)entries_.try_pop_back();
    }
  }

  static constexpr bool is_inline = !std::is_constructible_v<Storage, allocator_ref>;

  Storage entries_{};
};

/** @brief With memory from an allocator. */
template <typename Key, typename T> using interval_map = basic_interval_map<Key, T, vector<interval_entry<Key, T>>>;
/** @brief With room for @p Capacity ranges in itself. */
template <typename Key, typename T, std::size_t Capacity>
using inline_interval_map = basic_interval_map<Key, T, inline_vector<interval_entry<Key, T>, Capacity>>;

} // namespace reloco
