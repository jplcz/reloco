// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file assignment.hpp
 * @brief Who does what, so that all of it together costs the least (the Hungarian algorithm). In memory of the caller.
 *
 * @code
 * // which of the objects in this picture is which of those in the last one
 * const auto cost = [&](std::size_t seen, std::size_t known) noexcept { return distance(now[seen], before[known]); };
 * reloco::array<std::uint32_t, 16> known_of;
 * reloco::array<reloco::assignment_node, 17> memory;                  // one more than there are columns
 * auto total = reloco::assign(now.size(), before.size(), cost, known_of.as_span(), memory.as_span());
 * @endcode
 *
 * Give a pair that must not be a cost that is larger than all others together, and look for it in the result.
 */

#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>

namespace reloco {

/** @brief What `assign` keeps for each column. */
struct assignment_node {
  std::int64_t of_row{0};    ///< The part of the cost that is the row's.
  std::int64_t of_column{0}; ///< The part that is the column's.
  std::int64_t least{0};
  std::uint32_t row{0};
  std::uint32_t previous{0};
  bool used{false};
};

/**
 * @brief Gives each of @p rows its own of @p columns, in @p column_of, so that the sum of `cost(row, column)`, an
 * `int32_t`, is the least possible, and returns that sum. There are at least as many columns as rows:
 * `invalid_argument` if not. `capacity_exceeded` if @p memory has fewer than `columns + 1` places, or @p column_of
 * fewer than @p rows. The time grows with rows * rows * columns; it asks for a cost many times.
 */
template <typename Cost>
[[nodiscard]] result<std::int64_t> assign(std::size_t rows, std::size_t columns, const Cost &cost,
                                          span<std::uint32_t> column_of, span<assignment_node> memory) noexcept {
  if (rows > columns) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (memory.size() <= columns || column_of.size() < rows || columns >= 0x7FFFFFFFU) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  // Rows and columns count from 1 here; column 0 is where the row waits that has none yet.
  const span<assignment_node> nodes = memory.first(columns + 1U);
  nodes.fill(assignment_node{});
  for (std::size_t row = 1; row <= rows; ++row) {
    for (assignment_node &n : nodes) {
      n.least = std::numeric_limits<std::int64_t>::max();
      n.used = false;
    }
    nodes[0].row = static_cast<std::uint32_t>(row);
    std::size_t at = 0;
    do { // the cheapest way to a free column, on which each row gives its column to the one before
      nodes[at].used = true;
      const std::size_t from = nodes[at].row;
      std::int64_t step = std::numeric_limits<std::int64_t>::max();
      std::size_t next = 0;
      for (std::size_t c = 1; c <= columns; ++c) {
        assignment_node &n = nodes[c];
        if (n.used) {
          continue;
        }
        const std::int32_t price = cost(from - 1U, c - 1U);
        const std::int64_t left = std::int64_t{price} - nodes[from].of_row - n.of_column;
        if (left < n.least) {
          n.least = left;
          n.previous = static_cast<std::uint32_t>(at);
        }
        if (n.least < step) {
          step = n.least;
          next = c;
        }
      }
      for (std::size_t c = 0; c <= columns; ++c) {
        if (nodes[c].used) {
          nodes[nodes[c].row].of_row += step;
          nodes[c].of_column -= step;
        } else {
          nodes[c].least -= step;
        }
      }
      at = next;
    } while (nodes[at].row != 0);
    while (at != 0) {
      const std::size_t before = nodes[at].previous;
      nodes[at].row = nodes[before].row;
      at = before;
    }
  }
  std::int64_t total = 0;
  for (std::size_t c = 1; c <= columns; ++c) {
    if (nodes[c].row != 0) {
      const std::size_t row = nodes[c].row - std::size_t{1};
      column_of[row] = static_cast<std::uint32_t>(c - 1U);
      const std::int32_t price = cost(row, c - 1U);
      total += price;
    }
  }
  return total;
}

} // namespace reloco
