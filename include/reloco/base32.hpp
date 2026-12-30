// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file base32.hpp
 * @brief Base32 (RFC 4648), whose letters and digits people can read out and type: for keys, codes and names of files.
 *
 * | `base32_variant`    | What is read                                                                          |
 * |---------------------|---------------------------------------------------------------------------------------|
 * | `standard`          | `A`-`Z` `2`-`7`, with `=` at the end up to a multiple of 8 characters                 |
 * | `standard_unpadded` | the same without `=`                                                                  |
 * | `typed`             | as people type it: small letters, spaces and hyphens are fine, `=` may be there or not |
 *
 * What is written has no `=`, but for `standard`. Decoding is strict in all else: leftover bits have to be 0. It fails
 * with `invalid_argument`, or `capacity_exceeded` if there is too little room.
 *
 * @code
 * reloco::array<std::byte, 20> key;
 * auto n = reloco::base32_decode("jbsw y3dp ehpk 3pxp", key.as_span(), reloco::base32_variant::typed);     // 10
 * @endcode
 *
 * The time does not depend on what the characters are, only on how many there are of which kind.
 */

#include "error.hpp"
#include "expected.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

enum class base32_variant : std::uint8_t { standard, standard_unpadded, typed };

/** @brief Characters `base32_encode` writes for @p bytes bytes. */
[[nodiscard]] constexpr std::size_t base32_encoded_size(std::size_t bytes,
                                                        base32_variant v = base32_variant::standard) noexcept {
  return v == base32_variant::standard ? (bytes + 4) / 5 * 8 : bytes / 5 * 8 + (bytes % 5 * 8 + 4) / 5;
}
/** @brief The most bytes `base32_decode` can make of @p chars characters. */
[[nodiscard]] constexpr std::size_t base32_decoded_max_size(std::size_t chars) noexcept {
  return chars / 8 * 5 + chars % 8 * 5 / 8;
}

namespace detail {
/** @brief The 5 bits of a character, or something above 31; without a branch or a table. */
[[nodiscard]] constexpr unsigned base32_value(char c, bool lower) noexcept {
  const unsigned v = static_cast<unsigned char>(c);
  // All ones if from <= v < from + count, by the borrow of a subtraction.
  const auto in = [v](unsigned from, unsigned count) noexcept {
    const unsigned at = (v - from) & 0xFFFFU;
    return 0U - (((at - count) >> 31U) & 1U);
  };
  const unsigned large = in('A', 26);
  const unsigned little = lower ? in('a', 26) : 0U;
  const unsigned digit = in('2', 6);
  return (large & (v - 'A')) | (little & (v - 'a')) | (digit & (v - '2' + 26U)) | (~(large | little | digit) & 0xFFU);
}
[[nodiscard]] constexpr char base32_digit(unsigned v) noexcept {
  v &= 31U;
  return static_cast<char>(v + 'A' - ((25U - v) >> 31U & 1U) * ('A' + 26U - '2'));
}
} // namespace detail

/** @brief Writes @p in to @p out as text; how many characters. */
[[nodiscard]] inline result<std::size_t> base32_encode(span<const std::byte> in, span<char> out,
                                                       base32_variant v = base32_variant::standard) noexcept {
  const std::size_t size = base32_encoded_size(in.size(), v);
  if (out.size() < size) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  std::size_t n = 0;
  unsigned bits = 0;
  unsigned filled = 0;
  for (const std::byte b : in) {
    bits = (bits << 8U | std::to_integer<unsigned>(b)) & 0xFFFU;
    for (filled += 8; filled >= 5; filled -= 5) {
      out[n++] = detail::base32_digit(bits >> (filled - 5U));
    }
  }
  if (filled != 0) {
    out[n++] = detail::base32_digit(bits << (5U - filled));
  }
  while (n < size) {
    out[n++] = '=';
  }
  return n;
}

/** @brief Reads @p in into @p out; how many bytes. @p out may have been written to when it fails. */
[[nodiscard]] inline result<std::size_t> base32_decode(string_view in, span<std::byte> out,
                                                       base32_variant v = base32_variant::standard) noexcept {
  std::size_t n = 0;
  std::size_t chars = 0;
  std::size_t padding = 0;
  unsigned bits = 0;
  unsigned filled = 0;
  for (const char c : in) {
    if (v == base32_variant::typed && (c == ' ' || c == '-')) {
      continue;
    }
    if (c == '=' && v != base32_variant::standard_unpadded) {
      ++padding;
      continue;
    }
    const unsigned value = detail::base32_value(c, v == base32_variant::typed);
    if (value > 31 || padding != 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    ++chars;
    bits = (bits << 5U | value) & 0xFFFU;
    filled += 5;
    if (filled >= 8) {
      if (n == out.size()) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      filled -= 8;
      out[n++] = static_cast<std::byte>(bits >> filled & 0xFFU);
    }
  }
  const std::size_t missing = (8 - chars % 8) % 8;
  const bool padded = padding == missing;
  if (filled >= 5 || (bits & ((1U << filled) - 1U)) != 0 ||
      (v == base32_variant::standard ? !padded : padding != 0 && !padded)) {
    return reloco::unexpected(error::invalid_argument);
  }
  return n;
}

} // namespace reloco
