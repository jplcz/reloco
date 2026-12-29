// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file shamir.hpp
 * @brief Shamir's secret sharing: a secret in several parts, of which any few together give it back, and fewer say
 * nothing about it. For the key of a backup, say, which three of five people can open.
 *
 * @code
 * reloco::array<std::byte, 64> random;                                      // (needed - 1) * key.size() bytes, new
 * ones for (std::uint8_t n = 1; n <= 5; ++n) { auto ok = reloco::shamir_share(key, random, n, part); // any 3 of them
 * will do give_away(n, part);
 * }
 *
 * const reloco::shamir_part parts[] = {{2, a}, {5, b}, {3, c}};
 * auto ok = reloco::shamir_combine(parts, key);                             // result<void>
 * @endcode
 *
 * - The number of a part belongs to it: it is of no use without.
 * - With too few parts, or a wrong one, `shamir_combine` gives something else and cannot know. If that matters, share a
 *   checksum along with the secret, or keep a hash of it.
 * - The random bytes must be fit for keys, be the same for all parts of a secret, never be used again, and be wiped
 *   (`secure_wipe.hpp`) once all parts are made.
 * - Bytes are elements of GF(2^8) modulo x^8 + x^4 + x^3 + x + 1, that of AES, as in most other programs. The time does
 *   not depend on the secret, but it does on the numbers of the parts.
 *
 * @warning Crypto libraries have no function for this, so it is always reloco's own code. It is NOT meant for security:
 * nobody reviewed it, and it is not hardened. Where a secret has to be safe, use a reviewed implementation instead.
 */

#include "constant_time.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief One part of a secret, and its number. */
struct RELOCO_POINTER shamir_part {
  std::uint8_t number{0};
  span<const std::byte> bytes{};
};

namespace detail {

/** @brief The product in GF(2^8) modulo 0x11B; without a branch or a table, which would tell what @p a and @p b are. */
[[nodiscard]] inline unsigned shamir_mul(unsigned a, unsigned b) noexcept {
  unsigned out = 0;
  for (unsigned i = 0; i < 8; ++i) {
    out ^= (0U - (b >> i & 1U)) & a;
    a = (a << 1U) ^ ((0U - (a >> 7U & 1U)) & 0x11BU);
  }
  return static_cast<unsigned>(ct_hide(out));
}
/** @brief 1 / @p a, that is a^254. */
[[nodiscard]] inline unsigned shamir_inverse(unsigned a) noexcept {
  unsigned out = 1;
  for (unsigned i = 0; i < 7; ++i) { // 254 has 7 ones and then a 0
    out = shamir_mul(shamir_mul(out, out), a);
  }
  return shamir_mul(out, out);
}

} // namespace detail

/**
 * @brief Part @p number, 1 to 255, of @p secret, in @p out, which has the same size. As many parts will be needed as
 * @p random is times as long as the secret, and one more. `invalid_argument` if a size is wrong or the number is 0.
 */
[[nodiscard]] inline result<void> shamir_share(span<const std::byte> secret, span<const std::byte> random,
                                               std::uint8_t number, span<std::byte> out) noexcept {
  if (secret.empty() || number == 0 || out.size() != secret.size() || random.size() % secret.size() != 0 ||
      random.size() / secret.size() > 254) {
    return reloco::unexpected(error::invalid_argument);
  }
  for (std::size_t i = 0; i < secret.size(); ++i) {
    unsigned v = 0; // a polynomial whose constant is the secret, at x = number
    for (std::size_t at = random.size() + i; at >= secret.size();) {
      at -= secret.size();
      v = detail::shamir_mul(v ^ std::to_integer<unsigned>(random[at]), number);
    }
    out[i] = static_cast<std::byte>(v) ^ secret[i];
  }
  return {};
}

/**
 * @brief The secret of @p parts, as many as are needed or more, in @p out. `invalid_argument` if there are none, if
 * they are not all as long as @p out, or if a number is 0 or there twice; it cannot know whether they are the right
 * ones.
 */
[[nodiscard]] inline result<void> shamir_combine(span<const shamir_part> parts, span<std::byte> out) noexcept {
  if (parts.empty() || out.empty()) {
    return reloco::unexpected(error::invalid_argument);
  }
  for (std::size_t i = 0; i < parts.size(); ++i) {
    bool good = parts[i].number != 0 && parts[i].bytes.size() == out.size();
    for (std::size_t k = 0; k < i; ++k) {
      good = good && parts[k].number != parts[i].number;
    }
    if (!good) {
      return reloco::unexpected(error::invalid_argument);
    }
  }
  for (std::byte &b : out) {
    b = std::byte{0};
  }
  for (const shamir_part &p : parts) {
    unsigned above = 1; // Lagrange's factor for this part, at x = 0
    unsigned below = 1;
    for (const shamir_part &other : parts) {
      if (other.number != p.number) {
        above = detail::shamir_mul(above, other.number);
        below = detail::shamir_mul(below, static_cast<unsigned>(other.number ^ p.number));
      }
    }
    const unsigned factor = detail::shamir_mul(above, detail::shamir_inverse(below));
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[i] ^= static_cast<std::byte>(detail::shamir_mul(factor, std::to_integer<unsigned>(p.bytes[i])));
    }
  }
  return {};
}

} // namespace reloco
