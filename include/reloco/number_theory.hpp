// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file number_theory.hpp
 * @brief Calculations with whole numbers of 64 bits that never overflow on the way: `a * b / c`, common divisors,
 * remainders of products and powers, primes, and the simplest fraction that is near enough.
 *
 * @code
 * reloco::mul_div(ticks, 1'000'000'000, frequency);          // nanoseconds: result, rounded to the nearest
 * reloco::gcd(12, 18);                                       // 6
 * reloco::nearest_fraction(48'000, 44'100, 100);             // 86 / 79 instead of 160 / 147
 * reloco::mod_inverse(3, 7);                                 // 5: 3 * 5 leaves 1
 * reloco::mod_pow(2, 1'000'000, 97);
 * reloco::is_prime(18'446'744'073'709'551'557U);             // true, for certain
 * reloco::solve_congruences({2, 3}, {3, 5});                 // {8, 15}: 8 leaves 2 of 3 and 3 of 5
 * @endcode
 *
 * How long it takes depends on the numbers: not for secrets. For larger ones, see `big_uint.hpp`.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

namespace detail {

/** @brief 128 bits. */
struct wide_uint {
  std::uint64_t high{0};
  std::uint64_t low{0};
};
struct wide_quotient {
  std::uint64_t quotient{0};
  std::uint64_t remainder{0};
};

[[nodiscard]] constexpr wide_uint wide_product(std::uint64_t a, std::uint64_t b) noexcept {
  const std::uint64_t a_low = a & 0xFFFFFFFFU;
  const std::uint64_t b_low = b & 0xFFFFFFFFU;
  const std::uint64_t low = a_low * b_low;
  const std::uint64_t middle = (a >> 32U) * b_low + (low >> 32U);
  const std::uint64_t other = a_low * (b >> 32U) + (middle & 0xFFFFFFFFU);
  return {(a >> 32U) * (b >> 32U) + (middle >> 32U) + (other >> 32U), other << 32U | (low & 0xFFFFFFFFU)};
}
/** @brief @p n / @p d, for `n.high < d`: digit by digit, each of 32 bits (Knuth's algorithm D). */
[[nodiscard]] constexpr wide_quotient wide_divide(wide_uint n, std::uint64_t d) noexcept {
  const unsigned shift = leading_zeros(d);
  d <<= shift;
  if (shift != 0) {
    n.high = n.high << shift | n.low >> (64U - shift);
    n.low <<= shift;
  }
  const std::uint64_t d_high = d >> 32U;
  const std::uint64_t d_low = d & 0xFFFFFFFFU;
  std::uint64_t quotient = 0;
  std::uint64_t rest = n.high;
  for (int i = 0; i < 2; ++i) {
    const std::uint64_t next = i == 0 ? n.low >> 32U : n.low & 0xFFFFFFFFU;
    std::uint64_t digit = rest / d_high;
    std::uint64_t left = rest % d_high;
    while (digit > 0xFFFFFFFFU || digit * d_low > (left << 32U | next)) { // at most twice too large
      --digit;
      left += d_high;
      if (left > 0xFFFFFFFFU) {
        break;
      }
    }
    rest = (rest << 32U | next) - digit * d; // modulo 2^64: what is left is less than d
    quotient = quotient << 32U | digit;
  }
  return {quotient, rest >> shift};
}
/** @brief @p value / @p by, for a @p value that may be as large as @p by or larger. */
[[nodiscard]] constexpr std::uint64_t wide_remainder(const wide_uint &value, std::uint64_t by) noexcept {
  return wide_divide({value.high % by, value.low}, by).remainder;
}

} // namespace detail

/** @brief How to round. */
enum class rounding : std::uint8_t { down, nearest, up };

/** @brief `a * b / c`, by default rounded to the nearest, halves up. `integer_overflow` if it needs more than 64 bits,
 * `division_by_zero` for a @p c of 0. */
[[nodiscard]] inline RELOCO_CONSTEXPR20 result<std::uint64_t> mul_div(std::uint64_t a, std::uint64_t b, std::uint64_t c,
                                                                      rounding how = rounding::nearest) noexcept {
  if (c == 0) {
    return reloco::unexpected(error::division_by_zero);
  }
  const detail::wide_uint product = detail::wide_product(a, b);
  if (product.high >= c) {
    return reloco::unexpected(error::integer_overflow);
  }
  const detail::wide_quotient q = detail::wide_divide(product, c);
  const bool more = how == rounding::nearest ? q.remainder >= c - q.remainder : how == rounding::up && q.remainder != 0;
  if (more && q.quotient == ~std::uint64_t{0}) {
    return reloco::unexpected(error::integer_overflow);
  }
  return q.quotient + (more ? 1U : 0U);
}

/** @brief The largest number that divides both; the other one if one is 0. */
[[nodiscard]] constexpr std::uint64_t gcd(std::uint64_t a, std::uint64_t b) noexcept {
  while (b != 0) {
    const std::uint64_t rest = a % b;
    a = b;
    b = rest;
  }
  return a;
}
/** @brief The smallest number that both divide, 0 if one is 0; `integer_overflow` if it needs more than 64 bits. */
[[nodiscard]] inline RELOCO_CONSTEXPR20 result<std::uint64_t> lcm(std::uint64_t a, std::uint64_t b) noexcept {
  if (a == 0 || b == 0) {
    return std::uint64_t{0};
  }
  const detail::wide_uint product = detail::wide_product(a / gcd(a, b), b);
  if (product.high != 0) {
    return reloco::unexpected(error::integer_overflow);
  }
  return product.low;
}

/** @brief What `a * b` leaves when divided by @p m, which is not 0. */
[[nodiscard]] constexpr std::uint64_t mod_mul(std::uint64_t a, std::uint64_t b, std::uint64_t m) noexcept {
  RELOCO_ASSERT(m != 0, "mod_mul: nothing can be divided by 0");
  return detail::wide_remainder(detail::wide_product(a, b), m);
}
/** @brief What @p base to the power of @p exponent leaves when divided by @p m, which is not 0. */
[[nodiscard]] constexpr std::uint64_t mod_pow(std::uint64_t base, std::uint64_t exponent, std::uint64_t m) noexcept {
  RELOCO_ASSERT(m != 0, "mod_pow: nothing can be divided by 0");
  std::uint64_t out = 1U % m;
  for (base %= m; exponent != 0; exponent >>= 1U) {
    out = (exponent & 1U) != 0 ? mod_mul(out, base, m) : out;
    base = mod_mul(base, base, m);
  }
  return out;
}
/** @brief The number below @p m that multiplied with @p a leaves 1 when divided by @p m; `not_found` if there is none,
 * as both have a common divisor. */
[[nodiscard]] inline RELOCO_CONSTEXPR20 result<std::uint64_t> mod_inverse(std::uint64_t a, std::uint64_t m) noexcept {
  if (m == 0) {
    return reloco::unexpected(error::division_by_zero);
  }
  // Euclid's algorithm; `x` is by how much a was multiplied for the rest. Its sign changes with each step.
  std::uint64_t rest = a % m;
  std::uint64_t before = m;
  std::uint64_t x = 1U % m;
  std::uint64_t x_before = 0;
  bool negative = false;
  while (rest > 1) {
    const std::uint64_t times = before / rest;
    const std::uint64_t next = before % rest;
    before = rest;
    rest = next;
    const std::uint64_t x_next = x_before + times * x; // at most m
    x_before = x;
    x = x_next;
    negative = !negative;
  }
  if (rest == 0 && m != 1) {
    return reloco::unexpected(error::not_found);
  }
  return negative ? m - x : x;
}

/** @brief Whether @p n is a prime number, for certain (Miller and Rabin, with bases that suffice for 64 bits). */
[[nodiscard]] constexpr bool is_prime(std::uint64_t n) noexcept {
  constexpr array<std::uint8_t, 12> bases{{2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37}};
  for (const std::uint8_t p : bases) {
    if (n % p == 0) {
      return n == p;
    }
  }
  if (n < 37U * 37U) {
    return n > 1;
  }
  const unsigned twos = trailing_zeros(n - 1U);
  for (const std::uint8_t p : bases) {
    std::uint64_t x = mod_pow(p, (n - 1U) >> twos, n);
    bool passes = x == 1 || x == n - 1U;
    for (unsigned i = 1; i < twos && !passes; ++i) {
      x = mod_mul(x, x, n);
      passes = x == n - 1U;
    }
    if (!passes) {
      return false;
    }
  }
  return true;
}

/** @brief `top / bottom`. */
struct fraction {
  std::uint64_t top{0};
  std::uint64_t bottom{1};
};

/** @brief Of all fractions whose @p bottom is at most @p max_bottom, and whose top is at most @p max_top, the nearest
 * to `top / bottom`: dividers for a clock, the resampling of sound, the shape of a picture. `invalid_argument` if
 * @p bottom or @p max_bottom is 0, `integer_overflow` if @p max_top is too small for anything that near. */
[[nodiscard]] inline RELOCO_CONSTEXPR20 result<fraction>
nearest_fraction(std::uint64_t top, std::uint64_t bottom, std::uint64_t max_bottom,
                 std::uint64_t max_top = ~std::uint64_t{0}) noexcept {
  if (bottom == 0 || max_bottom == 0) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (top / bottom > max_top) {
    return reloco::unexpected(error::integer_overflow);
  }
  // Its continued fraction: each step gives a better one. The last step is only taken as far as there is room.
  fraction before{0, 1};
  fraction best{1, 0};
  std::uint64_t rest_top = top;
  std::uint64_t rest_bottom = bottom;
  while (rest_bottom != 0) {
    const std::uint64_t whole = rest_top / rest_bottom;
    const std::uint64_t by_bottom = best.bottom == 0 ? whole : (max_bottom - before.bottom) / best.bottom;
    const std::uint64_t top_left = max_top > before.top ? max_top - before.top : 0;
    const std::uint64_t by_top = best.top != 0 ? top_left / best.top : before.top <= max_top ? whole : 0;
    const std::uint64_t room = by_bottom < by_top ? by_bottom : by_top;
    if (room < whole) {
      // Between the two last ones: which of best and the half step is nearer to top / bottom?
      const fraction half{before.top + room * best.top, before.bottom + room * best.bottom};
      if (best.bottom == 0) {
        return half;
      }
      // |rest| tells it without large numbers: half is nearer if 2 * room > whole, or in the middle by the rest.
      const bool is_half = room > whole / 2U;
      const bool in_middle = whole % 2U == 0 && room == whole / 2U;
      const std::uint64_t left = rest_top % rest_bottom;
      // In the middle: compare left / rest_bottom with before.bottom / best.bottom.
      const detail::wide_uint a = detail::wide_product(left, best.bottom);
      const detail::wide_uint b = detail::wide_product(rest_bottom, before.bottom);
      const bool nearer = b.high != a.high ? b.high > a.high : b.low > a.low;
      return is_half || (in_middle && nearer) ? half : best;
    }
    const fraction next{before.top + whole * best.top, before.bottom + whole * best.bottom};
    before = best;
    best = next;
    const std::uint64_t left = rest_top % rest_bottom;
    rest_top = rest_bottom;
    rest_bottom = left;
  }
  return best;
}

/** @brief All numbers that leave @p rest when divided by @p divisor. */
struct congruence {
  std::uint64_t rest{0};
  std::uint64_t divisor{1};
};

/** @brief The numbers that are among those of both (the Chinese remainder theorem). `not_found` if there are none,
 * `integer_overflow` if their divisor needs more than 64 bits, `division_by_zero` if one is 0. */
[[nodiscard]] inline RELOCO_CONSTEXPR20 result<congruence> solve_congruences(const congruence &a,
                                                                             const congruence &b) noexcept {
  if (a.divisor == 0 || b.divisor == 0) {
    return reloco::unexpected(error::division_by_zero);
  }
  RELOCO_ASSIGN_OR_RETURN(const std::uint64_t both, lcm(a.divisor, b.divisor));
  const std::uint64_t common = gcd(a.divisor, b.divisor);
  const std::uint64_t first = a.rest % a.divisor;
  const std::uint64_t second = b.rest % b.divisor;
  if (first % common != second % common) {
    return reloco::unexpected(error::not_found);
  }
  // first + a.divisor * k leaves second of b.divisor.
  const std::uint64_t part = b.divisor / common;
  const std::uint64_t from = first % b.divisor;
  const std::uint64_t missing = (second >= from ? second - from : b.divisor - (from - second)) / common;
  RELOCO_ASSIGN_OR_RETURN(const std::uint64_t inverse, mod_inverse(a.divisor / common, part));
  const std::uint64_t k = mod_mul(missing, inverse, part);
  return congruence{first + a.divisor * k, both};
}

} // namespace reloco
