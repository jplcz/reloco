// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file bit_matrix.hpp
 * @brief One bit for each pair of numbers: what is related to what. For what interferes, reaches, or depends on what.
 *
 * @code
 * reloco::bit_matrix reaches(alloc);
 * RELOCO_RETURN_IF_ERROR(reaches.try_resize(blocks, blocks));    // rows and columns, all clear
 * reaches.set(from, to);
 * reaches.close();                                               // now also over others in between
 * for (const std::size_t to : reaches.ones(from)) ...
 * @endcode
 *
 * Numbers that are too large are errors of the program (`RELOCO_ASSERT`).
 */

#include "bit_ops.hpp"
#include "bit_set.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>

namespace reloco {

/** @brief Rows and columns of bits; see the file comment. Empty at first. */
class RELOCO_OWNER bit_matrix {
public:
  explicit bit_matrix(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept : words_(alloc) {}

  [[nodiscard]] std::size_t rows() const noexcept { return rows_; }
  [[nodiscard]] std::size_t columns() const noexcept { return columns_; }
  /** @brief Room for so many, all of them clear. After an error it is as before. */
  [[nodiscard]] result<void> try_resize(std::size_t rows, std::size_t columns) noexcept {
    const std::size_t stride =
        columns / detail::bit_set_word_bits + (columns % detail::bit_set_word_bits != 0 ? std::size_t{1} : 0);
    const auto words = checked_mul(rows, stride);
    if (!words) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_RETURN_IF_ERROR(words_.try_assign(*words, detail::bit_set_word{0}));
    rows_ = rows;
    columns_ = columns;
    stride_ = stride;
    return {};
  }

  [[nodiscard]] bool test(std::size_t row, std::size_t column) const noexcept {
    check(column);
    return (line(row)[column / detail::bit_set_word_bits] >> (column % detail::bit_set_word_bits) & 1U) != 0;
  }
  /** @brief Sets one; whether it was clear before. */
  bool insert(std::size_t row, std::size_t column) noexcept {
    const bool added = !test(row, column);
    set(row, column);
    return added;
  }
  void set(std::size_t row, std::size_t column) noexcept {
    check(column);
    edit(row)[column / detail::bit_set_word_bits] |= detail::bit_set_word{1} << (column % detail::bit_set_word_bits);
  }
  void reset(std::size_t row, std::size_t column) noexcept {
    check(column);
    edit(row)[column / detail::bit_set_word_bits] &= ~(detail::bit_set_word{1} << (column % detail::bit_set_word_bits));
  }
  void reset_row(std::size_t row) noexcept { edit(row).fill(0); }
  void reset_all() noexcept { span<detail::bit_set_word>(words_).fill(0); }

  /** @brief The columns that are set in a row, for a loop. */
  [[nodiscard]] detail::bit_set_ones ones(std::size_t row) const & noexcept RELOCO_LIFETIMEBOUND {
    return detail::bit_set_ones(line(row));
  }
  detail::bit_set_ones ones(std::size_t row) const && = delete;
  /** @brief How many are set in a row. */
  [[nodiscard]] std::size_t count(std::size_t row) const noexcept {
    std::size_t n = 0;
    for (const detail::bit_set_word w : line(row)) {
      n += count_ones(w);
    }
    return n;
  }

  /** @brief Adds what row @p from has to row @p to; whether any were new. */
  bool unite_rows(std::size_t to, std::size_t from) noexcept {
    RELOCO_ASSERT(to < rows_ && from < rows_, "bit_matrix: no such row");
    detail::bit_set_word changed = 0;
    for (std::size_t i = 0; i < stride_; ++i) {
      const detail::bit_set_word more = words_[from * stride_ + i] & ~words_[to * stride_ + i];
      words_[to * stride_ + i] |= more;
      changed |= more;
    }
    return changed != 0;
  }
  /** @brief If a leads to b and b to c, then a leads to c (the transitive closure, by Warshall). As many rows as
   * columns. */
  void close() noexcept {
    RELOCO_ASSERT(rows_ == columns_, "bit_matrix: only a square can be closed");
    for (std::size_t middle = 0; middle < rows_; ++middle) {
      for (std::size_t from = 0; from < rows_; ++from) {
        if (from != middle && test(from, middle)) {
          unite_rows(from, middle);
        }
      }
    }
  }

private:
  void check(std::size_t column) const noexcept { RELOCO_ASSERT(column < columns_, "bit_matrix: no such column"); }
  [[nodiscard]] span<const detail::bit_set_word> line(std::size_t row) const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(row < rows_, "bit_matrix: no such row");
    return span<const detail::bit_set_word>(words_).nth_chunk(row, stride_);
  }
  [[nodiscard]] span<detail::bit_set_word> edit(std::size_t row) noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(row < rows_, "bit_matrix: no such row");
    return span<detail::bit_set_word>(words_).nth_chunk(row, stride_);
  }
  vector<detail::bit_set_word> words_;
  std::size_t rows_{0};
  std::size_t columns_{0};
  std::size_t stride_{0};
};

} // namespace reloco
