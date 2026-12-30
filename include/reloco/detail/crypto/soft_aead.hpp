// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file soft_aead.hpp
 * @brief ChaCha20-Poly1305 (RFC 8439) in portable code, for `aead.hpp` without a crypto library. It has no tables and
 * no branches that depend on secrets. AES cannot be written like that without being very slow, so it is not here.
 *
 * @warning This code is NOT meant for security. Nobody reviewed it, and it is not hardened against side channels or
 * faults. It is there for tests, for bringing up a system, and for uses where nothing depends on it being secure. A
 * product must use a proper crypto library instead of this fallback: define one of the `RELOCO_CRYPTO_*` macros (see
 * `digest.hpp`).
 */

#include "../../array.hpp"
#include "../../bit_ops.hpp"
#include "../../constant_time.hpp"
#include "../../secure_wipe.hpp"
#include "../../span.hpp"
#include "../compat.hpp"
#include "aead_kind.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::detail {

[[nodiscard]] constexpr std::uint32_t aead_load_u32(span<const std::byte> in, std::size_t at) noexcept {
  return std::to_integer<std::uint32_t>(in[at]) | std::to_integer<std::uint32_t>(in[at + 1U]) << 8U |
         std::to_integer<std::uint32_t>(in[at + 2U]) << 16U | std::to_integer<std::uint32_t>(in[at + 3U]) << 24U;
}
constexpr void aead_store_u32(span<std::byte> out, std::size_t at, std::uint32_t v) noexcept {
  for (std::size_t i = 0; i < 4; ++i) {
    out[at + i] = static_cast<std::byte>(v >> (8U * i) & 0xFFU);
  }
}

/** @brief The ChaCha20 stream. */
class chacha20 {
public:
  chacha20(span<const std::byte> key, span<const std::byte> nonce, std::uint32_t counter) noexcept {
    state_[0] = 0x61707865U;
    state_[1] = 0x3320646EU;
    state_[2] = 0x79622D32U;
    state_[3] = 0x6B206574U;
    for (std::size_t i = 0; i < 8; ++i) {
      state_[4U + i] = aead_load_u32(key, 4U * i);
    }
    state_[12] = counter;
    for (std::size_t i = 0; i < 3; ++i) {
      state_[13U + i] = aead_load_u32(nonce, 4U * i);
    }
  }
  chacha20(const chacha20 &) = delete;
  chacha20 &operator=(const chacha20 &) = delete;
  ~chacha20() { secure_wipe(state_); }

  /** @brief The next 64 bytes. */
  RELOCO_NOINLINE void block(array<std::byte, 64> &out) noexcept {
    array<std::uint32_t, 16> x = state_;
    for (int round = 0; round < 10; ++round) {
      quarter(x, 0, 4, 8, 12);
      quarter(x, 1, 5, 9, 13);
      quarter(x, 2, 6, 10, 14);
      quarter(x, 3, 7, 11, 15);
      quarter(x, 0, 5, 10, 15);
      quarter(x, 1, 6, 11, 12);
      quarter(x, 2, 7, 8, 13);
      quarter(x, 3, 4, 9, 14);
    }
    for (std::size_t i = 0; i < 16; ++i) {
      aead_store_u32(out.as_span(), 4U * i, x[i] + state_[i]);
    }
    ++state_[12];
    secure_wipe(x);
  }
  /** @brief data ^= stream; all but the last call have a multiple of 64 bytes. */
  void apply(span<std::byte> data) noexcept {
    array<std::byte, 64> stream{};
    while (!data.empty()) {
      block(stream);
      const std::size_t n = std::min<std::size_t>(data.size(), 64);
      for (std::size_t i = 0; i < n; ++i) {
        data[i] ^= stream[i];
      }
      data = data.subspan(n);
    }
    secure_wipe(stream);
  }

private:
  [[nodiscard]] static constexpr std::uint32_t turn(std::uint32_t v, unsigned n) noexcept {
    return reloco::rotate_left(v, n);
  }
  static constexpr void quarter(array<std::uint32_t, 16> &x, std::size_t a, std::size_t b, std::size_t c,
                                std::size_t d) noexcept {
    x[a] += x[b];
    x[d] = turn(x[d] ^ x[a], 16);
    x[c] += x[d];
    x[b] = turn(x[b] ^ x[c], 12);
    x[a] += x[b];
    x[d] = turn(x[d] ^ x[a], 8);
    x[c] += x[d];
    x[b] = turn(x[b] ^ x[c], 7);
  }

  array<std::uint32_t, 16> state_{};
};

/** @brief Poly1305, in five limbs of 26 bits. */
class poly1305 {
public:
  /** @brief @p key has 32 bytes, for one message only. */
  explicit poly1305(span<const std::byte> key) noexcept {
    const std::uint32_t k0 = aead_load_u32(key, 0);
    const std::uint32_t k1 = aead_load_u32(key, 4);
    const std::uint32_t k2 = aead_load_u32(key, 8);
    const std::uint32_t k3 = aead_load_u32(key, 12);
    r_[0] = k0 & 0x3FFFFFFU;
    r_[1] = (k0 >> 26U | k1 << 6U) & 0x3FFFF03U;
    r_[2] = (k1 >> 20U | k2 << 12U) & 0x3FFC0FFU;
    r_[3] = (k2 >> 14U | k3 << 18U) & 0x3F03FFFU;
    r_[4] = k3 >> 8U & 0x00FFFFFU;
    for (std::size_t i = 0; i < 4; ++i) {
      s_[i] = aead_load_u32(key, 16U + 4U * i);
    }
  }
  poly1305(const poly1305 &) = delete;
  poly1305 &operator=(const poly1305 &) = delete;
  ~poly1305() {
    secure_wipe(r_);
    secure_wipe(h_);
    secure_wipe(s_);
  }

  /** @brief Adds @p data, and zeros up to a multiple of 16 bytes, as RFC 8439 pads each part. */
  void update_padded(span<const std::byte> data) noexcept {
    while (data.size() >= 16) {
      block(data.first(16));
      data = data.subspan(16);
    }
    if (!data.empty()) {
      array<std::byte, 16> last{};
      last.as_span().first(data.size()).copy_from(data);
      block(last.as_span());
      secure_wipe(last);
    }
  }
  RELOCO_NOINLINE void finish(span<std::byte> tag) noexcept {
    carry();
    carry();
    // h - p, and whichever is not negative
    array<std::uint32_t, 5> g{};
    std::uint32_t c = 5;
    for (std::size_t i = 0; i < 5; ++i) {
      g[i] = h_[i] + c;
      c = g[i] >> 26U;
      g[i] &= 0x3FFFFFFU;
    }
    const auto reduce = static_cast<std::uint32_t>(ct_hide(0U - std::uint64_t{c})); // c is 1 if h >= p
    for (std::size_t i = 0; i < 5; ++i) {
      h_[i] = (h_[i] & ~reduce) | (g[i] & reduce);
    }
    const array<std::uint32_t, 4> words{h_[0] | h_[1] << 26U, h_[1] >> 6U | h_[2] << 20U, h_[2] >> 12U | h_[3] << 14U,
                                        h_[3] >> 18U | h_[4] << 8U};
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      sum = (sum >> 32U) + words[i] + s_[i];
      aead_store_u32(tag, 4U * i, static_cast<std::uint32_t>(sum));
    }
    secure_wipe(g);
  }

private:
  void block(span<const std::byte> in) noexcept {
    const std::uint32_t m0 = aead_load_u32(in, 0);
    const std::uint32_t m1 = aead_load_u32(in, 4);
    const std::uint32_t m2 = aead_load_u32(in, 8);
    const std::uint32_t m3 = aead_load_u32(in, 12);
    h_[0] += m0 & 0x3FFFFFFU;
    h_[1] += (m0 >> 26U | m1 << 6U) & 0x3FFFFFFU;
    h_[2] += (m1 >> 20U | m2 << 12U) & 0x3FFFFFFU;
    h_[3] += (m2 >> 14U | m3 << 18U) & 0x3FFFFFFU;
    h_[4] += m3 >> 8U | 1U << 24U;
    // h *= r modulo 2^130 - 5: what is above 2^130 counts five times at the bottom
    std::uint64_t c = 0;
    array<std::uint32_t, 5> next{};
    for (std::size_t i = 0; i < 5; ++i) {
      std::uint64_t sum = c;
      for (std::size_t k = 0; k < 5; ++k) {
        sum += std::uint64_t{h_[k]} * (k <= i ? r_[i - k] : std::uint64_t{r_[5U + i - k]} * 5U);
      }
      next[i] = static_cast<std::uint32_t>(sum) & 0x3FFFFFFU;
      c = sum >> 26U;
    }
    h_ = next;
    const std::uint64_t low = h_[0] + c * 5U;
    h_[0] = static_cast<std::uint32_t>(low) & 0x3FFFFFFU;
    h_[1] += static_cast<std::uint32_t>(low >> 26U);
  }
  void carry() noexcept {
    std::uint32_t c = 0;
    for (std::size_t i = 0; i < 5; ++i) {
      h_[i] += c;
      c = h_[i] >> 26U;
      h_[i] &= 0x3FFFFFFU;
    }
    h_[0] += c * 5U;
  }

  array<std::uint32_t, 5> r_{};
  array<std::uint32_t, 5> h_{};
  array<std::uint32_t, 4> s_{};
};

class soft_aead_engine {
public:
  static constexpr const char *name = "built-in";
  [[nodiscard]] static constexpr bool supports(aead_kind kind) noexcept { return kind == aead_kind::chacha20_poly1305; }

  soft_aead_engine() noexcept = default;
  soft_aead_engine(const soft_aead_engine &) = delete;
  soft_aead_engine &operator=(const soft_aead_engine &) = delete;
  ~soft_aead_engine() { secure_wipe(key_); }

  [[nodiscard]] bool begin(aead_kind kind, span<const std::byte> key) noexcept {
    if (!supports(kind)) {
      return false;
    }
    key_.as_span().copy_from(key);
    return true;
  }
  [[nodiscard]] bool seal(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<std::byte> tag) noexcept {
    chacha20(key_.as_span(), nonce, 1).apply(data);
    make_tag(nonce, with, data, tag);
    return true;
  }
  [[nodiscard]] bool open(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<const std::byte> tag) noexcept {
    array<std::byte, aead_tag_size> expected{};
    make_tag(nonce, with, data, expected.as_span());
    if (!ct_eq(span<const std::byte>(expected.as_span()), tag).declassify()) {
      return false;
    }
    chacha20(key_.as_span(), nonce, 1).apply(data);
    return true;
  }

private:
  RELOCO_NOINLINE void make_tag(span<const std::byte> nonce, span<const std::byte> with, span<const std::byte> data,
                                span<std::byte> tag) const noexcept {
    array<std::byte, 64> first{};
    chacha20(key_.as_span(), nonce, 0).block(first);
    poly1305 mac(first.as_span().first(32));
    secure_wipe(first);
    mac.update_padded(with);
    mac.update_padded(data);
    array<std::byte, 16> sizes{};
    aead_store_u32(sizes.as_span(), 0, static_cast<std::uint32_t>(with.size())); // both fit in 31 bits
    aead_store_u32(sizes.as_span(), 8, static_cast<std::uint32_t>(data.size()));
    mac.update_padded(sizes.as_span());
    mac.finish(tag);
  }

  array<std::byte, 32> key_{};
};

} // namespace reloco::detail
