// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file bch.hpp
 * @brief BCH codes: a few bytes added to a block with which wrong bits are found and repaired, as NAND flash needs.
 *
 * @code
 * using code = reloco::bch<13, 8>;                        // 8 bits anywhere in up to 1010 bytes
 * reloco::array<std::byte, code::parity_size> parity;     // 13 bytes
 * code::encode(page, parity.as_span());
 *
 * auto fixed = code::decode(page, parity.as_span());      // result<std::size_t>: how many bits were wrong
 * @endcode
 *
 * `bch<M, T>` corrects @p T bits in a word of at most 2^M - 1 bits, parity included, and needs M * T bits of parity or
 * a few less: 13 for 512 bytes, 14 for 1 KiB. With more wrong bits `decode` mostly notices, and changes nothing; add a
 * CRC if you have to be sure. When errors come in bursts instead, `reed_solomon.hpp` does better.
 *
 * - No large tables and no allocation; `decode` uses some 10 bytes of stack for each bit that it can correct. Blocks
 *   without errors take only as long as `encode`. Looking for errors takes time in proportion to T times the bits.
 * - Erased flash, all ones, is not a valid word. If erased pages are read, check for them first.
 * - Bits count from the highest of the first byte. The generator is the usual one, of the powers 1 to 2T of a root of
 *   the primitive polynomial that Linux's `lib/bch` uses too.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "galois.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

namespace detail {

inline constexpr array<std::uint32_t, 12> bch_polynomials{0x13,  0x25,  0x43,   0x83,   0x11D,  0x211,
                                                          0x409, 0x805, 0x1053, 0x201B, 0x402B, 0x8003};

/** @brief GF(2^M), whose elements but 0 are the powers of 2. */
template <unsigned M> struct bch_field {
  static constexpr std::uint32_t order = (std::uint32_t{1} << M) - 1U;

  [[nodiscard]] static constexpr std::uint32_t mul(std::uint32_t a, std::uint32_t b) noexcept {
    return gf_mul(a, b, bch_polynomials[M - 4U], M);
  }
  [[nodiscard]] static constexpr std::uint32_t power(std::uint32_t base, std::uint32_t n) noexcept {
    std::uint32_t out = 1;
    for (; n != 0; n >>= 1U) {
      if ((n & 1U) != 0) {
        out = mul(out, base);
      }
      base = mul(base, base);
    }
    return out;
  }
  [[nodiscard]] static constexpr std::uint32_t inverse(std::uint32_t a) noexcept { return power(a, order - 1U); }
};

/** @brief Whether @p e is the smallest of e, 2e, 4e, ... modulo 2^M - 1, which have the same minimal polynomial. */
template <unsigned M> [[nodiscard]] constexpr bool bch_leads(std::uint32_t e) noexcept {
  for (std::uint32_t k = e * 2U % bch_field<M>::order; k != e; k = k * 2U % bch_field<M>::order) {
    if (k < e) {
      return false;
    }
  }
  return true;
}

/** @brief The polynomial of ones and zeros with the least degree that is 0 at 2^E: bit i is the factor of x^i. */
template <unsigned M, std::uint32_t E> [[nodiscard]] constexpr std::uint32_t make_bch_minimal() noexcept {
  using field = bch_field<M>;
  array<std::uint32_t, M + 1U> p{};
  p[0] = 1;
  std::size_t degree = 0;
  std::uint32_t k = E;
  do { // times (x + 2^k)
    const std::uint32_t root = field::power(2, k);
    ++degree;
    for (std::size_t i = degree; i != 0; --i) {
      p[i] = p[i - 1U] ^ field::mul(p[i], root);
    }
    p[0] = field::mul(p[0], root);
    k = k * 2U % field::order;
  } while (k != E);
  std::uint32_t out = 0;
  for (std::size_t i = 0; i <= degree; ++i) {
    out |= p[i] << i;
  }
  return out;
}
// One constant for each, so that no single one takes the compiler too many steps.
template <unsigned M, std::uint32_t E> inline constexpr std::uint32_t bch_minimal = make_bch_minimal<M, E>();

template <std::size_t Words> struct bch_poly {
  array<std::uint32_t, Words> bits{}; // that of x^0 is the lowest of the first
  std::size_t degree{0};

  [[nodiscard]] constexpr bool test(std::size_t i) const noexcept { return (bits[i / 32U] >> (i % 32U) & 1U) != 0; }
  [[nodiscard]] constexpr bch_poly times(std::uint32_t by) const noexcept {
    bch_poly out;
    std::size_t shift = 0;
    for (; by != 0; by >>= 1U, ++shift) {
      if ((by & 1U) != 0) {
        for (std::size_t i = 0; i <= degree; ++i) {
          out.bits[(i + shift) / 32U] ^= static_cast<std::uint32_t>(test(i)) << ((i + shift) % 32U);
        }
      }
    }
    out.degree = degree + shift - 1U;
    return out;
  }
};
template <unsigned M, unsigned T> [[nodiscard]] constexpr auto make_bch_generator() noexcept {
  if constexpr (T == 0) {
    bch_poly<1> one;
    one.bits[0] = 1;
    return one;
  } else {
    constexpr auto before = make_bch_generator<M, T - 1U>();
    bch_poly<(M * T) / 32U + 1U> wider;
    for (std::size_t i = 0; i < before.bits.size(); ++i) {
      wider.bits[i] = before.bits[i];
    }
    wider.degree = before.degree;
    if constexpr (bch_leads<M>(2U * T - 1U)) {
      return wider.times(bch_minimal<M, 2U * T - 1U>);
    } else {
      return wider;
    }
  }
}

} // namespace detail

/** @brief A code that corrects @p T bits in words of up to 2^M - 1; see the file comment. */
template <unsigned M, unsigned T> class bch {
  static_assert(M >= 4 && M <= 15, "bch: M is 4 to 15");
  static_assert(T != 0 && T <= 64 && 2U * T < (1U << M) - 1U, "bch: T is 1 to 64, and far below the size of a word");

  using field = detail::bch_field<M>;
  static constexpr auto generator = detail::make_bch_generator<M, T>();

public:
  static constexpr std::size_t correctable = T;
  static constexpr std::size_t parity_bits = generator.degree;
  /** @brief In bytes; the bits left over are the lowest of the last, and are 0. */
  static constexpr std::size_t parity_size = (parity_bits + 7U) / 8U;
  static_assert(parity_bits + 8U <= field::order, "bch: no room for data: a larger M or a smaller T is needed");
  /** @brief The most data for one word, in bytes. */
  static constexpr std::size_t max_data = (field::order - parity_bits) / 8U;

  /** @brief Writes the parity of @p data, `parity_size` bytes. */
  static constexpr void encode(span<const std::byte> data, span<std::byte> parity) noexcept {
    RELOCO_ASSERT(data.size() <= max_data && parity.size() == parity_size, "bch: wrong size");
    const words rest = remainder(data);
    for (std::size_t i = 0; i < parity_size; ++i) {
      parity[i] = static_cast<std::byte>(byte_of(rest, i));
    }
  }

  /** @brief Repairs @p data and @p parity; how many bits were wrong. `bad_message` if there were too many, which
   * changes nothing. */
  [[nodiscard]] static result<std::size_t> decode(span<std::byte> data, span<std::byte> parity) noexcept {
    RELOCO_ASSERT(data.size() <= max_data && parity.size() == parity_size, "bch: wrong size");
    words rest = remainder(data);
    std::uint32_t differs = 0;
    for (std::size_t i = 0; i < parity_size; ++i) {
      const std::uint32_t d = (byte_of(rest, i) ^ std::to_integer<std::uint32_t>(parity[i])) &
                              (i + 1U == parity_size ? 0xFFU << (8U * parity_size - parity_bits) & 0xFFU : 0xFFU);
      differs |= d;
      set_byte(rest, i, d);
    }
    if (differs == 0) {
      return std::size_t{0};
    }

    array<element, T + 1U> locator{};
    const std::size_t errors = find_locator(rest, locator);
    if (errors > T) {
      return reloco::unexpected(error::bad_message);
    }
    // Every place in turn (Chien): locator(1/X), whose terms change by a fixed factor from one place to the next.
    const std::size_t size = data.size() * 8U + parity_bits;
    array<std::uint16_t, T> places{};
    std::size_t found = 0;
    array<element, T + 1U> terms = locator; // for X = 2^0, the last bit
    for (std::size_t degree = 0; degree < size && found < errors; ++degree) {
      std::uint32_t sum = 0;
      for (std::size_t k = 0; k <= errors; ++k) {
        sum ^= terms[k];
        for (std::size_t halvings = 0; halvings < k; ++halvings) {
          terms[k] = halved(terms[k]);
        }
      }
      if (sum == 0) {
        places[found] = static_cast<std::uint16_t>(size - 1U - degree);
        ++found;
      }
    }
    if (found != errors) {
      return reloco::unexpected(error::bad_message);
    }
    for (std::size_t i = 0; i < found; ++i) {
      const std::size_t at = places[i];
      std::byte &b = at / 8U < data.size() ? data[at / 8U] : parity[at / 8U - data.size()];
      b ^= std::byte{0x80} >> (at % 8U);
    }
    return found;
  }

private:
  using element = std::uint16_t;
  static constexpr std::size_t word_count = (parity_bits + 31U) / 32U;
  using words = array<std::uint32_t, word_count>; // the highest power is the highest bit of the first

  /** @brief The generator without its highest power, placed as in `words`. */
  [[nodiscard]] static constexpr words make_feedback() noexcept {
    words out{};
    for (std::size_t i = 0; i < parity_bits; ++i) {
      const std::size_t at = parity_bits - 1U - i;
      out[at / 32U] |= static_cast<std::uint32_t>(generator.test(i)) << (31U - at % 32U);
    }
    return out;
  }
  static constexpr words feedback = make_feedback();

  /** @brief data * x^parity_bits modulo the generator. */
  [[nodiscard]] static constexpr words remainder(span<const std::byte> data) noexcept {
    words r{};
    for (const std::byte b : data) {
      std::uint32_t in = std::to_integer<std::uint32_t>(b) << 24U;
      for (int bit = 0; bit < 8; ++bit, in <<= 1U) {
        const std::uint32_t mask = 0U - ((r[0] ^ in) >> 31U);
        for (std::size_t i = 0; i < word_count; ++i) {
          const std::uint32_t next = i + 1U < word_count ? r[i + 1U] >> 31U : 0U;
          r[i] = (r[i] << 1U | next) ^ (feedback[i] & mask);
        }
      }
    }
    return r;
  }
  [[nodiscard]] static constexpr std::uint32_t byte_of(const words &w, std::size_t i) noexcept {
    return w[i / 4U] >> (24U - 8U * (i % 4U)) & 0xFFU;
  }
  static constexpr void set_byte(words &w, std::size_t i, std::uint32_t v) noexcept {
    const std::size_t shift = 24U - 8U * (i % 4U);
    w[i / 4U] = (w[i / 4U] & ~(0xFFU << shift)) | v << shift;
  }
  /** @brief v / 2 */
  [[nodiscard]] static constexpr element halved(std::uint32_t v) noexcept {
    return static_cast<element>((v ^ ((v & 1U) != 0 ? detail::bch_polynomials[M - 4U] : 0U)) >> 1U);
  }

  /** @brief Berlekamp-Massey; the number of errors, or more than T. */
  [[nodiscard]] static std::size_t find_locator(const words &rest, array<element, T + 1U> &locator) noexcept {
    array<element, 2U * T> syndromes{};
    for (std::size_t j = 0; j < 2U * T; ++j) {
      if (j % 2U != 0) { // those of even powers are squares of others
        syndromes[j] = static_cast<element>(field::mul(syndromes[j / 2U], syndromes[j / 2U]));
        continue;
      }
      const std::uint32_t x = field::power(2, static_cast<std::uint32_t>(j + 1U));
      std::uint32_t sum = 0;
      for (std::size_t i = 0; i < parity_bits; ++i) {
        sum = field::mul(sum, x) ^ (rest[i / 32U] >> (31U - i % 32U) & 1U);
      }
      syndromes[j] = static_cast<element>(sum);
    }
    array<element, T + 1U> before{};
    before[0] = 1;
    locator[0] = 1;
    std::size_t length = 0;
    for (std::size_t n = 0; n < 2U * T; ++n) {
      std::uint32_t miss = 0;
      for (std::size_t k = 0; k <= n && k <= T; ++k) {
        miss ^= field::mul(locator[k], syndromes[n - k]);
      }
      for (std::size_t k = T; k != 0; --k) { // times x
        before[k] = before[k - 1U];
      }
      before[0] = 0;
      if (miss == 0) {
        continue;
      }
      const bool longer = 2U * length <= n;
      if (longer && n + 1U - length > T) {
        return T + 1U;
      }
      const std::uint32_t scale = longer ? field::inverse(miss) : 0U;
      for (std::size_t k = 0; k <= T; ++k) {
        const element old = locator[k];
        locator[k] = static_cast<element>(old ^ field::mul(miss, before[k]));
        if (longer) {
          before[k] = static_cast<element>(field::mul(old, scale));
        }
      }
      if (longer) {
        length = n + 1U - length;
      }
    }
    return length;
  }
};

} // namespace reloco
