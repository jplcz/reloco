// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file range_compare.hpp
 * @brief Compares two containers, or anything else with elements in a row, in a way that the name of the function says.
 *
 * Containers have no `==` and `<` of their own. The two sides may be of different types, such as a `list` and a `span`,
 * also of the standard library, and arrays of C. None of these functions allocates.
 *
 * | Function | |
 * |---|---|
 * | `range_equal(a, b)` | the same elements in the same order |
 * | `range_equal_unordered(a, b)` | the same elements, each as often, in any order |
 * | `range_starts_with(a, b)` | `a` begins with all of `b` |
 * | `range_mismatch(a, b)` | where they differ first |
 * | `range_compare(a, b)` | as words in a dictionary, by the first difference (Rust's `Ord` of slices) |
 * | `range_compare_by_size(a, b)` | the shorter one first, and only then as `range_compare` |
 *
 * Elements are compared by `==` or `<`, or by a function given last: one that tells whether two are equal, or, for the
 * `range_compare` functions, one that returns an `ordering`.
 *
 * @code
 * if (reloco::range_equal(received, expected)) { ... }
 * if (is_lt(reloco::range_compare(version, reloco::array<int, 3>{{1, 4, 0}}))) { ... }
 * reloco::range_equal(names, wanted, [](const auto &a, const auto &b) noexcept { return a.eq_ignore_ascii_case(b); });
 * @endcode
 *
 * Not for secrets: they stop at the first difference, which tells how much was right. `constant_time.hpp` is for those.
 */

#include "optional.hpp"
#include "ordering.hpp"
#include "span.hpp"

#include <cstddef>
#include <iterator>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

struct elements_equal {
  template <typename A, typename B> [[nodiscard]] constexpr bool operator()(const A &a, const B &b) const noexcept {
    return static_cast<bool>(a == b);
  }
};
struct elements_ordered {
  template <typename A, typename B> [[nodiscard]] constexpr ordering operator()(const A &a, const B &b) const noexcept {
    return a < b ? ordering::less : b < a ? ordering::greater : ordering::equal;
  }
};

/** @brief Walks something with `begin()` and `end()`. */
template <typename It, typename End> class iterator_walk {
public:
  constexpr iterator_walk(It at, End end) noexcept : at_(std::move(at)), end_(std::move(end)) {}
  [[nodiscard]] constexpr bool done() const noexcept { return !(at_ != end_); }
  [[nodiscard]] constexpr decltype(auto) get() const noexcept {
    RELOCO_UNSAFE("the functions below ask done() before each get()") { return *at_; }
  }
  constexpr void next() noexcept {
    RELOCO_UNSAFE("the functions below ask done() before each next()") { ++at_; }
  }

private:
  It at_;
  End end_;
};
/** @brief Walks a deque, which has places but no iterators. */
template <typename Range> class RELOCO_POINTER index_walk {
public:
  constexpr explicit index_walk(const Range &r RELOCO_LIFETIMEBOUND) noexcept : range_(r) {}
  [[nodiscard]] constexpr bool done() const noexcept { return at_ == range_.size(); }
  [[nodiscard]] constexpr decltype(auto) get() const noexcept RELOCO_LIFETIMEBOUND { return range_[at_]; }
  constexpr void next() noexcept { ++at_; }

private:
  const Range &range_;
  std::size_t at_{0};
};

template <typename Range, typename = void> struct has_iterators : std::false_type {};
template <typename Range>
struct has_iterators<Range, std::void_t<decltype(std::begin(std::declval<const Range &>()))>> : std::true_type {};

template <typename Range> [[nodiscard]] constexpr auto walk(const Range &r RELOCO_LIFETIMEBOUND) noexcept {
  if constexpr (has_iterators<Range>::value) {
    return iterator_walk<decltype(std::begin(r)), decltype(std::end(r))>(std::begin(r), std::end(r));
  } else {
    return index_walk<Range>(r);
  }
}

template <typename Range, typename = void> struct has_size : std::false_type {};
template <typename Range>
struct has_size<Range, std::void_t<decltype(std::size(std::declval<const Range &>()))>> : std::true_type {};

/** @brief Whether the sizes, if both are known without a walk, tell that they differ. */
template <typename A, typename B> [[nodiscard]] constexpr bool sizes_differ(const A &a, const B &b) noexcept {
  if constexpr (has_size<A>::value && has_size<B>::value) {
    return std::size(a) != std::size(b);
  } else {
    return false;
  }
}

/** @brief A container of distinct elements that finds one by its key. */
template <typename Range, typename = void> struct finds_by_key : std::false_type {};
template <typename Range>
struct finds_by_key<Range, std::void_t<typename Range::key_type, typename Range::value_type,
                                       decltype(std::declval<const Range &>().try_find(
                                           std::declval<const typename Range::key_type &>()))>>
    : std::is_same<std::remove_reference_t<decltype(*std::declval<const Range &>().try_find(
                       std::declval<const typename Range::key_type &>()))>,
                   const typename Range::value_type> {};

/** @brief How often @p wanted is in @p r. */
template <typename Range, typename T, typename Equal>
[[nodiscard]] constexpr std::size_t count_equal(const Range &r, const T &wanted, Equal &equal) noexcept {
  std::size_t n = 0;
  for (auto at = walk(r); !at.done(); at.next()) {
    n += equal(at.get(), wanted) ? 1U : 0U;
  }
  return n;
}

} // namespace detail

/** @brief The place of the first difference: an element that is not equal, or the end of the shorter one. Empty if
 * there is none. */
template <typename A, typename B, typename Equal = detail::elements_equal>
[[nodiscard]] constexpr optional<std::size_t> range_mismatch(const A &a, const B &b, Equal equal = {}) noexcept {
  auto x = detail::walk(a);
  auto y = detail::walk(b);
  for (std::size_t i = 0;; ++i) {
    if (x.done() || y.done()) {
      return x.done() && y.done() ? optional<std::size_t>() : optional<std::size_t>(i);
    }
    if (!equal(x.get(), y.get())) {
      return i;
    }
    x.next();
    y.next();
  }
}

/** @brief Whether both have the same elements in the same order. */
template <typename A, typename B, typename Equal = detail::elements_equal>
[[nodiscard]] constexpr bool range_equal(const A &a, const B &b, Equal equal = {}) noexcept {
  return !detail::sizes_differ(a, b) && !range_mismatch(a, b, std::move(equal)).has_value();
}

/** @brief Whether @p a begins with all elements of @p b. */
template <typename A, typename B, typename Equal = detail::elements_equal>
[[nodiscard]] constexpr bool range_starts_with(const A &a, const B &b, Equal equal = {}) noexcept {
  auto x = detail::walk(a);
  for (auto y = detail::walk(b); !y.done(); y.next()) {
    if (x.done() || !equal(x.get(), y.get())) {
      return false;
    }
    x.next();
  }
  return true;
}

/**
 * @brief Whether both have the same elements, each as often, in any order: for hash maps and sets (Rust's `==` of
 * those), and for results that come in no certain order.
 *
 * Two maps or sets of the same type look each other's elements up. For others the time grows with the square of the
 * size. @p equal has to be an equivalence: what equals the same is equal.
 */
template <typename A, typename B, typename Equal = detail::elements_equal>
[[nodiscard]] constexpr bool range_equal_unordered(const A &a, const B &b, Equal equal = {}) noexcept {
  if (detail::sizes_differ(a, b)) {
    return false;
  }
  if constexpr (std::is_same_v<A, B> && detail::finds_by_key<A>::value) {
    for (const auto &element : a) {
      const auto found = [&]() noexcept {
        if constexpr (std::is_same_v<typename A::key_type, typename A::value_type>) {
          return b.try_find(element);
        } else {
          return b.try_find(element.first);
        }
      }();
      if (!found || !equal(element, *found)) {
        return false;
      }
    }
    return true;
  } else {
    std::size_t in_a = 0;
    for (auto at = detail::walk(a); !at.done(); at.next()) {
      ++in_a;
      if (detail::count_equal(a, at.get(), equal) != detail::count_equal(b, at.get(), equal)) {
        return false;
      }
    }
    std::size_t in_b = 0;
    for (auto at = detail::walk(b); !at.done(); at.next()) {
      ++in_b;
    }
    return in_a == in_b;
  }
}

/** @brief Which comes first, as words in a dictionary: the first difference decides, and what ends first is less. */
template <typename A, typename B, typename Compare = detail::elements_ordered>
[[nodiscard]] constexpr ordering range_compare(const A &a, const B &b, Compare compare = {}) noexcept {
  auto x = detail::walk(a);
  auto y = detail::walk(b);
  while (!x.done() && !y.done()) {
    if (const ordering o = compare(x.get(), y.get()); o != ordering::equal) {
      return o;
    }
    x.next();
    y.next();
  }
  return x.done() ? (y.done() ? ordering::equal : ordering::less) : ordering::greater;
}

/** @brief Which comes first if the shorter one always does; `range_compare` decides between two of the same size. */
template <typename A, typename B, typename Compare = detail::elements_ordered>
[[nodiscard]] constexpr ordering range_compare_by_size(const A &a, const B &b, Compare compare = {}) noexcept {
  const std::size_t n = std::size(a);
  const std::size_t m = std::size(b);
  return n != m ? (n < m ? ordering::less : ordering::greater) : range_compare(a, b, std::move(compare));
}

} // namespace reloco
