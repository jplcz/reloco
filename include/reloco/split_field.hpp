// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file split_field.hpp
 * @brief A number whose bits are scattered over a word, as the immediates of instructions and the fields of registers
 * are: told once, and used to write, read and match it.
 *
 * @code
 * // The distance of a RISC-V branch: bits 4..1 of it are at bit 8, 10..5 at 25, 11 at 7, and 12 at 31.
 * inline constexpr auto branch_distance =
 *     reloco::make_split_field<std::uint32_t, std::int32_t>({{8, 4, 1}, {25, 6, 5}, {7, 1, 11}, {31, 1, 12}});
 *
 * branch_distance.encode(0x00000063, -8);   // result: 0xFE000CE3
 * branch_distance.decode(0xFE000CE3);       // -8
 * branch_distance.encode(0x00000063, 3);    // invalid_argument: bit 0 has no place
 * branch_distance.encode(0x00000063, 4096); // out_of_range
 * @endcode
 *
 * Pieces that overlap or do not fit the word are errors of the program: with `constexpr` it does not compile.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief @p width bits, which are at bit @p at of the word, and are the value's from bit @p from on. */
struct field_piece {
  unsigned at;
  unsigned width;
  unsigned from;
};

/** @brief A @p Value in some bits of a @p Word; see the file comment. A signed @p Value is sign-extended from the
 * highest bit that has a place. */
template <typename Word, typename Value, std::size_t Pieces> class split_field {
  static_assert(std::is_unsigned_v<Word> && std::is_integral_v<Value> && Pieces != 0);

public:
  using word_type = Word;
  using value_type = Value;

  constexpr explicit split_field(const array<field_piece, Pieces> &pieces) noexcept : pieces_(pieces) {
    for (const field_piece &p : pieces_) {
      RELOCO_ASSERT(p.width != 0 && p.width <= word_bits && p.at <= word_bits - p.width,
                    "split_field: not in the word");
      RELOCO_ASSERT(p.width <= value_bits && p.from <= value_bits - p.width, "split_field: not in the value");
      const std::uint64_t mine = low_bits<std::uint64_t>(p.width);
      RELOCO_ASSERT((word_mask_ & (mine << p.at)) == 0, "split_field: two pieces for one bit of the word");
      RELOCO_ASSERT((value_mask_ & (mine << p.from)) == 0, "split_field: two places for one bit of the value");
      word_mask_ |= mine << p.at;
      value_mask_ |= mine << p.from;
    }
    top_ = 63U - leading_zeros(value_mask_);
  }

  /** @brief The bits of the word that belong to it: the others tell which instruction it is. */
  [[nodiscard]] constexpr Word mask() const noexcept { return static_cast<Word>(word_mask_); }
  /** @brief The largest value that has a place, and the lowest. */
  [[nodiscard]] constexpr Value max() const noexcept {
    return static_cast<Value>(std::is_signed_v<Value> ? value_mask_ & ~(std::uint64_t{1} << top_) : value_mask_);
  }
  [[nodiscard]] constexpr Value min() const noexcept {
    return std::is_signed_v<Value> ? static_cast<Value>(~std::uint64_t{0} << top_) : Value{0};
  }

  /** @brief Whether `encode` takes it. */
  [[nodiscard]] constexpr bool fits(Value value) const noexcept { return reaches(value) && has_places(value); }
  /** @brief @p word with @p value in it. `out_of_range` if it is too large; `invalid_argument` if one of its bits has
   * no place, as those below the alignment of a jump's target. */
  [[nodiscard]] constexpr result<Word> encode(Word word, Value value) const noexcept {
    if (!reaches(value)) {
      return reloco::unexpected(error::out_of_range);
    }
    if (!has_places(value)) {
      return reloco::unexpected(error::invalid_argument);
    }
    std::uint64_t out = word & ~word_mask_;
    for (const field_piece &p : pieces_) {
      out |= (static_cast<std::uint64_t>(value) >> p.from & low_bits<std::uint64_t>(p.width)) << p.at;
    }
    return static_cast<Word>(out);
  }
  [[nodiscard]] constexpr Value decode(Word word) const noexcept {
    std::uint64_t out = 0;
    for (const field_piece &p : pieces_) {
      out |= (std::uint64_t{word} >> p.at & low_bits<std::uint64_t>(p.width)) << p.from;
    }
    if (std::is_signed_v<Value> && (out >> top_ & 1U) != 0) {
      out |= ~std::uint64_t{0} << top_;
    }
    return static_cast<Value>(out);
  }

private:
  static constexpr unsigned word_bits = sizeof(Word) * 8U;
  static constexpr unsigned value_bits = sizeof(Value) * 8U;

  [[nodiscard]] constexpr bool reaches(Value value) const noexcept {
    const auto v = static_cast<std::uint64_t>(value);
    if constexpr (std::is_signed_v<Value>) {
      const std::uint64_t above = ~std::uint64_t{0} << top_; // the sign, and all that has to be like it
      return (v & above) == 0 || (v & above) == above;
    } else {
      return (v >> top_ >> 1U) == 0;
    }
  }
  [[nodiscard]] constexpr bool has_places(Value value) const noexcept {
    return (static_cast<std::uint64_t>(value) & low_bits<std::uint64_t>(top_) & ~value_mask_) == 0;
  }

  array<field_piece, Pieces> pieces_;
  std::uint64_t word_mask_{0};
  std::uint64_t value_mask_{0};
  unsigned top_{0}; // the highest bit of the value that has a place
};

/** @brief A `split_field` of the pieces in the list. */
template <typename Word, typename Value, std::size_t Pieces>
[[nodiscard]] constexpr split_field<Word, Value, Pieces>
make_split_field(const field_piece (&pieces)[Pieces]) noexcept {
  array<field_piece, Pieces> all{};
  std::size_t n = 0;
  for (const field_piece &p : pieces) {
    all[n++] = p;
  }
  return split_field<Word, Value, Pieces>(all);
}

} // namespace reloco
