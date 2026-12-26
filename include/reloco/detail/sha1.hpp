// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sha1.hpp
 * @brief SHA-1 (RFC 3174) of a short text, because the WebSocket handshake is defined with it. Not for anything that
 * has to be secure: SHA-1 is broken.
 */

#include "../array.hpp"
#include "../span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

[[nodiscard]] constexpr std::uint32_t sha1_rotate(std::uint32_t v, unsigned by) noexcept {
  return v << by | v >> (32U - by);
}

/** @brief The byte at @p i of @p data with its padding, which is @p total bytes long. */
[[nodiscard]] inline std::uint32_t sha1_byte(span<const std::byte> data, std::size_t i, std::size_t total) noexcept {
  if (i < data.size()) {
    return std::to_integer<std::uint32_t>(data[i]);
  }
  if (i == data.size()) {
    return 0x80U;
  }
  const std::size_t from_end = total - 1U - i;
  return from_end < 8 ? static_cast<std::uint32_t>((std::uint64_t{data.size()} * 8U) >> (8U * from_end)) & 0xFFU : 0U;
}

[[nodiscard]] inline array<std::byte, 20> sha1(span<const std::byte> data) noexcept {
  array<std::uint32_t, 5> h{0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U};
  const std::size_t total = (data.size() + 8U) / 64U * 64U + 64U;
  for (std::size_t block = 0; block < total; block += 64) {
    array<std::uint32_t, 16> w{}; // the last 16 words of the schedule
    for (std::size_t i = 0; i < 64; ++i) {
      w[i / 4U] = w[i / 4U] << 8U | sha1_byte(data, block + i, total);
    }
    std::uint32_t a = h[0];
    std::uint32_t b = h[1];
    std::uint32_t c = h[2];
    std::uint32_t d = h[3];
    std::uint32_t e = h[4];
    for (std::size_t t = 0; t < 80; ++t) {
      if (t >= 16) {
        w[t % 16U] = sha1_rotate(w[(t + 13U) % 16U] ^ w[(t + 8U) % 16U] ^ w[(t + 2U) % 16U] ^ w[t % 16U], 1);
      }
      std::uint32_t f = b ^ c ^ d;
      std::uint32_t k = t < 40 ? 0x6ED9EBA1U : 0xCA62C1D6U;
      if (t < 20) {
        f = (b & c) | (~b & d);
        k = 0x5A827999U;
      } else if (t >= 40 && t < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDCU;
      }
      const std::uint32_t next = sha1_rotate(a, 5) + f + e + w[t % 16U] + k;
      e = d;
      d = c;
      c = sha1_rotate(b, 30);
      b = a;
      a = next;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
  }
  array<std::byte, 20> out{};
  for (std::size_t i = 0; i < out.size(); ++i) {
    out[i] = static_cast<std::byte>(h[i / 4U] >> (24U - 8U * (i % 4U)) & 0xFFU);
  }
  return out;
}

} // namespace reloco::detail
