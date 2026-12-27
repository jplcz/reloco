// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file galois.hpp
 * @brief Arithmetic in GF(2^8), the field of 256 elements that Reed-Solomon, RAID-6 and other codes compute in.
 *
 * @code
 * using field = reloco::gf256<>;                      // x^8 + x^4 + x^3 + x^2 + 1, as QR codes and RAID-6 use
 * field::add(a, b); field::mul(a, b); field::div(a, b);
 * field::mul_add(parity, 3, data);                    // parity[i] += 3 * data[i], for whole blocks
 * @endcode
 *
 * `gf256<Poly, Generator>` takes another polynomial, such as 0x187 (CCSDS) or 0x11B (AES, whose generator is 3).
 * `gf_mode::table` (the default) has 766 bytes of read-only data; `gf_mode::bitwise` has none and is several times
 * slower. Blocks are fast with both: `mul` and `mul_add` for spans make two tables of 16 bytes for their factor.
 *
 * The time that tables and branches take depends on the values: do not build ciphers from this.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief How `gf256` multiplies. */
enum class gf_mode {
  bitwise, ///< No table.
  table,   ///< Tables of logarithms and powers.
};

namespace detail {

/** @brief a * b, modulo @p poly, which has @p bits bits below its highest. */
[[nodiscard]] constexpr std::uint32_t gf_mul(std::uint32_t a, std::uint32_t b, std::uint32_t poly,
                                             unsigned bits) noexcept {
  std::uint32_t out = 0;
  for (; b != 0; b >>= 1U) {
    if ((b & 1U) != 0) {
      out ^= a;
    }
    a <<= 1U;
    if ((a >> bits) != 0) {
      a ^= poly;
    }
  }
  return out;
}

struct gf256_tables {
  array<std::uint8_t, 510> power{}; // twice around, so that a sum of two logarithms needs no modulo
  array<std::uint8_t, 256> log{};
  bool complete{false};
};
template <unsigned Poly, unsigned Generator> [[nodiscard]] constexpr gf256_tables make_gf256_tables() noexcept {
  gf256_tables t;
  std::uint32_t v = 1;
  bool repeated = false;
  for (std::size_t i = 0; i < 255; ++i) {
    t.power[i] = static_cast<std::uint8_t>(v);
    t.power[i + 255U] = static_cast<std::uint8_t>(v);
    t.log[v] = static_cast<std::uint8_t>(i);
    v = gf_mul(v, Generator, Poly, 8);
    repeated = repeated || (v == 1 && i != 254);
  }
  t.complete = v == 1 && !repeated;
  return t;
}
template <unsigned Poly, unsigned Generator>
inline constexpr gf256_tables gf256_table = make_gf256_tables<Poly, Generator>();

} // namespace detail

/** @brief GF(2^8) modulo @p Poly, whose elements but 0 are the powers of @p Generator. See the file comment. */
template <unsigned Poly = 0x11D, unsigned Generator = 2, gf_mode Mode = gf_mode::table> class gf256 {
  static_assert(Poly > 0xFF && Poly <= 0x1FF, "gf256: Poly has degree 8");
  static_assert(Generator > 1 && Generator <= 0xFF && detail::make_gf256_tables<Poly, Generator>().complete,
                "gf256: the powers of Generator modulo Poly must be all 255 elements but 0");

public:
  using value_type = std::uint8_t;

  /** @brief The same as subtraction. */
  [[nodiscard]] static constexpr value_type add(value_type a, value_type b) noexcept {
    return static_cast<value_type>(a ^ b);
  }
  [[nodiscard]] static constexpr value_type mul(value_type a, value_type b) noexcept {
    if constexpr (Mode == gf_mode::table) {
      return a == 0 || b == 0 ? value_type{0}
                              : tables().power[static_cast<std::size_t>(tables().log[a]) + tables().log[b]];
    } else {
      return static_cast<value_type>(detail::gf_mul(a, b, Poly, 8));
    }
  }
  /** @brief 1 / @p a, which must not be 0. */
  [[nodiscard]] static constexpr value_type inverse(value_type a) noexcept {
    RELOCO_ASSERT(a != 0, "gf256: division by zero");
    if constexpr (Mode == gf_mode::table) {
      return tables().power[255U - tables().log[a]];
    } else { // a^254
      value_type out = 1;
      value_type square = a;
      for (int i = 0; i < 7; ++i) {
        square = mul(square, square);
        out = mul(out, square);
      }
      return out;
    }
  }
  /** @brief @p a / @p b, which must not be 0. */
  [[nodiscard]] static constexpr value_type div(value_type a, value_type b) noexcept { return mul(a, inverse(b)); }
  /** @brief Generator^@p n. */
  [[nodiscard]] static constexpr value_type power(std::size_t n) noexcept {
    n %= 255U;
    if constexpr (Mode == gf_mode::table) {
      return tables().power[n];
    } else {
      value_type out = 1;
      for (value_type square = static_cast<value_type>(Generator); n != 0; n >>= 1U) {
        if ((n & 1U) != 0) {
          out = mul(out, square);
        }
        square = mul(square, square);
      }
      return out;
    }
  }

  /** @brief to[i] += factor * from[i]. The two have the same size, and do not overlap. */
  static constexpr void mul_add(span<std::byte> to, value_type factor, span<const std::byte> from) noexcept {
    RELOCO_ASSERT(to.size() == from.size(), "gf256: blocks of different sizes");
    if (factor == 0) {
      return;
    }
    const nibbles t(factor);
    for (std::size_t i = 0; i < to.size(); ++i) {
      to[i] ^= t.times(from[i]);
    }
  }
  /** @brief block[i] *= factor. */
  static constexpr void mul(span<std::byte> block, value_type factor) noexcept {
    const nibbles t(factor);
    for (std::byte &b : block) {
      b = t.times(b);
    }
  }

private:
  [[nodiscard]] static constexpr const detail::gf256_tables &tables() noexcept {
    return detail::gf256_table<Poly, Generator>;
  }

  /** @brief The products of one factor with every half of a byte. */
  struct nibbles {
    array<std::byte, 16> low{};
    array<std::byte, 16> high{};

    constexpr explicit nibbles(value_type factor) noexcept {
      for (std::size_t i = 0; i < 16; ++i) {
        low[i] = static_cast<std::byte>(gf256::mul(factor, static_cast<value_type>(i)));
        high[i] = static_cast<std::byte>(gf256::mul(factor, static_cast<value_type>(i << 4U)));
      }
    }
    [[nodiscard]] constexpr std::byte times(std::byte b) const noexcept {
      const auto v = std::to_integer<std::size_t>(b);
      return low[v & 15U] ^ high[v >> 4U];
    }
  };
};

} // namespace reloco
