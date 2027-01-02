// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file bit_ops.hpp
 * @brief Rust-style integer bit operations: `count_ones`, `leading_zeros`,
 * `trailing_zeros`, `swap_bytes`, `reverse_bits`, `rotate_left/right`,
 * `is_power_of_two`, `next_power_of_two`, `div_ceil`, `ilog2`, `ilog10`,
 * `checked_pow`, `checked_shl` and `checked_shr`.
 *
 * Why: low-level code (allocators, bitmaps, protocol parsers, hardware
 * registers) constantly needs these. The standard C++17 library has none of
 * them (`<bit>` arrived in C++20), and the plain `<<` operator is undefined
 * behaviour when the shift count is at or above the type's width. Every
 * function here is `constexpr`, `noexcept`, and reports failure through
 * `result<T>` rather than undefined behaviour. On GCC and Clang the counting,
 * byte-swap and bit-reverse operations use compiler builtins (a single CPU
 * instruction on most targets, and still usable in constant expressions); other
 * compilers, and integers wider than `unsigned long long`, use portable loops
 * with identical results.
 *
 * Signed integers are treated by their two's-complement bit pattern, like
 * Rust. Counting functions return `unsigned int`, like Rust's `u32`.
 */

#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"

#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

#if defined(__has_include)
#if __has_include(<version>)
#include <version>
#endif
#endif
#if defined(__cpp_lib_bit_cast) && __cpp_lib_bit_cast >= 201806L
#include <bit>
#define RELOCO_DETAIL_HAS_STD_BIT_CAST 1
#else
#define RELOCO_DETAIL_HAS_STD_BIT_CAST 0
#endif

namespace reloco {

namespace detail {

template <typename T> constexpr void assert_bit_int() noexcept {
  static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>, "bit_ops requires a non-bool integral type");
}

template <typename T> inline constexpr unsigned int bit_width_of = std::numeric_limits<std::make_unsigned_t<T>>::digits;

template <typename T> using bits_of = std::make_unsigned_t<T>;

// Unsigned type at least as wide as `unsigned int`, so small types are promoted without becoming signed.
template <typename U> using promoted_t = std::common_type_t<U, unsigned int>;

// Portable fallbacks; also used for integers wider than the compiler builtins support.
//
// Counts in place: each pair of bits becomes their sum, then each four, then each byte. Then the bytes are added by
// halves into the lowest one, which has room for 255. The masks are 0101..., 00110011... and 00001111...
template <typename U> constexpr unsigned int popcount_portable(U bits) noexcept {
  using wide = promoted_t<U>;
  constexpr wide ones = static_cast<wide>(~wide{0});
  auto sums = static_cast<wide>(bits);
  sums = static_cast<wide>(sums - ((sums >> 1) & (ones / 3)));
  sums = static_cast<wide>((sums & (ones / 5)) + ((sums >> 2) & (ones / 5)));
  sums = static_cast<wide>((sums + (sums >> 4)) & (ones / 17));
  for (unsigned int by = 8; by < std::numeric_limits<wide>::digits; by *= 2) {
    sums = static_cast<wide>(sums + (sums >> by));
  }
  return static_cast<unsigned int>(sums & 0xFF);
}

// Without an instruction for it compilers call their library. A kernel may have none, and that of GCC for AArch64
// counts in a floating-point register, which a kernel has switched off.
#if !(defined(__GNUC__) || defined(__clang__))
#define RELOCO_DETAIL_POPCOUNT_BUILTIN 0
#elif !defined(RELOCO_KERNEL) || defined(__POPCNT__) || defined(__riscv_zbb) || defined(__ARM_FEATURE_CSSC) ||         \
    (defined(__aarch64__) && defined(__ARM_NEON))
#define RELOCO_DETAIL_POPCOUNT_BUILTIN 1
#else
#define RELOCO_DETAIL_POPCOUNT_BUILTIN 0
#endif

template <typename U> constexpr unsigned int clz_portable(U bits) noexcept {
  unsigned int count = 0;
  while (bits != 0) {
    bits = static_cast<U>(bits >> 1);
    ++count;
  }
  return std::numeric_limits<U>::digits - count;
}

template <typename U> constexpr unsigned int ctz_portable(U bits) noexcept {
  if (bits == 0) {
    return std::numeric_limits<U>::digits;
  }
  unsigned int count = 0;
  while ((bits & 1u) == 0) {
    bits = static_cast<U>(bits >> 1);
    ++count;
  }
  return count;
}

template <typename U> constexpr U bswap_portable(U bits) noexcept {
  U out = 0;
  for (unsigned int i = 0; i < sizeof(U); ++i) {
    out = static_cast<U>((static_cast<promoted_t<U>>(out) << 8) | (static_cast<promoted_t<U>>(bits) & 0xFFu));
    bits = static_cast<U>(static_cast<promoted_t<U>>(bits) >> 8);
  }
  return out;
}

template <typename U> constexpr U bitreverse_portable(U bits) noexcept {
  U out = 0;
  for (unsigned int i = 0; i < std::numeric_limits<U>::digits; ++i) {
    out = static_cast<U>((static_cast<promoted_t<U>>(out) << 1) | (static_cast<promoted_t<U>>(bits) & 1u));
    bits = static_cast<U>(bits >> 1);
  }
  return out;
}

// Dispatchers: pick the narrowest builtin that covers U, else fall back to the portable loop.
template <typename U> constexpr unsigned int popcount_of(U bits) noexcept {
#if RELOCO_DETAIL_POPCOUNT_BUILTIN
  if constexpr (sizeof(U) <= sizeof(unsigned int)) {
    return static_cast<unsigned int>(__builtin_popcount(static_cast<unsigned int>(bits)));
  } else if constexpr (sizeof(U) <= sizeof(unsigned long)) {
    return static_cast<unsigned int>(__builtin_popcountl(static_cast<unsigned long>(bits)));
  } else if constexpr (sizeof(U) <= sizeof(unsigned long long)) {
    return static_cast<unsigned int>(__builtin_popcountll(static_cast<unsigned long long>(bits)));
  } else {
    return popcount_portable(bits);
  }
#else
  return popcount_portable(bits);
#endif
}

template <typename U> constexpr unsigned int clz_of(U bits) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  constexpr unsigned int width = std::numeric_limits<U>::digits;
  if (bits == 0) {
    return width;
  }
  if constexpr (sizeof(U) <= sizeof(unsigned int)) {
    return static_cast<unsigned int>(__builtin_clz(static_cast<unsigned int>(bits))) -
           (std::numeric_limits<unsigned int>::digits - width);
  } else if constexpr (sizeof(U) <= sizeof(unsigned long)) {
    return static_cast<unsigned int>(__builtin_clzl(static_cast<unsigned long>(bits))) -
           (std::numeric_limits<unsigned long>::digits - width);
  } else if constexpr (sizeof(U) <= sizeof(unsigned long long)) {
    return static_cast<unsigned int>(__builtin_clzll(static_cast<unsigned long long>(bits))) -
           (std::numeric_limits<unsigned long long>::digits - width);
  } else {
    return clz_portable(bits);
  }
#else
  return clz_portable(bits);
#endif
}

template <typename U> constexpr unsigned int ctz_of(U bits) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  if (bits == 0) {
    return std::numeric_limits<U>::digits;
  }
  if constexpr (sizeof(U) <= sizeof(unsigned int)) {
    return static_cast<unsigned int>(__builtin_ctz(static_cast<unsigned int>(bits)));
  } else if constexpr (sizeof(U) <= sizeof(unsigned long)) {
    return static_cast<unsigned int>(__builtin_ctzl(static_cast<unsigned long>(bits)));
  } else if constexpr (sizeof(U) <= sizeof(unsigned long long)) {
    return static_cast<unsigned int>(__builtin_ctzll(static_cast<unsigned long long>(bits)));
  } else {
    return ctz_portable(bits);
  }
#else
  return ctz_portable(bits);
#endif
}

template <typename U> constexpr U bswap_of(U bits) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  if constexpr (sizeof(U) == 1) {
    return bits;
  } else if constexpr (sizeof(U) == 2) {
    return static_cast<U>(__builtin_bswap16(static_cast<std::uint16_t>(bits)));
  } else if constexpr (sizeof(U) == 4) {
    return static_cast<U>(__builtin_bswap32(static_cast<std::uint32_t>(bits)));
  } else if constexpr (sizeof(U) == 8) {
    return static_cast<U>(__builtin_bswap64(static_cast<std::uint64_t>(bits)));
  } else {
    return bswap_portable(bits);
  }
#else
  return bswap_portable(bits);
#endif
}

// `RELOCO_HAS_BITREVERSE_BUILTIN` is only set on compilers that provide `__builtin_bitreverse*` (Clang).
#if defined(__has_builtin)
#if __has_builtin(__builtin_bitreverse8)
#define RELOCO_HAS_BITREVERSE_BUILTIN 1
#endif
#endif

template <typename U> constexpr U bitreverse_of(U bits) noexcept {
#ifdef RELOCO_HAS_BITREVERSE_BUILTIN
  if constexpr (sizeof(U) == 1) {
    return static_cast<U>(__builtin_bitreverse8(static_cast<std::uint8_t>(bits)));
  } else if constexpr (sizeof(U) == 2) {
    return static_cast<U>(__builtin_bitreverse16(static_cast<std::uint16_t>(bits)));
  } else if constexpr (sizeof(U) == 4) {
    return static_cast<U>(__builtin_bitreverse32(static_cast<std::uint32_t>(bits)));
  } else if constexpr (sizeof(U) == 8) {
    return static_cast<U>(__builtin_bitreverse64(static_cast<std::uint64_t>(bits)));
  } else {
    return bitreverse_portable(bits);
  }
#else
  return bitreverse_portable(bits);
#endif
}
#undef RELOCO_HAS_BITREVERSE_BUILTIN
#undef RELOCO_DETAIL_POPCOUNT_BUILTIN

} // namespace detail

/** @brief Number of bits set to 1. */
template <typename T> [[nodiscard]] constexpr unsigned int count_ones(T value) noexcept {
  detail::assert_bit_int<T>();
  return detail::popcount_of(static_cast<detail::bits_of<T>>(value));
}

/** @brief Number of bits set to 0. */
template <typename T> [[nodiscard]] constexpr unsigned int count_zeros(T value) noexcept {
  return detail::bit_width_of<T> - count_ones(value);
}

/** @brief Zero bits above the highest set bit; the full width for zero. */
template <typename T> [[nodiscard]] constexpr unsigned int leading_zeros(T value) noexcept {
  detail::assert_bit_int<T>();
  return detail::clz_of(static_cast<detail::bits_of<T>>(value));
}

/** @brief Zero bits below the lowest set bit; the full width for zero. */
template <typename T> [[nodiscard]] constexpr unsigned int trailing_zeros(T value) noexcept {
  detail::assert_bit_int<T>();
  return detail::ctz_of(static_cast<detail::bits_of<T>>(value));
}

/** @brief One bits above the highest zero bit. */
template <typename T> [[nodiscard]] constexpr unsigned int leading_ones(T value) noexcept {
  return leading_zeros(static_cast<T>(~static_cast<detail::bits_of<T>>(value)));
}

/** @brief One bits below the lowest zero bit. */
template <typename T> [[nodiscard]] constexpr unsigned int trailing_ones(T value) noexcept {
  return trailing_zeros(static_cast<T>(~static_cast<detail::bits_of<T>>(value)));
}

/** @brief Reverses the order of the bytes (for endianness conversion). */
template <typename T> [[nodiscard]] constexpr T swap_bytes(T value) noexcept {
  detail::assert_bit_int<T>();
  return static_cast<T>(detail::bswap_of(static_cast<detail::bits_of<T>>(value)));
}

/** @brief Reverses the order of all bits (bit 0 becomes the top bit). */
template <typename T> [[nodiscard]] constexpr T reverse_bits(T value) noexcept {
  detail::assert_bit_int<T>();
  return static_cast<T>(detail::bitreverse_of(static_cast<detail::bits_of<T>>(value)));
}

/** @brief Rotates bits left by `n` (taken modulo the width); bits shifted out reappear on the right. */
template <typename T> [[nodiscard]] constexpr T rotate_left(T value, unsigned int n) noexcept {
  detail::assert_bit_int<T>();
  using U = detail::bits_of<T>;
  constexpr unsigned int width = detail::bit_width_of<T>;
  n %= width;
  if (n == 0) {
    return value;
  }
  const auto bits = static_cast<U>(value);
  return static_cast<T>(static_cast<U>(static_cast<detail::promoted_t<U>>(bits) << n |
                                       static_cast<detail::promoted_t<U>>(bits) >> (width - n)));
}

/** @brief Rotates bits right by `n` (taken modulo the width). */
template <typename T> [[nodiscard]] constexpr T rotate_right(T value, unsigned int n) noexcept {
  constexpr unsigned int width = detail::bit_width_of<T>;
  return rotate_left(value, width - (n % width));
}

/**
 * @brief A number whose lowest @p n bits are set: 0 for an @p n of 0, and every bit from the width of `T` on. Unsigned
 * types only. `~T{0} >> (width - n)` is undefined for an @p n of 0, and `(T{1} << n) - 1` for the width.
 */
template <typename T> [[nodiscard]] constexpr T low_bits(unsigned int n) noexcept {
  static_assert(std::is_unsigned_v<T> && !std::is_same_v<T, bool>, "low_bits requires an unsigned integer");
  constexpr unsigned int width = detail::bit_width_of<T>;
  return n == 0 ? T{0} : static_cast<T>(static_cast<T>(~T{0}) >> (n < width ? width - n : 0U));
}

/** @brief `true` for 1, 2, 4, 8...; `false` for zero. Unsigned types only. */
template <typename T> [[nodiscard]] constexpr bool is_power_of_two(T value) noexcept {
  static_assert(std::is_unsigned_v<T> && !std::is_same_v<T, bool>, "is_power_of_two requires an unsigned integer");
  return value != 0 && (value & (value - 1)) == 0;
}

/** @brief Smallest power of two `>= value` (1 for 0); `error::integer_overflow` if it does not fit. */
template <typename T> [[nodiscard]] constexpr result<T> next_power_of_two(T value) noexcept {
  static_assert(std::is_unsigned_v<T> && !std::is_same_v<T, bool>, "next_power_of_two requires an unsigned integer");
  if (value <= 1) {
    return T{1};
  }
  const unsigned int shift = detail::bit_width_of<T> - leading_zeros(static_cast<T>(value - 1));
  if (shift >= detail::bit_width_of<T>) {
    return reloco::unexpected(error::integer_overflow);
  }
  return static_cast<T>(T{1} << shift);
}

/** @brief `ceil(a / b)` without overflow. `error::division_by_zero` if `b == 0`. Unsigned types only. */
template <typename T> [[nodiscard]] constexpr result<T> div_ceil(T a, T b) noexcept {
  static_assert(std::is_unsigned_v<T> && !std::is_same_v<T, bool>, "div_ceil requires an unsigned integer");
  if (b == 0) {
    return reloco::unexpected(error::division_by_zero);
  }
  const T quotient = static_cast<T>(a / b);
  return (a % b) != 0 ? static_cast<T>(quotient + 1) : quotient;
}

/** @brief Floor of log2; `error::invalid_argument` for zero or negative input. */
template <typename T> [[nodiscard]] result<unsigned int> ilog2(T value) noexcept {
  detail::assert_bit_int<T>();
  if (value <= 0) {
    return reloco::unexpected(error::invalid_argument);
  }
  return detail::bit_width_of<T> - 1 - leading_zeros(value);
}

/** @brief Floor of log10; `error::invalid_argument` for zero or negative input. */
template <typename T> [[nodiscard]] result<unsigned int> ilog10(T value) noexcept {
  detail::assert_bit_int<T>();
  if (value <= 0) {
    return reloco::unexpected(error::invalid_argument);
  }
  auto rest = static_cast<detail::bits_of<T>>(value);
  unsigned int digits = 0;
  while (rest >= 10) {
    rest = static_cast<detail::bits_of<T>>(rest / 10);
    ++digits;
  }
  return digits;
}

/** @brief `base` raised to `exp`; `error::integer_overflow` if the result does not fit in `T`. */
template <typename T> [[nodiscard]] constexpr result<T> checked_pow(T base, unsigned int exp) noexcept {
  detail::assert_bit_int<T>();
  T acc = 1;
  for (unsigned int i = 0; i < exp; ++i) {
    auto next = checked_mul(acc, base);
    if (!next) {
      return reloco::unexpected(next.error());
    }
    acc = *next;
  }
  return acc;
}

/** @brief `value << shift`; `error::integer_overflow` if `shift >= width`. */
template <typename T> [[nodiscard]] constexpr result<T> checked_shl(T value, unsigned int shift) noexcept {
  detail::assert_bit_int<T>();
  if (shift >= detail::bit_width_of<T>) {
    return reloco::unexpected(error::integer_overflow);
  }
  return static_cast<T>(static_cast<detail::bits_of<T>>(static_cast<detail::bits_of<T>>(value) << shift));
}

/** @brief `value >> shift`; `error::integer_overflow` if `shift >= width`. */
template <typename T> [[nodiscard]] constexpr result<T> checked_shr(T value, unsigned int shift) noexcept {
  detail::assert_bit_int<T>();
  if (shift >= detail::bit_width_of<T>) {
    return reloco::unexpected(error::integer_overflow);
  }
  return static_cast<T>(value >> shift);
}

/**
 * @brief The bits of @p from, read as a `To` of the same size: `std::bit_cast` limited to arithmetic types.
 * @details Every bit pattern is a valid value of a non-bool arithmetic type, so the result is always valid (like
 * Rust's `f64::to_bits`/`f64::from_bits`). `constexpr` only where the standard library has `std::bit_cast`.
 */
template <typename To, typename From> [[nodiscard]] inline To bit_cast(const From &from) noexcept {
  static_assert(sizeof(To) == sizeof(From), "bit_cast: the two types must have the same size");
  static_assert(std::is_arithmetic_v<To> && !std::is_same_v<To, bool> && std::is_arithmetic_v<From>,
                "bit_cast: only between arithmetic types (every bit pattern of the target is a valid value)");
#if RELOCO_DETAIL_HAS_STD_BIT_CAST
  return std::bit_cast<To>(from);
#else
  To to{};
  RELOCO_UNSAFE("to and from are distinct live objects of the same size (static_assert above), both trivially "
                "copyable arithmetic values") {
    std::memcpy(&to, &from, sizeof(To));
  }
  return to;
#endif
}

} // namespace reloco
