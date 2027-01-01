// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file detail/stable_sort.hpp
 * @brief Allocation-free stable sort used by `span::sort`/`sort_by`.
 *
 * `std::stable_sort` asks the heap for a scratch buffer and silently falls
 * back to a slower algorithm when the request fails, so its cost and memory
 * use are hidden from the caller. Kernel and embedded code cannot accept a
 * hidden allocation, so reloco sorts with an insertion-sort + `SymMerge`
 * scheme that needs no memory beyond the stack: O(n log n) comparisons and
 * O(n log^2 n) moves, with O(log n) stack depth.
 */

#include "compat.hpp"
#include <algorithm>
#include <cstddef>
#include <iterator>
#include <utility>

namespace reloco::detail {

template <typename It, typename Compare> void insertion_sort_range(It first, It last, Compare &comp) noexcept {
  for (It i = first; i != last; ++i) {
    RELOCO_UNSAFE("detail: callers pass [first, last) of a range they borrow; j stays within [first, i], i within "
                  "[first, last)") {
      for (It j = i; j != first && comp(*j, *std::prev(j)); --j)
        std::iter_swap(j, std::prev(j));
    }
  }
}

// Merges the sorted runs [a, m) and [m, b) in place without a buffer (Kim & Kutzner's SymMerge). Each call for a part
// has half the range, so that it is at most as many calls deep as the length has bits.
template <typename It, typename Compare>
// NOLINTNEXTLINE(misc-no-recursion): see above
void sym_merge(It a, It m, It b, Compare &comp) noexcept {
  if (a == m || m == b)
    return;
  if (std::distance(a, m) == 1) {
    // Insert the single element *a into [m, b).
    It lo = m;
    It hi = b;
    while (lo < hi) {
      It h = lo + (hi - lo) / 2;
      RELOCO_UNSAFE("detail: callers pass [lo, hi) inside a range they borrow; h is between lo and hi, and a is an "
                    "element of the range") {
        if (comp(*h, *a))
          lo = h + 1;
        else
          hi = h;
      }
    }
    std::rotate(a, a + 1, lo);
    return;
  }
  if (std::distance(m, b) == 1) {
    // Insert the single element *m into [a, m).
    It lo = a;
    It hi = m;
    while (lo < hi) {
      It h = lo + (hi - lo) / 2;
      RELOCO_UNSAFE("detail: callers pass [lo, hi) inside a range they borrow; h is between lo and hi, and m is an "
                    "element of the range") {
        if (!comp(*m, *h))
          lo = h + 1;
        else
          hi = h;
      }
    }
    std::rotate(lo, m, m + 1);
    return;
  }
  const std::ptrdiff_t mid = std::distance(a, b) / 2;
  const std::ptrdiff_t mpos = std::distance(a, m);
  const std::ptrdiff_t n = mid + mpos;
  std::ptrdiff_t start = 0;
  std::ptrdiff_t r = 0;
  if (mpos > mid) {
    start = n - std::distance(a, b);
    r = mid;
  } else {
    start = 0;
    r = mpos;
  }
  const std::ptrdiff_t p = n - 1;
  while (start < r) {
    const std::ptrdiff_t c = start + (r - start) / 2;
    RELOCO_UNSAFE("detail: c and p - c stay within the two runs the caller passes, both inside a range it borrows") {
      if (!comp(*(a + (p - c)), *(a + c)))
        start = c + 1;
      else
        r = c;
    }
  }
  const std::ptrdiff_t end = n - start;
  if (start < mpos && mpos < end)
    std::rotate(a + start, m, a + end);
  if (0 < start && start < mid)
    sym_merge(a, a + start, a + mid, comp);
  if (mid < end && end < std::distance(a, b))
    sym_merge(a + mid, a + end, b, comp);
}

template <typename It, typename Compare> void stable_sort_no_alloc(It first, It last, Compare comp) noexcept {
  const auto n = last - first;
  constexpr decltype(n) block = 16;
  for (auto i = decltype(n){0}; i < n; i += block)
    insertion_sort_range(first + i, first + std::min(i + block, n), comp);
  for (auto width = block; width < n; width *= 2) {
    for (auto i = decltype(n){0}; i + width < n; i += 2 * width)
      sym_merge(first + i, first + i + width, first + std::min(i + 2 * width, n), comp);
  }
}

} // namespace reloco::detail
