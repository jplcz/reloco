// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file secded.hpp
 * @brief An extended Hamming code for words of memory: corrects one wrong bit and detects two (SECDED).
 *
 * @code
 * std::uint8_t check = reloco::secded_encode(word);              // 8 bits for a word of 64, 32 or 16; 5 for one of 8
 * switch (reloco::secded_decode(word, check)) {                  // repairs both in place
 * case reloco::secded_state::good: break;
 * case reloco::secded_state::corrected: write_back(word, check); break;   // before a second bit goes wrong
 * case reloco::secded_state::damaged: ...                                 // two bits: lost
 * }
 * @endcode
 *
 * Works in constant expressions, with no table and no branch for each bit. Three or more wrong bits may look like one.
 * The check bits are those of the textbook code; memory controllers mostly use another one (Hsiao's).
 */

#include "array.hpp"
#include "bit_ops.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace reloco {

/** @brief What `secded_decode` found. */
enum class secded_state : std::uint8_t {
  good,
  corrected, ///< One bit was wrong and is repaired.
  damaged,   ///< Two bits are wrong, or more; nothing was changed.
};

namespace detail {

/** @brief Each data bit has a number that is no power of two; check bit i covers the numbers with bit i set. */
template <typename Word> struct secded_layout {
  static constexpr unsigned bits = static_cast<unsigned>(std::numeric_limits<Word>::digits);
  static constexpr unsigned checks = bits == 8 ? 4 : bits == 16 ? 5 : bits == 32 ? 6 : 7;

  array<std::uint8_t, bits> number{};
  array<Word, checks> covers{};

  constexpr secded_layout() noexcept {
    unsigned next = 3;
    for (unsigned b = 0; b < bits; ++b, ++next) {
      while ((next & (next - 1U)) == 0) {
        ++next;
      }
      number[b] = static_cast<std::uint8_t>(next);
      for (unsigned c = 0; c < checks; ++c) {
        if ((next >> c & 1U) != 0) {
          covers[c] = static_cast<Word>(covers[c] | static_cast<Word>(Word{1} << b));
        }
      }
    }
  }
};
template <typename Word> inline constexpr secded_layout<Word> secded_table{};

template <typename Word> [[nodiscard]] constexpr unsigned secded_sums(Word word) noexcept {
  unsigned out = 0;
  for (unsigned c = 0; c < secded_layout<Word>::checks; ++c) {
    out |= (count_ones(static_cast<Word>(word & secded_table<Word>.covers[c])) & 1U) << c;
  }
  return out;
}

} // namespace detail

/** @brief The check bits of @p word, an unsigned integer. The highest makes the number of all ones even. */
template <typename Word> [[nodiscard]] constexpr std::uint8_t secded_encode(Word word) noexcept {
  static_assert(std::is_unsigned_v<Word> && !std::is_same_v<Word, bool>, "secded: Word is an unsigned integer");
  const unsigned sums = detail::secded_sums(word);
  const unsigned all = (count_ones(word) + count_ones(sums)) & 1U;
  return static_cast<std::uint8_t>(sums | all << detail::secded_layout<Word>::checks);
}

/** @brief Checks @p word, and repairs one wrong bit in it or in @p check. */
template <typename Word> [[nodiscard]] constexpr secded_state secded_decode(Word &word, std::uint8_t &check) noexcept {
  static_assert(std::is_unsigned_v<Word> && !std::is_same_v<Word, bool>, "secded: Word is an unsigned integer");
  using layout = detail::secded_layout<Word>;
  constexpr unsigned mask = (1U << layout::checks) - 1U;
  const unsigned used = check & (mask << 1U | 1U); // bits above are not part of the code
  const unsigned number = (used & mask) ^ detail::secded_sums(word);
  const bool odd = ((count_ones(word) + count_ones(used)) & 1U) != 0;
  if (!odd) {
    return number == 0 ? secded_state::good : secded_state::damaged;
  }
  if ((number & (number - 1U)) == 0) { // a check bit, or with 0 the one over all
    check = static_cast<std::uint8_t>(check ^ (number == 0 ? mask + 1U : number));
    return secded_state::corrected;
  }
  for (unsigned b = 0; b < layout::bits; ++b) {
    if (detail::secded_table<Word>.number[b] == number) {
      word = static_cast<Word>(word ^ static_cast<Word>(Word{1} << b));
      return secded_state::corrected;
    }
  }
  return secded_state::damaged; // no bit has this number
}

} // namespace reloco
