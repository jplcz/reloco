// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file range_query.hpp
 * @brief The sum, the least or anything else of a part of a sequence, in a few steps, while its values change. In
 * memory of the caller.
 *
 * @code
 * reloco::array<std::uint64_t, 1000> room{};
 * reloco::fenwick_tree<std::uint64_t> bytes(room.as_span());    // 1000 values, all 0 here
 * bytes.add(17, 300);
 * bytes.sum(10, 20);                                            // of the values 10 to 19
 * bytes.find(5000);                                             // the value within which the sum reaches 5000
 *
 * reloco::array<int, reloco::segment_tree<int>::memory_for(1000)> nodes;
 * reloco::segment_tree<int, reloco::range_min<int>> best(1000, nodes.as_span());
 * best.set(17, 4);
 * best.query(10, 20);                                           // the least of these
 * best.end_of(10, [](int least) { return least >= 5; });        // so far from 10 on all are 5 or more
 *
 * auto fixed = reloco::range_table<int, reloco::range_max<int>>::try_create(values, memory);   // one that never
 * changes fixed->query(10, 20);                                         // two looks, however long the part is
 * @endcode
 *
 * | | Memory for n values | Change | Question | For |
 * |---|---|---|---|---|
 * | `fenwick_tree` | n | log n | log n | sums |
 * | `segment_tree` | 2 to 4 n | log n | log n | whatever can be put together from its parts, in their order |
 * | `range_table` | n log n | no | 1 | the least, the largest, and what else may count a value twice |
 *
 * Parts are half-open, [from, to), and have to be inside: that is asserted. The arithmetic is that of the type: choose
 * one that has room for the sum of all.
 */

#include "bit_ops.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>
#include <limits>
#include <type_traits>

namespace reloco {

namespace detail {
/** @brief The largest k with 2^k <= @p size, which is not 0. */
[[nodiscard]] constexpr unsigned range_log(std::size_t size) noexcept {
  return static_cast<unsigned>(std::numeric_limits<std::size_t>::digits) - 1U - leading_zeros(size);
}
} // namespace detail

/** @brief Sums of parts of a sequence of numbers (P. Fenwick); see the file comment. */
template <typename T> class RELOCO_POINTER fenwick_tree {
  static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>, "fenwick_tree: a type of integers");

public:
  /** @brief Of the values in @p values, whose memory it takes: they are no longer there as such. */
  constexpr explicit fenwick_tree(span<T> values RELOCO_LIFETIMEBOUND) noexcept : nodes_(values) {
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
      const std::size_t above = i | (i + 1U);
      if (above < nodes_.size()) {
        nodes_[above] = static_cast<T>(nodes_[above] + nodes_[i]);
      }
    }
  }
  constexpr void add(std::size_t at, T by) noexcept {
    RELOCO_ASSERT(at < nodes_.size(), "fenwick_tree: there is no such value");
    for (; at < nodes_.size(); at |= at + 1U) {
      nodes_[at] = static_cast<T>(nodes_[at] + by);
    }
  }
  /** @brief The sum of the first @p count values. */
  [[nodiscard]] constexpr T sum(std::size_t count) const noexcept {
    RELOCO_ASSERT(count <= nodes_.size(), "fenwick_tree: there are not so many values");
    T all{};
    for (; count != 0; count &= count - 1U) {
      all = static_cast<T>(all + nodes_[count - 1U]);
    }
    return all;
  }
  [[nodiscard]] constexpr T sum(std::size_t from, std::size_t to) const noexcept {
    RELOCO_ASSERT(from <= to, "fenwick_tree: it ends before it begins");
    return static_cast<T>(sum(to) - sum(from));
  }
  [[nodiscard]] constexpr T get(std::size_t at) const noexcept { return sum(at, at + 1U); }
  constexpr void set(std::size_t at, T value) noexcept { add(at, static_cast<T>(value - get(at))); }
  /** @brief The first value with which the sum of all from 0 on is more than @p sum; `size()` if it never is. No value
   * may be negative. With weights as values and a random number below their sum, a choice by weight. */
  [[nodiscard]] constexpr std::size_t find(T sum) const noexcept {
    std::size_t at = 0;
    for (std::size_t step = nodes_.empty() ? 0 : std::size_t{1} << detail::range_log(nodes_.size()); step != 0;
         step /= 2U) {
      if (step <= nodes_.size() - at && !(sum < nodes_[at + step - 1U])) {
        at += step;
        sum = static_cast<T>(sum - nodes_[at - 1U]);
      }
    }
    return at;
  }
  [[nodiscard]] constexpr std::size_t size() const noexcept { return nodes_.size(); }

private:
  span<T> nodes_;
};

/** @name How two parts are put together, and what an empty one is. Your own types may do anything for which it does not
 * matter which neighbours are put together first. */
///@{
template <typename T> struct range_sum {
  [[nodiscard]] static constexpr T identity() noexcept { return T{}; }
  [[nodiscard]] constexpr T operator()(const T &a, const T &b) const noexcept { return static_cast<T>(a + b); }
};
template <typename T> struct range_min {
  [[nodiscard]] static constexpr T identity() noexcept { return std::numeric_limits<T>::max(); }
  [[nodiscard]] constexpr T operator()(const T &a, const T &b) const noexcept { return b < a ? b : a; }
};
template <typename T> struct range_max {
  [[nodiscard]] static constexpr T identity() noexcept { return std::numeric_limits<T>::lowest(); }
  [[nodiscard]] constexpr T operator()(const T &a, const T &b) const noexcept { return a < b ? b : a; }
};
///@}

/** @brief Values, and what @p Join makes of any part of them; see the file comment. */
template <typename T, typename Join = range_sum<T>> class RELOCO_POINTER segment_tree {
public:
  /** @brief How many nodes a tree of @p size values has. */
  [[nodiscard]] static constexpr std::size_t memory_for(std::size_t size) noexcept {
    if (size <= 1) {
      return 2;
    }
    return size > std::numeric_limits<std::size_t>::max() / 4U ? std::numeric_limits<std::size_t>::max()
                                                               : std::size_t{4} << detail::range_log(size - 1U);
  }
  /** @brief @p size values, all `Join::identity()`. @p nodes has room for `memory_for(size)`. */
  constexpr segment_tree(std::size_t size, span<T> nodes RELOCO_LIFETIMEBOUND) noexcept
      : nodes_(nodes.first(memory_for(size))), size_(size) {
    for (T &n : nodes_) {
      n = Join::identity();
    }
  }
  constexpr segment_tree(span<const T> values, span<T> nodes RELOCO_LIFETIMEBOUND) noexcept
      : segment_tree(values.size(), nodes) {
    for (std::size_t i = 0; i < values.size(); ++i) {
      nodes_[leaves() + i] = values[i];
    }
    for (std::size_t i = leaves() - 1U; i != 0; --i) {
      renew(i);
    }
  }
  [[nodiscard]] constexpr const T &get(std::size_t at) const noexcept {
    RELOCO_ASSERT(at < size_, "segment_tree: there is no such value");
    return nodes_[leaves() + at];
  }
  constexpr void set(std::size_t at, const T &value) noexcept {
    RELOCO_ASSERT(at < size_, "segment_tree: there is no such value");
    std::size_t i = leaves() + at;
    nodes_[i] = value;
    for (i /= 2U; i != 0; i /= 2U) {
      renew(i);
    }
  }
  [[nodiscard]] constexpr T query(std::size_t from, std::size_t to) const noexcept {
    RELOCO_ASSERT(from <= to && to <= size_, "segment_tree: that is not a part of it");
    T left = Join::identity();
    T right = Join::identity();
    std::size_t a = leaves() + from;
    std::size_t b = leaves() + to;
    for (; a < b; a /= 2U, b /= 2U) {
      if (a % 2U != 0) {
        left = Join()(left, nodes_[a++]);
      }
      if (b % 2U != 0) {
        right = Join()(nodes_[--b], right);
      }
    }
    return Join()(left, right);
  }
  /** @brief Of all values. */
  [[nodiscard]] constexpr const T &all() const noexcept { return nodes_[1]; }
  /** @brief The end of the longest part from @p from on for which @p holds is true. It has to be true for an empty one,
   * and once it is false, false for all longer ones. */
  template <typename Holds> [[nodiscard]] constexpr std::size_t end_of(std::size_t from, Holds &&holds) const noexcept {
    RELOCO_ASSERT(from <= size_, "segment_tree: there is no such value");
    if (from == size_) {
      return size_;
    }
    std::size_t i = leaves() + from;
    T sum = Join::identity();
    do {
      while (i % 2U == 0) {
        i /= 2U;
      }
      if (!holds(Join()(sum, nodes_[i]))) {
        while (i < leaves()) {
          i *= 2U;
          const T more = Join()(sum, nodes_[i]);
          if (holds(more)) {
            sum = more;
            ++i;
          }
        }
        return i - leaves();
      }
      sum = Join()(sum, nodes_[i]);
      ++i;
    } while ((i & (i - 1U)) != 0);
    return size_;
  }
  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }

private:
  [[nodiscard]] constexpr std::size_t leaves() const noexcept { return nodes_.size() / 2U; }
  constexpr void renew(std::size_t i) noexcept { nodes_[i] = Join()(nodes_[2U * i], nodes_[2U * i + 1U]); }

  span<T> nodes_;
  std::size_t size_;
};

/** @brief Values that do not change, and what @p Join, for which a value may count twice, makes of any part of them. */
template <typename T, typename Join> class RELOCO_POINTER range_table {
public:
  [[nodiscard]] static constexpr std::size_t memory_for(std::size_t size) noexcept {
    return size == 0 ? 0 : saturating_product(size, std::size_t{detail::range_log(size)} + 1U);
  }
  /** @brief `capacity_exceeded` if @p memory has room for fewer than `memory_for(values.size())`. */
  [[nodiscard]] static RELOCO_CONSTEXPR20 result<range_table> try_create(span<const T> values,
                                                                         span<T> memory RELOCO_LIFETIMEBOUND) noexcept {
    const std::size_t n = values.size();
    if (memory.size() < memory_for(n)) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    memory.first(n).copy_from(values);
    for (std::size_t row = 1; n != 0 && row <= detail::range_log(n); ++row) { // each value of a row covers 2^row values
      const span<const T> above = memory.subspan((row - 1U) * n, n);
      const span<T> here = memory.subspan(row * n, n);
      const std::size_t half = std::size_t{1} << (row - 1U);
      for (std::size_t i = 0; i < n; ++i) {
        here[i] = i < n - half ? Join()(above[i], above[i + half]) : above[i];
      }
    }
    return range_table(memory.first(memory_for(n)), n);
  }
  [[nodiscard]] constexpr T query(std::size_t from, std::size_t to) const noexcept {
    RELOCO_ASSERT(from <= to && to <= size_, "range_table: that is not a part of it");
    if (from == to) {
      return Join::identity();
    }
    const unsigned row = detail::range_log(to - from);
    const span<const T> values = rows_.subspan(saturating_product(std::size_t{row}, size_), size_);
    return Join()(values[from], values[to - (std::size_t{1} << row)]);
  }
  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }

private:
  constexpr range_table(span<const T> rows RELOCO_LIFETIMEBOUND, std::size_t size) noexcept
      : rows_(rows), size_(size) {}

  span<const T> rows_;
  std::size_t size_;
};

} // namespace reloco
