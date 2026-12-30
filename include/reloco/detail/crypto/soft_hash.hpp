// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file soft_hash.hpp
 * @brief SHA-1, SHA-256, SHA-384 and SHA-512 (FIPS 180-4) and HMAC (RFC 2104) in plain C++: the engine of `digest.hpp`
 * where no crypto library is chosen. It has no data-dependent branch or table.
 *
 * @warning This code is NOT meant for security. Nobody reviewed it, and it is not hardened against side channels or
 * faults. It is there for tests, for bringing up a system, and for uses where nothing depends on it being secure. A
 * product must use a proper crypto library instead of this fallback: define one of the `RELOCO_CRYPTO_*` macros (see
 * `digest.hpp`).
 */

#include "../../array.hpp"
#include "../../bit_ops.hpp"
#include "../../secure_wipe.hpp"
#include "../../span.hpp"
#include "hash_kind.hpp"
#include "soft_sha512.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::detail {

[[nodiscard]] constexpr std::uint32_t rotate_left(std::uint32_t v, unsigned by) noexcept {
  return reloco::rotate_left(v, by);
}

inline constexpr array<std::uint32_t, 64> sha256_constants{
    0x428A2F98U, 0x71374491U, 0xB5C0FBCFU, 0xE9B5DBA5U, 0x3956C25BU, 0x59F111F1U, 0x923F82A4U, 0xAB1C5ED5U,
    0xD807AA98U, 0x12835B01U, 0x243185BEU, 0x550C7DC3U, 0x72BE5D74U, 0x80DEB1FEU, 0x9BDC06A7U, 0xC19BF174U,
    0xE49B69C1U, 0xEFBE4786U, 0x0FC19DC6U, 0x240CA1CCU, 0x2DE92C6FU, 0x4A7484AAU, 0x5CB0A9DCU, 0x76F988DAU,
    0x983E5152U, 0xA831C66DU, 0xB00327C8U, 0xBF597FC7U, 0xC6E00BF3U, 0xD5A79147U, 0x06CA6351U, 0x14292967U,
    0x27B70A85U, 0x2E1B2138U, 0x4D2C6DFCU, 0x53380D13U, 0x650A7354U, 0x766A0ABBU, 0x81C2C92EU, 0x92722C85U,
    0xA2BFE8A1U, 0xA81A664BU, 0xC24B8B70U, 0xC76C51A3U, 0xD192E819U, 0xD6990624U, 0xF40E3585U, 0x106AA070U,
    0x19A4C116U, 0x1E376C08U, 0x2748774CU, 0x34B0BCB5U, 0x391C0CB3U, 0x4ED8AA4AU, 0x5B9CCA4FU, 0x682E6FF3U,
    0x748F82EEU, 0x78A5636FU, 0x84C87814U, 0x8CC70208U, 0x90BEFFFAU, 0xA4506CEBU, 0xBEF9A3F7U, 0xC67178F2U};

/** @brief One hash, a block at a time. */
class soft_hash {
public:
  using block_type = array<std::byte, 64>;

  void begin(hash_kind kind) noexcept {
    kind_ = kind;
    length_ = 0;
    if (kind == hash_kind::sha1) {
      h_ = {0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U, 0U, 0U, 0U};
    } else {
      h_ = {0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U, 0xA54FF53AU, 0x510E527FU, 0x9B05688CU, 0x1F83D9ABU, 0x5BE0CD19U};
    }
  }

  void update(span<const std::byte> data) noexcept {
    while (!data.empty()) {
      const std::size_t at = static_cast<std::size_t>(length_ % 64U);
      const std::size_t n = std::min<std::size_t>(64U - at, data.size());
      block_.as_span().subspan(at, n).copy_from(data.first(n));
      length_ += n;
      data = data.subspan(n);
      if (at + n == 64U) {
        compress();
      }
    }
  }

  /** @brief Writes as much of the hash as @p out holds, at most its size. */
  void finish(span<std::byte> out) noexcept {
    const std::uint64_t bits = length_ * 8U;
    std::size_t at = static_cast<std::size_t>(length_ % 64U);
    block_[at++] = std::byte{0x80};
    if (at > 56U) {
      block_.as_span().subspan(at).fill(std::byte{0});
      compress();
      at = 0;
    }
    block_.as_span().subspan(at).fill(std::byte{0});
    for (std::size_t i = 0; i < 8U; ++i) {
      block_[63U - i] = static_cast<std::byte>(bits >> (8U * i) & 0xFFU);
    }
    compress();
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[i] = static_cast<std::byte>(h_[i / 4U] >> (24U - 8U * (i % 4U)) & 0xFFU);
    }
  }

  void wipe() noexcept {
    secure_wipe(h_);
    secure_wipe(block_);
  }

private:
  void compress() noexcept {
    array<std::uint32_t, 16> w{}; // the last 16 words of the schedule
    for (std::size_t i = 0; i < 64U; ++i) {
      w[i / 4U] = w[i / 4U] << 8U | std::to_integer<std::uint32_t>(block_[i]);
    }
    if (kind_ == hash_kind::sha1) {
      compress_sha1(w);
    } else {
      compress_sha256(w);
    }
  }

  void compress_sha1(array<std::uint32_t, 16> &w) noexcept {
    std::uint32_t a = h_[0];
    std::uint32_t b = h_[1];
    std::uint32_t c = h_[2];
    std::uint32_t d = h_[3];
    std::uint32_t e = h_[4];
    for (std::size_t t = 0; t < 80U; ++t) {
      if (t >= 16U) {
        w[t % 16U] = rotate_left(w[(t + 13U) % 16U] ^ w[(t + 8U) % 16U] ^ w[(t + 2U) % 16U] ^ w[t % 16U], 1);
      }
      std::uint32_t f = b ^ c ^ d;
      std::uint32_t k = t < 40U ? 0x6ED9EBA1U : 0xCA62C1D6U;
      if (t < 20U) {
        f = (b & c) | (~b & d);
        k = 0x5A827999U;
      } else if (t >= 40U && t < 60U) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDCU;
      }
      const std::uint32_t next = rotate_left(a, 5) + f + e + w[t % 16U] + k;
      e = d;
      d = c;
      c = rotate_left(b, 30);
      b = a;
      a = next;
    }
    h_[0] += a;
    h_[1] += b;
    h_[2] += c;
    h_[3] += d;
    h_[4] += e;
  }

  void compress_sha256(array<std::uint32_t, 16> &w) noexcept {
    const auto turn = [](std::uint32_t v, unsigned x, unsigned y, unsigned z) noexcept {
      return rotate_left(v, 32U - x) ^ rotate_left(v, 32U - y) ^ rotate_left(v, 32U - z);
    };
    array<std::uint32_t, 8> s = h_;
    for (std::size_t t = 0; t < 64U; ++t) {
      if (t >= 16U) {
        const std::uint32_t x = w[(t + 1U) % 16U];
        const std::uint32_t y = w[(t + 14U) % 16U];
        w[t % 16U] += (rotate_left(x, 25) ^ rotate_left(x, 14) ^ x >> 3U) + w[(t + 9U) % 16U] +
                      (rotate_left(y, 15) ^ rotate_left(y, 13) ^ y >> 10U);
      }
      const std::uint32_t one =
          s[7] + turn(s[4], 6, 11, 25) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + sha256_constants[t] + w[t % 16U];
      const std::uint32_t two = turn(s[0], 2, 13, 22) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
      s = {one + two, s[0], s[1], s[2], s[3] + one, s[4], s[5], s[6]};
    }
    for (std::size_t i = 0; i < 8U; ++i) {
      h_[i] += s[i];
    }
  }

  array<std::uint32_t, 8> h_{};
  block_type block_{};
  std::uint64_t length_{0};
  hash_kind kind_{hash_kind::sha256};
};

/** @brief The built-in engine, with `soft_hash`, or `soft_sha512` for the larger ones. */
template <typename Hash> class basic_soft_engine {
public:
  static constexpr const char *name = "built-in";
  basic_soft_engine() noexcept = default;
  basic_soft_engine(const basic_soft_engine &) = delete;
  basic_soft_engine &operator=(const basic_soft_engine &) = delete;
  ~basic_soft_engine() {
    if (keyed_) {
      hash_.wipe();
      secure_wipe(key_);
    }
  }

  [[nodiscard]] bool begin(hash_kind kind) noexcept {
    kind_ = kind;
    hash_.begin(kind);
    return true;
  }
  [[nodiscard]] bool begin_keyed(hash_kind kind, span<const std::byte> key) noexcept {
    kind_ = kind;
    keyed_ = true;
    key_ = {};
    if (key.size() > key_.size()) {
      hash_.begin(kind);
      hash_.update(key);
      hash_.finish(key_.as_span().first(hash_size(kind)));
    } else {
      key_.as_span().first(key.size()).copy_from(key);
    }
    flip_key(std::byte{0x36});
    hash_.begin(kind);
    hash_.update(key_.as_span());
    return true;
  }
  [[nodiscard]] bool update(span<const std::byte> data) noexcept {
    hash_.update(data);
    return true;
  }
  [[nodiscard]] bool finish(span<std::byte> out) noexcept {
    hash_.finish(out);
    if (keyed_) {
      flip_key(std::byte{0x36 ^ 0x5C});
      hash_.begin(kind_);
      hash_.update(key_.as_span());
      hash_.update(out);
      hash_.finish(out);
    }
    return true;
  }

private:
  void flip_key(std::byte with) noexcept {
    for (std::size_t i = 0; i < key_.size(); ++i) {
      key_[i] ^= with;
    }
  }
  Hash hash_{};
  typename Hash::block_type key_{};
  hash_kind kind_{hash_kind::sha256};
  bool keyed_{false};
};
using soft_engine = basic_soft_engine<soft_hash>;
using soft_engine_512 = basic_soft_engine<soft_sha512>;

} // namespace reloco::detail
