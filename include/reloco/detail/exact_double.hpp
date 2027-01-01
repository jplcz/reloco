// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file exact_double.hpp
 * @brief The bits of the `double` nearest to a number that was written down, with integers alone: for readers of
 * numbers that work where there is no floating point. Internal. */

#include "../array.hpp"
#include "../optional.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

/** @brief A natural number of up to 960 bits, as much as `exact_double_bits` needs. */
class exact_natural {
public:
  constexpr explicit exact_natural(std::uint64_t v) noexcept {
    words_[0] = static_cast<std::uint32_t>(v);
    words_[1] = static_cast<std::uint32_t>(v >> 32U);
  }
  constexpr void multiply(std::uint32_t by) noexcept {
    std::uint64_t carry = 0;
    for (std::uint32_t &w : words_) {
      carry += std::uint64_t{w} * by;
      w = static_cast<std::uint32_t>(carry);
      carry >>= 32U;
    }
  }
  constexpr void twice(unsigned times = 1) noexcept {
    for (; times >= 16U; times -= 16U) {
      multiply(1U << 16U);
    }
    multiply(1U << times);
  }
  /** @brief Takes @p o away if it is not more than this: whether it was. */
  constexpr bool take(const exact_natural &o) noexcept {
    for (std::size_t i = words_.size(); i-- != 0;) {
      if (words_[i] != o.words_[i]) {
        if (words_[i] < o.words_[i]) {
          return false;
        }
        break;
      }
    }
    std::uint64_t borrow = 0;
    for (std::size_t i = 0; i < words_.size(); ++i) {
      const std::uint64_t d = std::uint64_t{words_[i]} - o.words_[i] - borrow;
      words_[i] = static_cast<std::uint32_t>(d);
      borrow = d >> 63U;
    }
    return true;
  }
  [[nodiscard]] constexpr bool is_zero() const noexcept { return bits() == 0; }
  /** @brief How many bits it has, without zeros in front. */
  [[nodiscard]] constexpr unsigned bits() const noexcept {
    for (std::size_t i = words_.size(); i-- != 0;) {
      if (words_[i] != 0) {
        unsigned n = 0;
        for (std::uint32_t w = words_[i]; w != 0; w >>= 1U) {
          ++n;
        }
        return static_cast<unsigned>(i) * 32U + n;
      }
    }
    return 0;
  }

private:
  array<std::uint32_t, 30> words_{};
};

/** @brief The `double` nearest to `digits * 10^tens * 2^twos`, and of two that are as near the even one: its bits.
 * Nothing if it is too large. */
[[nodiscard]] constexpr optional<std::uint64_t> exact_double_bits(std::uint64_t digits, int tens, int twos) noexcept {
  if (digits == 0 || tens < -345 || twos < -3000) {
    return std::uint64_t{0};
  }
  if (tens > 309 || twos > 3000) {
    return nullopt;
  }
  exact_natural rest(digits);
  exact_natural by(1);
  for (int i = tens; i > 0; --i) {
    rest.multiply(5);
  }
  for (int i = tens; i < 0; ++i) {
    by.multiply(5);
  }
  // The quotient's first 64 bits, the first of which is set: both get the same length, and one more if that is short.
  const unsigned length = rest.bits();
  const unsigned other = by.bits();
  int top = static_cast<int>(length) - static_cast<int>(other);
  if (length > other) {
    by.twice(length - other);
  } else {
    rest.twice(other - length);
  }
  std::uint64_t q = 0;
  if (!rest.take(by)) {
    rest.twice();
    --top;
    (void)rest.take(by);
  }
  q = 1;
  for (int i = 1; i < 64; ++i) {
    rest.twice();
    q = q << 1U | (rest.take(by) ? 1U : 0U);
  }
  const int exponent = top + tens + twos + 1023;
  if (exponent >= 2047) {
    return nullopt;
  }
  const int drop = exponent > 0 ? 11 : 12 - exponent;
  if (drop > 64) {
    return std::uint64_t{0};
  }
  const std::uint64_t kept = drop == 64 ? 0 : q >> static_cast<unsigned>(drop);
  const std::uint64_t half = std::uint64_t{1} << static_cast<unsigned>(drop - 1);
  const std::uint64_t left = q & (half - 1U + half);
  const bool up = left > half || (left == half && (!rest.is_zero() || (kept & 1U) != 0));
  const std::uint64_t hidden = exponent > 0 ? static_cast<std::uint64_t>(exponent - 1) << 52U : 0U;
  const std::uint64_t out = hidden + kept + (up ? 1U : 0U); // one more may be the next power of two: the same bits
  return out >= 0x7FF0000000000000U ? optional<std::uint64_t>() : optional<std::uint64_t>(out);
}

} // namespace reloco::detail
