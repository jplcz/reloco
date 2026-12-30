// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file erasure_code.hpp
 * @brief Parity blocks from which lost blocks are rebuilt: RAID-6 and beyond, or packets that never came.
 *
 * @code
 * // 10 blocks of data and 3 of parity, all of one size: any 3 of the 13 may be lost.
 * reloco::array<reloco::span<std::byte>, 13> blocks = ...;                     // the data first
 * reloco::erasure_encode(blocks, 10);                                         // fills the last 3
 *
 * reloco::erasure_workspace<3> work;
 * reloco::array<std::size_t, 2> lost{4, 11};
 * auto ok = reloco::erasure_rebuild(blocks, 10, lost, work);                  // block 4 from the others, then 11
 * @endcode
 *
 * There may be 256 blocks together. More data blocks can be added later without changing how the parity of the others
 * is computed: a missing one counts as zeros, and `erasure_update` brings the parity up to date with one block.
 *
 * This rebuilds blocks that are known to be lost. It does not notice a damaged one: give each block a CRC, and treat
 * those that fail as lost. The code is a Cauchy matrix over GF(2^8) (`galois.hpp`); nothing is allocated.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "galois.hpp"
#include "int_ops.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief What `erasure_rebuild` needs for up to @p MaxLost lost blocks of data. */
template <std::size_t MaxLost> struct erasure_workspace {
  array<std::uint8_t, MaxLost * MaxLost> matrix{};
};

namespace detail {

using erasure_field = gf256<>;

/** @brief What block @p data counts in block @p parity of the parity: never 0, and any square of them has an inverse.
 */
[[nodiscard]] constexpr std::uint8_t erasure_factor(std::size_t parity, std::size_t data) noexcept {
  return erasure_field::inverse(static_cast<std::uint8_t>((255U - parity) ^ data));
}

inline void erasure_check([[maybe_unused]] span<const span<std::byte>> blocks,
                          [[maybe_unused]] std::size_t data_count) noexcept {
  RELOCO_ASSERT(blocks.size() <= 256 && data_count != 0 && data_count <= blocks.size(),
                "erasure_code: 1 to 256 blocks, the data first");
  for ([[maybe_unused]] const span<std::byte> &b : blocks) {
    RELOCO_ASSERT(b.size() == blocks[0].size(), "erasure_code: blocks of different sizes");
  }
}

/** @brief Fills block @p at of the parity. */
inline void erasure_encode_one(span<const span<std::byte>> blocks, std::size_t data_count, std::size_t at) noexcept {
  const span<std::byte> out = blocks[data_count + at];
  out.fill(std::byte{0});
  for (std::size_t d = 0; d < data_count; ++d) {
    erasure_field::mul_add(out, erasure_factor(at, d), blocks[d]);
  }
}

} // namespace detail

/** @brief Fills the blocks after the first @p data_count with parity. */
inline void erasure_encode(span<const span<std::byte>> blocks, std::size_t data_count) noexcept {
  detail::erasure_check(blocks, data_count);
  for (std::size_t p = 0; p < blocks.size() - data_count; ++p) {
    detail::erasure_encode_one(blocks, data_count, p);
  }
}

/** @brief Brings block @p parity_index of the parity up to date after block @p data_index of the data changed.
 * @p change is the old content XOR the new. */
inline void erasure_update(span<std::byte> parity, std::size_t parity_index, std::size_t data_index,
                           span<const std::byte> change) noexcept {
  RELOCO_ASSERT(saturating_sum(parity_index, data_index) < 255U + 1U, "erasure_code: 256 blocks at most");
  detail::erasure_field::mul_add(parity, detail::erasure_factor(parity_index, data_index), change);
}

/**
 * @brief Fills the blocks whose indices are in @p lost, from the others. `bad_message` if more are lost than there are
 * blocks of parity, `capacity_exceeded` if more data is lost than @p work is for; both change nothing.
 */
template <std::size_t MaxLost>
[[nodiscard]] result<void> erasure_rebuild(span<const span<std::byte>> blocks, std::size_t data_count,
                                           span<const std::size_t> lost, erasure_workspace<MaxLost> &work) noexcept {
  using field = detail::erasure_field;
  detail::erasure_check(blocks, data_count);
  const auto is_lost = [&lost](std::size_t i) noexcept { return std::find(lost.begin(), lost.end(), i) != lost.end(); };
  std::size_t all = 0;
  std::size_t missing = 0; // of the data
  for (std::size_t i = 0; i < blocks.size(); ++i) {
    if (is_lost(i)) {
      ++all;
      missing += i < data_count ? 1U : 0U;
    }
  }
  if (all > blocks.size() - data_count) {
    return reloco::unexpected(error::bad_message);
  }
  if (missing > MaxLost) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const auto next = [&is_lost](std::size_t i, bool wanted) noexcept {
    while (is_lost(i) != wanted) {
      ++i;
    }
    return i;
  };

  // One equation for each missing block: a block of parity, less what the data that is there adds to it, is the sum of
  // the missing ones with their factors. The left sides go where the missing blocks belong.
  auto &m = work.matrix;
  std::size_t parity = data_count;
  std::size_t to = 0;
  for (std::size_t row = 0; row < missing; ++row, ++parity, ++to) {
    parity = next(parity, false);
    to = next(to, true);
    const span<std::byte> left = blocks[to];
    left.copy_from(blocks[parity]);
    std::size_t column = 0;
    for (std::size_t d = 0; d < data_count; ++d) {
      const std::uint8_t factor = detail::erasure_factor(parity - data_count, d);
      if (is_lost(d)) {
        m[row * missing + column] = factor;
        ++column;
      } else {
        field::mul_add(left, factor, blocks[d]);
      }
    }
  }
  // Gauss-Jordan. No pivot is 0: each is a quotient of determinants of Cauchy matrices.
  std::size_t from = 0;
  for (std::size_t c = 0; c < missing; ++c, ++from) {
    from = next(from, true);
    const std::uint8_t scale = field::inverse(m[c * missing + c]);
    for (std::size_t k = 0; k < missing; ++k) {
      m[c * missing + k] = field::mul(m[c * missing + k], scale);
    }
    field::mul(blocks[from], scale);
    std::size_t other = 0;
    for (std::size_t r = 0; r < missing; ++r, ++other) {
      other = next(other, true);
      if (r == c) {
        continue;
      }
      const std::uint8_t factor = m[r * missing + c];
      for (std::size_t k = 0; k < missing; ++k) {
        m[r * missing + k] = field::add(m[r * missing + k], field::mul(factor, m[c * missing + k]));
      }
      field::mul_add(blocks[other], factor, blocks[from]);
    }
  }
  for (std::size_t p = data_count; p < blocks.size(); ++p) {
    if (is_lost(p)) {
      detail::erasure_encode_one(blocks, data_count, p - data_count);
    }
  }
  return {};
}

} // namespace reloco
