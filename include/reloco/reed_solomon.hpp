// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file reed_solomon.hpp
 * @brief Reed-Solomon codes: bytes added to a message with which damaged bytes are found and repaired.
 *
 * @code
 * using code = reloco::reed_solomon<16>;                   // 16 more bytes, for up to 239 bytes of data
 * auto parity = code::encode(data);                        // array<std::byte, 16>, to be sent after the data
 *
 * auto fixed = code::decode(data, parity);                 // result<std::size_t>: how many bytes were wrong
 * auto better = code::decode(data, parity, lost);          // the offsets of bytes known to be bad
 * @endcode
 *
 * With `Parity` bytes, any `Parity / 2` wrong bytes are repaired wherever they are, or `Parity` if their places are
 * known, or a mix: twice the unknown ones and the known ones together must not exceed `Parity`. With more, `decode`
 * nearly always notices and leaves everything as it was; send a CRC as well if "nearly" is not enough.
 *
 * - Damage often comes in runs. Send several code words interleaved, a byte of each in turn, to share a run among them.
 * - `Field` and `FirstRoot` are for other systems' codes: the generator has the roots g^FirstRoot, g^(FirstRoot+1), ...
 *   The defaults are those of QR codes. The highest power comes first.
 * - Nothing is allocated. `decode` uses some 6 bytes of stack for each byte of parity.
 * - For losing whole packets, disks or blocks instead of bytes, see `erasure_code.hpp`.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "galois.hpp"
#include "int_ops.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief A Reed-Solomon code with @p Parity more bytes; see the file comment. */
template <std::size_t Parity, typename Field = gf256<>, std::size_t FirstRoot = 0> class reed_solomon {
  static_assert(Parity != 0 && Parity < 255, "reed_solomon: Parity is 1 to 254");

public:
  using parity_type = array<std::byte, Parity>;
  static constexpr std::size_t parity_size = Parity;
  static constexpr std::size_t max_data = 255U - Parity;

  /** @brief The parity of @p data, of at most `max_data` bytes. */
  [[nodiscard]] static constexpr parity_type encode(span<const std::byte> data) noexcept {
    RELOCO_ASSERT(data.size() <= max_data, "reed_solomon: too much data for one code word");
    parity_type out{};
    for (const std::byte b : data) {
      const std::byte factor = b ^ out[0];
      for (std::size_t i = 0; i + 1U < Parity; ++i) {
        out[i] = out[i + 1U];
      }
      out[Parity - 1U] = std::byte{0};
      Field::mul_add(out.as_span(), to_value(factor), generator.as_span());
    }
    return out;
  }

  /**
   * @brief Repairs @p data and @p parity; how many bytes were wrong. `bad_message` if there were too many, which
   * changes nothing. @p lost are offsets of bytes that may be wrong, where the parity goes on after the data.
   */
  [[nodiscard]] static result<std::size_t> decode(span<std::byte> data, span<std::byte> parity,
                                                  span<const std::size_t> lost = {}) noexcept {
    RELOCO_ASSERT(data.size() <= max_data && parity.size() == Parity, "reed_solomon: not a code word");
    const std::size_t size = data.size() + Parity;
    values syndromes{};
    if (!syndromes_of(data, parity, syndromes)) {
      return std::size_t{0};
    }
    if (lost.size() > Parity) {
      return reloco::unexpected(error::bad_message);
    }

    // The locator has a root 1/X for the place X of each error. It begins with the places that are known.
    poly locator{};
    locator[0] = 1;
    for (std::size_t i = 0; i < lost.size(); ++i) {
      RELOCO_ASSERT(lost[i] < size, "reed_solomon: lost byte outside of the code word");
      const value x = Field::power(size - 1U - lost[i]);
      for (std::size_t k = i + 1U; k != 0; --k) {
        locator[k] = Field::add(locator[k], Field::mul(locator[k - 1U], x));
      }
    }
    const std::size_t errors = find_locator(syndromes, locator, lost.size());
    if (errors > Parity || 2U * errors - lost.size() > Parity) {
      return reloco::unexpected(error::bad_message);
    }

    // The evaluator: syndromes * locator, modulo x^Parity.
    values evaluator{};
    for (std::size_t i = 0; i < Parity; ++i) {
      for (std::size_t k = 0; k <= i && k <= errors; ++k) {
        evaluator[i] = Field::add(evaluator[i], Field::mul(syndromes[i - k], locator[k]));
      }
    }

    // Twice over the places: nothing is changed before it is known that all is well.
    values fixes{};
    for (const bool change : {false, true}) {
      std::size_t found = 0;
      std::size_t wrong = 0;
      for (std::size_t at = 0; at < size && found < errors; ++at) {
        const std::size_t degree = size - 1U - at;
        const value root = Field::power(255U - degree); // 1/X
        if (evaluate(locator, errors + 1U, root) != 0) {
          continue;
        }
        if (!change) {
          // Forney: X^(1 - FirstRoot) * evaluator(1/X) / locator'(1/X)
          value slope = 0;
          const value square = Field::mul(root, root);
          for (std::size_t k = errors - (errors % 2U == 0 ? 1U : 0U);; k -= 2U) { // only the odd ones remain
            slope = Field::add(Field::mul(slope, square), locator[k]);
            if (k <= 1) {
              break;
            }
          }
          if (slope == 0) {
            return reloco::unexpected(error::bad_message);
          }
          const value shift = Field::power(degree * ((256U - FirstRoot % 255U) % 255U));
          fixes[found] = Field::mul(shift, Field::div(evaluate(evaluator, Parity, root), slope));
        } else {
          std::byte &b = at < data.size() ? data[at] : parity[at - data.size()];
          b ^= static_cast<std::byte>(fixes[found]);
          wrong += fixes[found] != 0 ? 1U : 0U;
        }
        ++found;
      }
      if (found != errors) {
        return reloco::unexpected(error::bad_message);
      }
      if (change) {
        return wrong;
      }
    }
    return reloco::unexpected(error::bad_message); // not reached
  }

private:
  using value = std::uint8_t;
  using values = array<value, Parity>;
  using poly = array<value, Parity + 1U>; // the constant first

  [[nodiscard]] static constexpr value to_value(std::byte b) noexcept { return std::to_integer<value>(b); }

  /** @brief (x - g^FirstRoot)(x - g^(FirstRoot+1))..., the highest power first and left out, as it is 1. */
  [[nodiscard]] static constexpr parity_type make_generator() noexcept {
    poly g{};
    g[0] = 1;
    for (std::size_t i = 0; i < Parity; ++i) {
      const value root = Field::power(FirstRoot + i);
      for (std::size_t k = i + 1U; k != 0; --k) {
        g[k] = Field::add(g[k], Field::mul(g[k - 1U], root));
      }
    }
    parity_type out{};
    for (std::size_t i = 0; i < Parity; ++i) {
      out[i] = static_cast<std::byte>(g[i + 1U]);
    }
    return out;
  }
  static constexpr parity_type generator = make_generator();

  /** @brief The word at each root of the generator; whether any is not 0. */
  [[nodiscard]] static bool syndromes_of(span<const std::byte> data, span<const std::byte> parity,
                                         values &out) noexcept {
    // From the parity that the data should have: most words are good, and this is quicker than the roots.
    const parity_type expected = encode(data);
    std::byte differs{0};
    for (std::size_t i = 0; i < Parity; ++i) {
      differs |= expected[i] ^ parity[i];
    }
    if (differs == std::byte{0}) {
      return false;
    }
    for (std::size_t i = 0; i < Parity; ++i) {
      const value root = Field::power(FirstRoot + i);
      value sum = 0;
      for (std::size_t k = 0; k < Parity; ++k) {
        sum = Field::add(Field::mul(sum, root), to_value(expected[k] ^ parity[k]));
      }
      out[i] = sum;
    }
    return true;
  }

  /** @brief p(x), of the first @p count coefficients. */
  template <typename Poly> [[nodiscard]] static value evaluate(const Poly &p, std::size_t count, value x) noexcept {
    value out = 0;
    while (count != 0) {
      --count;
      out = Field::add(Field::mul(out, x), p[count]);
    }
    return out;
  }

  /** @brief Berlekamp-Massey from the @p known places already in @p locator; the number of all. */
  [[nodiscard]] static std::size_t find_locator(const values &syndromes, poly &locator, std::size_t known) noexcept {
    poly before = locator;
    std::size_t length = known;
    for (std::size_t n = known; n < Parity; ++n) {
      value miss = 0;
      for (std::size_t k = 0; k <= n; ++k) {
        miss = Field::add(miss, Field::mul(locator[k], syndromes[n - k]));
      }
      for (std::size_t k = Parity; k != 0; --k) { // times x
        before[k] = before[k - 1U];
      }
      before[0] = 0;
      if (miss == 0) {
        continue;
      }
      const bool longer = saturating_product(length, 2U) <= saturating_sum(n, known);
      const value scale = Field::inverse(miss);
      for (std::size_t k = 0; k <= Parity; ++k) {
        const value old = locator[k];
        locator[k] = Field::add(old, Field::mul(miss, before[k]));
        if (longer) {
          before[k] = Field::mul(old, scale);
        }
      }
      if (longer) {
        length = n + 1U + known - length;
      }
    }
    return length;
  }
};

} // namespace reloco
