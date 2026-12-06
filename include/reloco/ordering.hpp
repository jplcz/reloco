// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ordering.hpp
 * @brief Rust `std::cmp::Ordering` equivalent for pre-C++20 three-way
 * comparison and multi-key comparator chaining.
 *
 * `reloco::ordering` targets the same C++17 baseline as the rest of the
 * library (no `operator<=>`), and gives multi-key comparators (as used by
 * `flat_set`/`flat_map`'s `Compare` parameter) a way to chain
 * "compare by key A, and if that ties, break it with key B" without
 * hand-written `if (a.x != b.x) return a.x < b.x; return a.y < b.y;`
 * boilerplate -- exactly what Rust's `Ordering::then`/`then_with` are for.
 */

#include "detail/assert.hpp"
#include "type_id.hpp"

#include <cstdint>
#include <utility>

namespace reloco {

/**
 * @brief The result of a three-way comparison, matching Rust's
 * `std::cmp::Ordering`.
 */
enum class ordering : std::int8_t { less = -1, equal = 0, greater = 1 };

/**
 * @brief Rust `Ord::cmp` equivalent: compares @p a and @p b with
 * `operator<`, producing an `ordering`.
 */
template <typename T> [[nodiscard]] constexpr ordering compare(const T &a, const T &b) noexcept {
  if (a < b)
    return ordering::less;
  if (b < a)
    return ordering::greater;
  return ordering::equal;
}

[[nodiscard]] constexpr bool is_lt(ordering o) noexcept { return o == ordering::less; }
[[nodiscard]] constexpr bool is_eq(ordering o) noexcept { return o == ordering::equal; }
[[nodiscard]] constexpr bool is_gt(ordering o) noexcept { return o == ordering::greater; }
[[nodiscard]] constexpr bool is_le(ordering o) noexcept { return o != ordering::greater; }
[[nodiscard]] constexpr bool is_ge(ordering o) noexcept { return o != ordering::less; }

/**
 * @brief Rust `Ordering::reverse` equivalent: swaps `less`/`greater`,
 * leaving `equal` untouched.
 */
[[nodiscard]] constexpr ordering reverse(ordering o) noexcept {
  switch (o) {
  case ordering::less:
    return ordering::greater;
  case ordering::greater:
    return ordering::less;
  case ordering::equal:
    return ordering::equal;
  }
  return ordering::equal;
}

/**
 * @brief Rust `Ordering::then` equivalent: returns @p first unless it is
 * `equal`, in which case @p second breaks the tie. Chain calls to compare
 * by successive keys: `then(compare(a.x, b.x), compare(a.y, b.y))`.
 */
[[nodiscard]] constexpr ordering then(ordering first, ordering second) noexcept {
  return first == ordering::equal ? second : first;
}

/**
 * @brief Rust `Ordering::then_with` equivalent: returns @p first unless
 * it is `equal`, in which case @p f is invoked (lazily, avoiding the cost
 * of computing a tie-breaking key unless it is actually needed) and its
 * `ordering` result is returned instead.
 */
template <typename F> [[nodiscard]] constexpr ordering then_with(ordering first, F &&f) noexcept {
  return first == ordering::equal ? f() : first;
}

/** @brief C-style three-way result: -1, 0 or 1 (the `memcmp`/`strcmp` convention), for C interop. */
[[nodiscard]] constexpr int ordering_to_int(ordering o) noexcept { return static_cast<int>(o); }

/** @brief Inverse of `ordering_to_int`: any negative value is `less`, zero is `equal`, positive is `greater`. */
[[nodiscard]] constexpr ordering ordering_from_int(int value) noexcept {
  return value < 0 ? ordering::less : (value == 0 ? ordering::equal : ordering::greater);
}

/**
 * @brief Rust `std::cmp::min_by`: the smaller of @p a and @p b according to @p cmp (a callable returning
 * `ordering`). Like Rust, returns @p a when they are equal. Takes and returns by value, so it never hands out a
 * reference that could dangle.
 */
template <typename T, typename Cmp> [[nodiscard]] constexpr T min_by(T a, T b, Cmp cmp) noexcept {
  return cmp(a, b) == ordering::greater ? std::move(b) : std::move(a);
}

/** @brief Rust `std::cmp::max_by`: the larger of @p a and @p b according to @p cmp; returns @p b when equal. */
template <typename T, typename Cmp> [[nodiscard]] constexpr T max_by(T a, T b, Cmp cmp) noexcept {
  return cmp(a, b) == ordering::greater ? std::move(a) : std::move(b);
}

/** @brief Rust `std::cmp::min_by_key`: like `min_by`, comparing `key(a)` with `key(b)` using `operator<`. */
template <typename T, typename Key> [[nodiscard]] constexpr T min_by_key(T a, T b, Key key) noexcept {
  return compare(key(b), key(a)) == ordering::less ? std::move(b) : std::move(a);
}

/** @brief Rust `std::cmp::max_by_key`: like `max_by`, comparing `key(a)` with `key(b)` using `operator<`. */
template <typename T, typename Key> [[nodiscard]] constexpr T max_by_key(T a, T b, Key key) noexcept {
  return compare(key(a), key(b)) == ordering::greater ? std::move(a) : std::move(b);
}

/**
 * @brief Rust `Ord::clamp`: @p value limited to the inclusive range [@p lo, @p hi].
 * @pre `lo <= hi` (checked with `RELOCO_ASSERT`, as in Rust, where a reversed range panics).
 */
template <typename T> [[nodiscard]] constexpr T clamp(T value, T lo, T hi) noexcept {
  RELOCO_ASSERT(!(hi < lo), "clamp: lo must not be greater than hi");
  if (value < lo) {
    return lo;
  }
  if (hi < value) {
    return hi;
  }
  return value;
}

/**
 * @brief Builds a three-way comparator ordering values by `key(x)`: `compare_by(key)(a, b)` equals
 * `compare(key(a), key(b))`. Handy for `then_with` chains; for `span::sort_by`, which wants a `bool` predicate,
 * wrap it: `is_lt(by_key(a, b))`.
 */
template <typename Key> [[nodiscard]] constexpr auto compare_by(Key key) noexcept {
  return [key](const auto &a, const auto &b) noexcept { return compare(key(a), key(b)); };
}

} // namespace reloco

// See `type_id.hpp` for the full `RELOCO_TYPE_ID_NAME` rationale; defined
// here, alongside `ordering`'s own definition, matching how this codebase's
// `std::hash<reloco::X>` specializations are defined alongside each `X`.
RELOCO_TYPE_ID_NAME(reloco::ordering, "reloco::ordering");
