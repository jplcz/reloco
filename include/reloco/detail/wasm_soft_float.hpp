// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file wasm_soft_float.hpp
 * @brief For `wasm.hpp`: calculates with the numbers of IEEE 754 by integers only, for kernels and processors where
 * nobody may use the registers for floats, or that have none.
 *
 * A number is a sign, a power of two, and a significand from 1 to 2, which is a `fixed_point` with 62 bits after the
 * point. That calculates, with more bits than the result has, and leaves out what is below them. Whether that was
 * anything is found with the next wider integers, and noted in the last bit. Then `rounded` makes the nearest number
 * that there is, and of two as near the even one. So each result has the same bits as one of hardware, only that a
 * result that is not a number is always the same one, which WebAssembly allows.
 */

#include "../array.hpp"
#include "../bit_ops.hpp"
#include "../fixed_int.hpp"
#include "../fixed_point.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco::wasm::detail {

/** @brief How many bits the parts of a number have: 32 of them in all, or 64. */
struct binary32 {
  using bits = std::uint32_t;
  static constexpr int fraction = 23;
  static constexpr int most_power = 0xFF; // as it is stored
  static constexpr int bias = 127;
};
struct binary64 {
  using bits = std::uint64_t;
  static constexpr int fraction = 52;
  static constexpr int most_power = 0x7FF;
  static constexpr int bias = 1023;
};

/** @brief The significand of a number: 1 to 2, and results of up to 4. */
using significand_type = fixed_point<std::uint64_t, 62>;
/** @brief For a product of two. */
using wide_bits = reloco::detail::next_wider_t<std::uint64_t>;

/** @brief A number in parts: the bits of `significand` * 2^`power`. */
struct soft_number {
  enum class kind : std::uint8_t { zero, finite, infinite, not_a_number };
  kind is{kind::zero};
  bool minus{false};
  int power{0};
  significand_type significand{};
};

/** @brief Shifts to the right; the last bit says, too, whether any of those that are gone was 1. */
[[nodiscard]] constexpr std::uint64_t shift_sticky(std::uint64_t v, int by) noexcept {
  if (by <= 0) {
    return v;
  }
  if (by >= 64) {
    return v != 0 ? 1U : 0U;
  }
  return v >> by | ((v & ((std::uint64_t{1} << by) - 1U)) != 0 ? 1U : 0U);
}

/** @brief What is done with numbers of the size @p F. They come and go as bits. */
template <typename F> struct soft_float {
  using B = typename F::bits;
  using bits = B;
  using kind = soft_number::kind;
  static constexpr int width = static_cast<int>(sizeof(B)) * 8;
  static constexpr B one = 1;
  static constexpr B sign = static_cast<B>(one << (width - 1));
  static constexpr B fraction = static_cast<B>((one << F::fraction) - 1U);
  static constexpr B infinity = static_cast<B>(static_cast<B>(F::most_power) << F::fraction);
  static constexpr B no_number = static_cast<B>(infinity | one << (F::fraction - 1));

  [[nodiscard]] static constexpr soft_number parts(B b) noexcept {
    soft_number n;
    n.minus = (b & sign) != 0;
    const int stored = static_cast<int>((b & infinity) >> F::fraction);
    const std::uint64_t f = b & fraction;
    if (stored == F::most_power) {
      n.is = f != 0 ? kind::not_a_number : kind::infinite;
      return n;
    }
    if (stored == 0 && f == 0) {
      return n;
    }
    n.is = kind::finite;
    const std::uint64_t whole = stored == 0 ? f : f | std::uint64_t{1} << F::fraction;
    const int up = static_cast<int>(leading_zeros(whole)) - 1;
    n.significand = significand_type::from_raw(whole << up);
    n.power = (stored == 0 ? 1 : stored) - F::bias - F::fraction - up;
    return n;
  }
  [[nodiscard]] static constexpr B with_sign(bool minus, B b) noexcept { return minus ? static_cast<B>(b | sign) : b; }

  /** @brief The nearest number to @p significand * 2^@p power, whose last bit stands for all below it. */
  [[nodiscard]] static constexpr B rounded(bool minus, int power, std::uint64_t significand) noexcept {
    if (significand == 0) {
      return with_sign(minus, 0);
    }
    if (significand >> 63U != 0) {
      significand = shift_sticky(significand, 1);
      ++power;
    }
    const int up = static_cast<int>(leading_zeros(significand)) - 1;
    significand <<= up;
    power -= up;
    constexpr int extra = 62 - F::fraction; // bits that the result does not have
    int stored = power + F::bias + 62;
    if (stored >= F::most_power) {
      return with_sign(minus, infinity);
    }
    if (stored <= 0) { // it is so small that it has fewer bits
      significand = shift_sticky(significand, 1 - stored);
      stored = 0;
    }
    constexpr std::uint64_t half = std::uint64_t{1} << (extra - 1);
    const std::uint64_t rest = significand & ((half << 1U) - 1U);
    std::uint64_t f = significand >> extra;
    f += rest > half || (rest == half && (f & 1U) != 0) ? 1U : 0U;
    // The bit that is not stored adds 1 to the power; so does one that rounding carries over, up to infinity.
    const std::uint64_t base = stored == 0 ? 0 : static_cast<std::uint64_t>(stored - 1) << F::fraction;
    return with_sign(minus, static_cast<B>(base + f));
  }
  [[nodiscard]] static constexpr B rounded(const soft_number &n) noexcept {
    switch (n.is) {
    case kind::zero:
      return with_sign(n.minus, 0);
    case kind::finite:
      return rounded(n.minus, n.power, n.significand.raw());
    case kind::infinite:
      return with_sign(n.minus, infinity);
    default:
      return no_number;
    }
  }
  static constexpr int point = static_cast<int>(significand_type::frac_bits);
  /** @brief A number with as many bits after the point as a product has. */
  [[nodiscard]] static constexpr wide_bits above_point(std::uint64_t v) noexcept {
    return wide_bits{v} << significand_type::frac_bits;
  }
  [[nodiscard]] static constexpr bool is_nan(B b) noexcept { return static_cast<B>(b & ~sign) > infinity; }

  [[nodiscard]] static constexpr B add(B x, B y) noexcept {
    soft_number a = parts(x);
    soft_number b = parts(y);
    if (a.is == kind::not_a_number || b.is == kind::not_a_number) {
      return no_number;
    }
    if (a.is == kind::infinite || b.is == kind::infinite) {
      const bool both = a.is == b.is;
      return both && a.minus != b.minus ? no_number : a.is == kind::infinite ? x : y;
    }
    if (a.is == kind::zero || b.is == kind::zero) {
      if (a.is == b.is) {
        return static_cast<B>(x & y); // -0 only if both are
      }
      return a.is == kind::zero ? y : x;
    }
    if (a.power < b.power || (a.power == b.power && a.significand < b.significand)) {
      const soft_number c = a;
      a = b;
      b = c;
    }
    const std::uint64_t low = shift_sticky(b.significand.raw(), a.power - b.power);
    if (a.minus == b.minus) {
      return rounded(a.minus, a.power, a.significand.raw() + low);
    }
    const std::uint64_t rest = a.significand.raw() - low;
    return rest == 0 ? B{0} : rounded(a.minus, a.power, rest);
  }
  [[nodiscard]] static constexpr B subtract(B x, B y) noexcept { return add(x, static_cast<B>(y ^ sign)); }

  [[nodiscard]] static constexpr B multiply(B x, B y) noexcept {
    const soft_number a = parts(x);
    const soft_number b = parts(y);
    const bool minus = a.minus != b.minus;
    if (a.is == kind::not_a_number || b.is == kind::not_a_number || (a.is == kind::infinite && b.is == kind::zero) ||
        (a.is == kind::zero && b.is == kind::infinite)) {
      return no_number;
    }
    if (a.is == kind::infinite || b.is == kind::infinite) {
      return with_sign(minus, infinity);
    }
    if (a.is == kind::zero || b.is == kind::zero) {
      return with_sign(minus, 0);
    }
    const std::uint64_t product = (a.significand * b.significand).raw();
    const bool lost = wide_bits{a.significand.raw()} * wide_bits{b.significand.raw()} != above_point(product);
    return rounded(minus, a.power + b.power + point, product | (lost ? 1U : 0U));
  }

  [[nodiscard]] static constexpr B divide(B x, B y) noexcept {
    const soft_number a = parts(x);
    const soft_number b = parts(y);
    const bool minus = a.minus != b.minus;
    if (a.is == kind::not_a_number || b.is == kind::not_a_number ||
        (a.is == b.is && (a.is == kind::zero || a.is == kind::infinite))) {
      return no_number;
    }
    if (a.is == kind::infinite || b.is == kind::zero) {
      return with_sign(minus, infinity);
    }
    if (a.is == kind::zero || b.is == kind::infinite) {
      return with_sign(minus, 0);
    }
    const std::uint64_t quotient = (a.significand / b.significand).raw();
    const bool lost = wide_bits{quotient} * wide_bits{b.significand.raw()} != above_point(a.significand.raw());
    return rounded(minus, a.power - b.power - point, quotient | (lost ? 1U : 0U));
  }

  [[nodiscard]] static constexpr B square_root(B x) noexcept {
    const soft_number a = parts(x);
    if (a.is == kind::not_a_number || (a.minus && a.is != kind::zero)) {
      return no_number;
    }
    if (a.is != kind::finite) {
      return x;
    }
    const int odd = a.power & 1; // the root of an even power is a power
    const std::uint64_t square = a.significand.raw() << static_cast<unsigned>(odd);
    const std::uint64_t root = significand_type::from_raw(square).sqrt().raw();
    const bool lost = wide_bits{root} * wide_bits{root} != above_point(square);
    return rounded(false, (a.power - odd - point) / 2, root | (lost ? 1U : 0U));
  }

  enum class direction : std::uint8_t { up, down, to_zero, nearest };
  /** @brief The next number without a fraction. */
  [[nodiscard]] static constexpr B whole(B x, direction d) noexcept {
    const soft_number a = parts(x);
    if (a.is == kind::not_a_number) {
      return no_number;
    }
    if (a.is != kind::finite || a.power + 62 >= F::fraction) { // it has none
      return x;
    }
    const int cut = -a.power; // at least 10
    std::uint64_t v = cut > 62 ? 0 : a.significand.raw() >> cut;
    bool more = false;
    if (cut <= 62 && (a.significand.raw() & ((std::uint64_t{1} << cut) - 1U)) == 0) {
      return x;
    }
    if (d == direction::nearest) {
      const std::uint64_t half = std::uint64_t{1} << 62U;
      const std::uint64_t rest = cut == 63  ? a.significand.raw()
                                 : cut > 63 ? 0
                                            : a.significand.raw() << (63 - cut) & ~(half << 1U);
      more = rest > half || (rest == half && (v & 1U) != 0);
    } else {
      more = (d == direction::up && !a.minus) || (d == direction::down && a.minus);
    }
    v += more ? 1U : 0U;
    return rounded(a.minus, 0, v);
  }

  [[nodiscard]] static constexpr bool equal(B x, B y) noexcept {
    return !is_nan(x) && !is_nan(y) && (x == y || static_cast<B>((x | y) & ~sign) == 0);
  }
  [[nodiscard]] static constexpr bool less(B x, B y) noexcept {
    if (is_nan(x) || is_nan(y) || static_cast<B>((x | y) & ~sign) == 0) {
      return false;
    }
    const bool minus = (x & sign) != 0;
    if (minus != ((y & sign) != 0)) {
      return minus;
    }
    return minus ? x > y : x < y;
  }
  [[nodiscard]] static constexpr B smaller(B x, B y) noexcept {
    if (is_nan(x) || is_nan(y)) {
      return no_number;
    }
    return less(x, y) || (x & sign) > (y & sign) ? x : y;
  }
  [[nodiscard]] static constexpr B larger(B x, B y) noexcept {
    if (is_nan(x) || is_nan(y)) {
      return no_number;
    }
    return less(x, y) || (x & sign) > (y & sign) ? y : x;
  }

  /** @brief The nearest number to an integer times 2^@p shift. */
  template <typename I> [[nodiscard]] static constexpr B from_integer(I v, int shift = 0) noexcept {
    bool minus = false;
    std::uint64_t size = static_cast<std::uint64_t>(v);
    if constexpr (std::is_signed_v<I>) {
      minus = v < 0;
      size = minus ? std::uint64_t{0} - size : size;
    }
    return rounded(minus, shift, size);
  }
  /** @brief What `to_integer` found. */
  struct integer {
    enum class state : std::uint8_t { good, not_a_number, too_small, too_large };
    state is{state::good};
    std::uint64_t value{0};
  };
  /** @brief The number times 2^@p shift, without its fraction, as an `I`, if there is one. */
  template <typename I> [[nodiscard]] static constexpr integer to_integer(B x, int shift = 0) noexcept {
    using state = typename integer::state;
    soft_number a = parts(x);
    a.power += shift;
    if (a.is == kind::not_a_number) {
      return {state::not_a_number, 0};
    }
    const integer beyond{a.minus ? state::too_small : state::too_large, 0};
    if (a.is == kind::infinite || (a.is == kind::finite && a.power > 1)) {
      return beyond;
    }
    const int cut = -a.power;
    const std::uint64_t size = a.is == kind::zero || cut > 62 ? 0
                               : cut < 0                      ? a.significand.raw() << 1U
                                                              : a.significand.raw() >> cut;
    constexpr int digits = static_cast<int>(sizeof(I)) * 8 - (std::is_signed_v<I> ? 1 : 0);
    const std::uint64_t most = ~std::uint64_t{0} >> (64 - digits);
    const std::uint64_t allowed = !a.minus ? most : std::is_signed_v<I> ? most + 1U : 0;
    if (size > allowed) {
      return beyond;
    }
    using U = std::make_unsigned_t<I>;
    return {state::good, static_cast<U>(a.minus ? std::uint64_t{0} - size : size)};
  }
  /** @brief The same number in the other size, or the nearest one. */
  template <typename To> [[nodiscard]] static constexpr typename To::bits convert(B x) noexcept {
    return soft_float<To>::rounded(parts(x));
  }
};

} // namespace reloco::wasm::detail
