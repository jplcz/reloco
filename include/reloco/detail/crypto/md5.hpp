// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file md5.hpp
 * @brief MD5 (RFC 1321), only for the digest logins of old devices (`http_auth.hpp`), which know nothing else.
 *
 * @warning This is reloco's own code, and NOT meant for security. MD5 itself is broken as well: no crypto library makes
 * it any better, and some do not have it any more. Take SHA-256 of a proper crypto library (`digest.hpp`) wherever
 * there is a choice.
 */

#include "../../array.hpp"
#include "../../bit_ops.hpp"
#include "../../span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class md5_hasher {
public:
  using digest_type = array<std::byte, 16>;

  md5_hasher &update(span<const std::byte> data) & noexcept RELOCO_LIFETIMEBOUND {
    for (const std::byte b : data) {
      block_[static_cast<std::size_t>(size_ % 64U)] = b;
      if (++size_ % 64U == 0) {
        mix();
      }
    }
    return *this;
  }
  [[nodiscard]] digest_type finish() & noexcept {
    const std::uint64_t bits = size_ * 8U;
    put(std::byte{0x80});
    while (size_ % 64U != 56) {
      put(std::byte{0});
    }
    for (unsigned i = 0; i < 64; i += 8) {
      put(static_cast<std::byte>(bits >> i & 0xFFU));
    }
    digest_type out{};
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[i] = static_cast<std::byte>(state_[i / 4] >> (8U * (i % 4U)) & 0xFFU);
    }
    return out;
  }

private:
  static constexpr array<std::uint32_t, 64> sines{
      0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
      0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
      0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
      0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
      0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
      0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
      0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
      0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
  static constexpr array<std::uint8_t, 16> turns{7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};

  void put(std::byte b) noexcept { (void)update(array<std::byte, 1>{b}.as_span()); }
  void mix() noexcept {
    array<std::uint32_t, 4> s = state_;
    for (unsigned i = 0; i < 64; ++i) {
      const std::uint32_t b = s[1];
      const std::uint32_t c = s[2];
      const std::uint32_t d = s[3];
      const std::uint32_t f = i < 16   ? ((b & c) | (~b & d))
                              : i < 32 ? ((d & b) | (~d & c))
                              : i < 48 ? (b ^ c ^ d)
                                       : (c ^ (b | ~d));
      const unsigned at = (i < 16 ? i : i < 32 ? 5 * i + 1 : i < 48 ? 3 * i + 5 : 7 * i) % 16U;
      std::uint32_t word = 0;
      for (unsigned k = 0; k < 4; ++k) {
        word |= std::to_integer<std::uint32_t>(block_[4U * at + k]) << (8U * k);
      }
      const std::uint32_t sum = s[0] + f + sines[i] + word;
      s = {d, b + rotate_left(sum, turns[i / 16U * 4U + i % 4U]), b, c};
    }
    for (std::size_t i = 0; i < 4; ++i) {
      state_[i] += s[i];
    }
  }

  array<std::uint32_t, 4> state_{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
  array<std::byte, 64> block_{};
  std::uint64_t size_{0};
};

} // namespace reloco::detail
