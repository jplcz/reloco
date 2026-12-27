// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file soft_curve25519.hpp
 * @brief reloco's own Ed25519 (RFC 8032) and X25519 (RFC 7748), behind `signature.hpp` and `key_exchange.hpp` when no
 * crypto library is chosen. It is small rather than fast. What it does with a secret does not depend on the secret:
 * no branch, and no place in memory. Its working memory is in the object, not on the stack.
 *
 * @warning This code is NOT meant for security. Nobody reviewed it, and it is not hardened against side channels or
 * faults. It is there for tests, for bringing up a system, and for uses where nothing depends on it being secure. A
 * product must use a proper crypto library instead of this fallback: define one of the `RELOCO_CRYPTO_*` macros (see
 * `digest.hpp`).
 */

#include "../../array.hpp"
#include "../../constant_time.hpp"
#include "../../secure_wipe.hpp"
#include "../../span.hpp"
#include "../compat.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class soft_sha512 {
public:
  soft_sha512() noexcept = default;
  soft_sha512(const soft_sha512 &) = delete;
  soft_sha512 &operator=(const soft_sha512 &) = delete;
  ~soft_sha512() {
    secure_wipe(h_);
    secure_wipe(s_);
    secure_wipe(w_);
  }

  void begin() noexcept {
    h_ = {0x6A09E667F3BCC908U, 0xBB67AE8584CAA73BU, 0x3C6EF372FE94F82BU, 0xA54FF53A5F1D36F1U,
          0x510E527FADE682D1U, 0x9B05688C2B3E6C1FU, 0x1F83D9ABFB41BD6BU, 0x5BE0CD19137E2179U};
    size_ = 0;
  }
  void update(span<const std::byte> data) noexcept {
    for (const std::byte b : data) {
      put(b);
    }
  }
  /** @brief Writes 64 bytes. */
  void finish(span<std::byte> out) noexcept {
    const std::uint64_t bits = size_ * 8U;
    put(std::byte{0x80});
    while (size_ % 128U != 112U) {
      put(std::byte{0});
    }
    for (int i = 0; i < 8; ++i) { // the upper half of the size
      put(std::byte{0});
    }
    for (std::size_t i = 0; i < 8; ++i) {
      put(static_cast<std::byte>(bits >> (56U - 8U * i) & 0xFFU));
    }
    for (std::size_t i = 0; i < 64; ++i) {
      out[i] = static_cast<std::byte>(h_[i / 8U] >> (56U - 8U * (i % 8U)) & 0xFFU);
    }
  }

private:
  static constexpr array<std::uint64_t, 80> k{
      0x428A2F98D728AE22U, 0x7137449123EF65CDU, 0xB5C0FBCFEC4D3B2FU, 0xE9B5DBA58189DBBCU, 0x3956C25BF348B538U,
      0x59F111F1B605D019U, 0x923F82A4AF194F9BU, 0xAB1C5ED5DA6D8118U, 0xD807AA98A3030242U, 0x12835B0145706FBEU,
      0x243185BE4EE4B28CU, 0x550C7DC3D5FFB4E2U, 0x72BE5D74F27B896FU, 0x80DEB1FE3B1696B1U, 0x9BDC06A725C71235U,
      0xC19BF174CF692694U, 0xE49B69C19EF14AD2U, 0xEFBE4786384F25E3U, 0x0FC19DC68B8CD5B5U, 0x240CA1CC77AC9C65U,
      0x2DE92C6F592B0275U, 0x4A7484AA6EA6E483U, 0x5CB0A9DCBD41FBD4U, 0x76F988DA831153B5U, 0x983E5152EE66DFABU,
      0xA831C66D2DB43210U, 0xB00327C898FB213FU, 0xBF597FC7BEEF0EE4U, 0xC6E00BF33DA88FC2U, 0xD5A79147930AA725U,
      0x06CA6351E003826FU, 0x142929670A0E6E70U, 0x27B70A8546D22FFCU, 0x2E1B21385C26C926U, 0x4D2C6DFC5AC42AEDU,
      0x53380D139D95B3DFU, 0x650A73548BAF63DEU, 0x766A0ABB3C77B2A8U, 0x81C2C92E47EDAEE6U, 0x92722C851482353BU,
      0xA2BFE8A14CF10364U, 0xA81A664BBC423001U, 0xC24B8B70D0F89791U, 0xC76C51A30654BE30U, 0xD192E819D6EF5218U,
      0xD69906245565A910U, 0xF40E35855771202AU, 0x106AA07032BBD1B8U, 0x19A4C116B8D2D0C8U, 0x1E376C085141AB53U,
      0x2748774CDF8EEB99U, 0x34B0BCB5E19B48A8U, 0x391C0CB3C5C95A63U, 0x4ED8AA4AE3418ACBU, 0x5B9CCA4F7763E373U,
      0x682E6FF3D6B2B8A3U, 0x748F82EE5DEFB2FCU, 0x78A5636F43172F60U, 0x84C87814A1F0AB72U, 0x8CC702081A6439ECU,
      0x90BEFFFA23631E28U, 0xA4506CEBDE82BDE9U, 0xBEF9A3F7B2C67915U, 0xC67178F2E372532BU, 0xCA273ECEEA26619CU,
      0xD186B8C721C0C207U, 0xEADA7DD6CDE0EB1EU, 0xF57D4F7FEE6ED178U, 0x06F067AA72176FBAU, 0x0A637DC5A2C898A6U,
      0x113F9804BEF90DAEU, 0x1B710B35131C471BU, 0x28DB77F523047D84U, 0x32CAAB7B40C72493U, 0x3C9EBE0A15C9BEBCU,
      0x431D67C49C100D4CU, 0x4CC5D4BECB3E42B6U, 0x597F299CFC657E2AU, 0x5FCB6FAB3AD6FAECU, 0x6C44198C4A475817U};

  [[nodiscard]] static constexpr std::uint64_t turn(std::uint64_t v, unsigned n) noexcept {
    return v >> n | v << (64U - n);
  }
  void put(std::byte b) noexcept {
    const std::size_t at = static_cast<std::size_t>(size_ % 128U);
    w_[at / 8U] = w_[at / 8U] << 8U | std::to_integer<std::uint64_t>(b);
    ++size_;
    if (at == 127U) {
      block();
    }
  }
  RELOCO_NOINLINE void block() noexcept {
    array<std::uint64_t, 8> &s = s_;
    s = h_;
    for (std::size_t i = 0; i < 80; ++i) {
      if (i >= 16) {
        const std::uint64_t a = w_[(i + 1U) % 16U];
        const std::uint64_t b = w_[(i + 14U) % 16U];
        w_[i % 16U] += w_[(i + 9U) % 16U] + (turn(a, 1) ^ turn(a, 8) ^ a >> 7U) + (turn(b, 19) ^ turn(b, 61) ^ b >> 6U);
      }
      const std::uint64_t t = s[7] + (turn(s[4], 14) ^ turn(s[4], 18) ^ turn(s[4], 41)) +
                              ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w_[i % 16U];
      const std::uint64_t u =
          (turn(s[0], 28) ^ turn(s[0], 34) ^ turn(s[0], 39)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
      s[7] = s[6];
      s[6] = s[5];
      s[5] = s[4];
      s[4] = s[3] + t;
      s[3] = s[2];
      s[2] = s[1];
      s[1] = s[0];
      s[0] = t + u;
    }
    for (std::size_t i = 0; i < 8; ++i) {
      h_[i] += s[i];
    }
  }

  array<std::uint64_t, 8> h_{};
  array<std::uint64_t, 8> s_{};
  array<std::uint64_t, 16> w_{};
  std::uint64_t size_{0};
};

/** @brief Numbers modulo 2^255 - 19, as eight words, not always reduced. */
using fe25519 = array<std::uint32_t, 8>;

/** @brief r += carry * 2^256, which is 38 for each. */
inline void fe_fold(fe25519 &r, std::uint64_t carry) noexcept {
  for (int round = 0; round < 2; ++round) {
    carry *= 38U;
    for (std::uint32_t &v : r) {
      carry += v;
      v = static_cast<std::uint32_t>(carry);
      carry >>= 32U;
    }
  }
}
[[nodiscard]] RELOCO_NOINLINE inline fe25519 fe_add(const fe25519 &a, const fe25519 &b) noexcept {
  fe25519 r{};
  std::uint64_t carry = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    carry += std::uint64_t{a[i]} + b[i];
    r[i] = static_cast<std::uint32_t>(carry);
    carry >>= 32U;
  }
  fe_fold(r, carry);
  return r;
}
[[nodiscard]] RELOCO_NOINLINE inline fe25519 fe_sub(const fe25519 &a, const fe25519 &b) noexcept {
  fe25519 r{};
  std::uint64_t borrow = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    const std::uint64_t v = std::uint64_t{a[i]} - b[i] - borrow;
    r[i] = static_cast<std::uint32_t>(v);
    borrow = v >> 63U;
  }
  for (int round = 0; round < 2; ++round) {
    borrow *= 38U;
    for (std::uint32_t &w : r) {
      const std::uint64_t v = std::uint64_t{w} - borrow;
      w = static_cast<std::uint32_t>(v);
      borrow = v >> 63U;
    }
  }
  return r;
}
[[nodiscard]] RELOCO_NOINLINE inline fe25519 fe_mul(const fe25519 &a, const fe25519 &b) noexcept {
  fe25519 r{};
  array<std::uint32_t, 16> t{};
  for (std::size_t i = 0; i < 8; ++i) {
    std::uint64_t carry = 0;
    for (std::size_t j = 0; j < 8; ++j) {
      carry += std::uint64_t{a[i]} * b[j] + t[i + j];
      t[i + j] = static_cast<std::uint32_t>(carry);
      carry >>= 32U;
    }
    t[i + 8U] = static_cast<std::uint32_t>(carry);
  }
  std::uint64_t carry = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    carry += std::uint64_t{t[i + 8U]} * 38U + t[i];
    r[i] = static_cast<std::uint32_t>(carry);
    carry >>= 32U;
  }
  fe_fold(r, carry);
  secure_wipe(t);
  return r;
}
/** @brief The one representation below 2^255 - 19. */
RELOCO_NOINLINE inline void fe_reduce(fe25519 &r) noexcept {
  for (int round = 0; round < 2; ++round) {
    std::uint64_t carry = std::uint64_t{r[7] >> 31U} * 19U;
    r[7] &= 0x7FFFFFFFU;
    for (std::uint32_t &v : r) {
      carry += v;
      v = static_cast<std::uint32_t>(carry);
      carry >>= 32U;
    }
  }
  fe25519 less{}; // r + 19, whose bit 255 tells whether r is too large
  std::uint64_t carry = 19;
  for (std::size_t i = 0; i < 8; ++i) {
    carry += r[i];
    less[i] = static_cast<std::uint32_t>(carry);
    carry >>= 32U;
  }
  const std::uint32_t take = 0U - (less[7] >> 31U);
  less[7] &= 0x7FFFFFFFU;
  for (std::size_t i = 0; i < 8; ++i) {
    r[i] = (r[i] & ~take) | (less[i] & take);
  }
}
/** @brief Swaps them if @p bit is 1. */
inline void fe_swap(fe25519 &a, fe25519 &b, std::uint32_t bit) noexcept {
  const auto mask = static_cast<std::uint32_t>(ct_hide(0U - std::uint64_t{bit}));
  for (std::size_t i = 0; i < 8; ++i) {
    const std::uint32_t t = (a[i] ^ b[i]) & mask;
    a[i] ^= t;
    b[i] ^= t;
  }
}
/** @brief a^(2^255 - 21), the inverse. */
[[nodiscard]] inline fe25519 fe_invert(const fe25519 &a) noexcept {
  fe25519 r = a;
  for (int i = 253; i >= 0; --i) {
    r = fe_mul(r, r);
    if (i != 2 && i != 4) {
      r = fe_mul(r, a);
    }
  }
  return r;
}
/** @brief a^(2^252 - 3), for square roots. */
[[nodiscard]] inline fe25519 fe_power_2523(const fe25519 &a) noexcept {
  fe25519 r = a;
  for (int i = 250; i >= 0; --i) {
    r = fe_mul(r, r);
    if (i != 1) {
      r = fe_mul(r, a);
    }
  }
  return r;
}
[[nodiscard]] inline std::uint32_t load_le32(span<const std::byte> in, std::size_t at) noexcept {
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    v |= std::to_integer<std::uint32_t>(in[at + i]) << (8U * i);
  }
  return v;
}
inline void words_from(array<std::uint32_t, 8> &r, span<const std::byte> in) noexcept {
  for (std::size_t i = 0; i < 8; ++i) {
    r[i] = load_le32(in, 4U * i);
  }
}
inline void words_to(span<std::byte> out, const array<std::uint32_t, 8> &a) noexcept {
  for (std::size_t i = 0; i < 32; ++i) {
    out[i] = static_cast<std::byte>(a[i / 4U] >> (8U * (i % 4U)) & 0xFFU);
  }
}

/** @brief Numbers modulo the order of the base point. */
class scalar25519 {
public:
  using words = array<std::uint32_t, 8>;

  /** @brief r = r * 2 + (a if @p bit), for r and a below the order. */
  static void step(words &r, const words &a, std::uint32_t bit) noexcept {
    add(r, r, 0xFFFFFFFFU);
    add(r, a, static_cast<std::uint32_t>(ct_hide(0U - std::uint64_t{bit})));
  }
  /** @brief r = the number in the 64 bytes at @p in. */
  static void reduce(words &r, span<const std::byte> in) noexcept {
    constexpr words one{1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U};
    r = {};
    for (std::size_t i = 512; i-- != 0;) {
      step(r, one, std::to_integer<std::uint32_t>(in[i / 8U]) >> (i % 8U) & 1U);
    }
  }
  /** @brief r = a * b, for a and b below the order. */
  static void multiply(words &r, const words &a, const words &b) noexcept {
    r = {};
    for (std::size_t i = 256; i-- != 0;) {
      step(r, a, b[i / 32U] >> (i % 32U) & 1U);
    }
  }
  /** @brief r += a & mask, for both below the order. */
  RELOCO_NOINLINE static void add(words &r, words a, std::uint32_t mask) noexcept {
    std::uint64_t carry = 0;
    for (std::size_t i = 0; i < 8; ++i) {
      carry += std::uint64_t{r[i]} + (a[i] & mask);
      r[i] = static_cast<std::uint32_t>(carry);
      carry >>= 32U;
    }
    words less{};
    const std::uint32_t keep = 0U - minus_order(less, r); // all ones if r was below the order
    for (std::size_t i = 0; i < 8; ++i) {
      r[i] = (r[i] & keep) | (less[i] & ~keep);
    }
  }
  [[nodiscard]] static bool below_order(const words &a) noexcept {
    words less{};
    return minus_order(less, a) != 0;
  }

private:
  static constexpr words order{0x5CF5D3EDU, 0x5812631AU, 0xA2F79CD6U, 0x14DEF9DEU,
                               0x00000000U, 0x00000000U, 0x00000000U, 0x10000000U};

  /** @brief out = a - order; 1 if that is negative. */
  static std::uint32_t minus_order(words &out, const words &a) noexcept {
    std::uint64_t borrow = 0;
    for (std::size_t i = 0; i < 8; ++i) {
      const std::uint64_t v = std::uint64_t{a[i]} - order[i] - borrow;
      out[i] = static_cast<std::uint32_t>(v);
      borrow = v >> 63U;
    }
    return static_cast<std::uint32_t>(borrow);
  }
};

class soft_x25519 {
public:
  soft_x25519() noexcept = default;
  soft_x25519(const soft_x25519 &) = delete;
  soft_x25519 &operator=(const soft_x25519 &) = delete;
  ~soft_x25519() { wipe(); }

  /** @brief All of them 32 bytes. */
  void run(span<const std::byte> scalar, span<const std::byte> point, span<std::byte> out) noexcept {
    constexpr fe25519 a24{121665U, 0U, 0U, 0U, 0U, 0U, 0U, 0U};
    words_from(x_, point);
    x_[7] &= 0x7FFFFFFFU;
    a_ = {1U};
    c_ = {};
    b_ = x_;
    d_ = {1U};
    for (std::size_t i = 255; i-- != 0;) {
      std::uint32_t byte = std::to_integer<std::uint32_t>(scalar[i / 8U]);
      byte = i / 8U == 0 ? byte & 0xF8U : i / 8U == 31U ? (byte & 0x7FU) | 0x40U : byte;
      const std::uint32_t bit = byte >> (i % 8U) & 1U;
      fe_swap(a_, b_, bit);
      fe_swap(c_, d_, bit);
      e_ = fe_add(a_, c_);
      a_ = fe_sub(a_, c_);
      c_ = fe_add(b_, d_);
      b_ = fe_sub(b_, d_);
      d_ = fe_mul(e_, e_);
      f_ = fe_mul(a_, a_);
      a_ = fe_mul(c_, a_);
      c_ = fe_mul(b_, e_);
      e_ = fe_add(a_, c_);
      a_ = fe_sub(a_, c_);
      b_ = fe_mul(a_, a_);
      c_ = fe_sub(d_, f_);
      a_ = fe_mul(c_, a24);
      a_ = fe_add(a_, d_);
      c_ = fe_mul(c_, a_);
      a_ = fe_mul(d_, f_);
      d_ = fe_mul(b_, x_);
      b_ = fe_mul(e_, e_);
      fe_swap(a_, b_, bit);
      fe_swap(c_, d_, bit);
    }
    e_ = fe_invert(c_);
    a_ = fe_mul(a_, e_);
    fe_reduce(a_);
    words_to(out, a_);
    wipe();
  }

private:
  void wipe() noexcept {
    for (fe25519 *const v : {&a_, &b_, &c_, &d_, &e_, &f_}) {
      RELOCO_UNSAFE("a member of this object") { secure_wipe(*v); }
    }
  }

  fe25519 x_{};
  fe25519 a_{};
  fe25519 b_{};
  fe25519 c_{};
  fe25519 d_{};
  fe25519 e_{};
  fe25519 f_{};
};

class soft_ed25519 {
public:
  soft_ed25519() noexcept = default;
  soft_ed25519(const soft_ed25519 &) = delete;
  soft_ed25519 &operator=(const soft_ed25519 &) = delete;
  ~soft_ed25519() { wipe(); }

  /** @brief The public key, of 32 bytes, for @p seed, of 32. */
  void public_key(span<const std::byte> seed, span<std::byte> out) noexcept {
    expand(seed);
    base();
    multiply(secret_);
    pack(out);
    wipe();
  }
  /** @brief Signs with @p seed, whose public key is @p key; @p out has 64 bytes. */
  void sign(span<const std::byte> seed, span<const std::byte> key, span<const std::byte> message,
            span<std::byte> out) noexcept {
    expand(seed);
    sha_.begin(); // the number that is used once
    sha_.update(hash_.as_span().subspan(32));
    sha_.update(message);
    sha_.finish(hash_.as_span());
    scalar25519::reduce(once_, hash_.as_span());
    base();
    multiply(once_);
    pack(out.first(32));
    challenge(out.first(32), key, message);
    // secret_ is below 2^255, not below the order: reduce it by adding it bit by bit
    constexpr words one{1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U};
    s_ = {};
    for (std::size_t i = 256; i-- != 0;) {
      scalar25519::step(s_, one, secret_[i / 32U] >> (i % 32U) & 1U);
    }
    secret_ = s_;
    scalar25519::multiply(s_, secret_, challenge_);
    scalar25519::add(s_, once_, 0xFFFFFFFFU);
    words_to(out.subspan(32), s_);
    wipe();
  }
  /** @brief As RFC 8032 has it, without the cofactor; keys and numbers that are not reduced are refused. */
  [[nodiscard]] bool verify(span<const std::byte> key, span<const std::byte> message,
                            span<const std::byte> signature) noexcept {
    words_from(s_, signature.subspan(32));
    if (!scalar25519::below_order(s_) || !unpack_negative(key)) {
      return false;
    }
    challenge(signature.first(32), key, message);
    multiply(challenge_); // -challenge * key
    for (std::size_t i = 0; i < 4; ++i) {
      kept_[i] = p_[i];
    }
    base();
    multiply(s_);
    for (std::size_t i = 0; i < 4; ++i) {
      q_[i] = kept_[i];
    }
    add(p_, q_, t_);
    array<std::byte, 32> r{};
    pack(r.as_span());
    return ct_eq(span<const std::byte>(r.as_span()), signature.first(32)).declassify();
  }

private:
  using words = scalar25519::words;
  using point = array<fe25519, 4>; // X, Y, Z, T with x = X / Z, y = Y / Z, x * y = T / Z

  static constexpr fe25519 d{0x135978A3U, 0x75EB4DCAU, 0x4141D8ABU, 0x00700A4DU,
                             0x7779E898U, 0x8CC74079U, 0x2B6FFE73U, 0x52036CEEU};
  static constexpr fe25519 twice_d{0x26B2F159U, 0xEBD69B94U, 0x8283B156U, 0x00E0149AU,
                                   0xEEF3D130U, 0x198E80F2U, 0x56DFFCE7U, 0x2406D9DCU};
  static constexpr fe25519 base_x{0x8F25D51AU, 0xC9562D60U, 0x9525A7B2U, 0x692CC760U,
                                  0xFDD6DC5CU, 0xC0A4E231U, 0xCD6E53FEU, 0x216936D3U};
  static constexpr fe25519 base_y{0x66666658U, 0x66666666U, 0x66666666U, 0x66666666U,
                                  0x66666666U, 0x66666666U, 0x66666666U, 0x66666666U};
  static constexpr fe25519 root_of_minus_one{0x4A0EA0B0U, 0xC4EE1B27U, 0xAD2FE478U, 0x2F431806U,
                                             0x3DFBD7A7U, 0x2B4D0099U, 0x4FC1DF0BU, 0x2B832480U};

  void wipe() noexcept {
    secure_wipe(hash_);
    secure_wipe(secret_);
    secure_wipe(once_);
    secure_wipe(p_);
    secure_wipe(q_);
    secure_wipe(same_);
    secure_wipe(t_);
  }
  void expand(span<const std::byte> seed) noexcept {
    sha_.begin();
    sha_.update(seed);
    sha_.finish(hash_.as_span());
    words_from(secret_, hash_.as_span());
    secret_[0] &= 0xFFFFFFF8U;
    secret_[7] = (secret_[7] & 0x7FFFFFFFU) | 0x40000000U;
  }
  void challenge(span<const std::byte> r, span<const std::byte> key, span<const std::byte> message) noexcept {
    sha_.begin();
    sha_.update(r);
    sha_.update(key);
    sha_.update(message);
    sha_.finish(hash_.as_span());
    scalar25519::reduce(challenge_, hash_.as_span());
  }

  void base() noexcept {
    q_[0] = base_x;
    q_[1] = base_y;
    q_[2] = {1U};
    q_[3] = fe_mul(q_[0], q_[1]);
  }
  using work = array<fe25519, 8>;
  /** @brief a += b, for a point that may have the same value. */
  static void add(point &a, const point &b, work &t) noexcept {
    t[0] = fe_sub(a[1], a[0]);
    t[4] = fe_sub(b[1], b[0]);
    t[0] = fe_mul(t[0], t[4]);
    t[1] = fe_add(a[0], a[1]);
    t[4] = fe_add(b[0], b[1]);
    t[1] = fe_mul(t[1], t[4]);
    t[2] = fe_mul(a[3], b[3]);
    t[2] = fe_mul(t[2], twice_d);
    t[3] = fe_mul(a[2], b[2]);
    t[3] = fe_add(t[3], t[3]);
    t[4] = fe_sub(t[1], t[0]);
    t[5] = fe_sub(t[3], t[2]);
    t[6] = fe_add(t[3], t[2]);
    t[7] = fe_add(t[1], t[0]);
    a[0] = fe_mul(t[4], t[5]);
    a[1] = fe_mul(t[7], t[6]);
    a[2] = fe_mul(t[6], t[5]);
    a[3] = fe_mul(t[4], t[7]);
  }
  /** @brief p = number * q; q is lost. */
  void multiply(words number) noexcept {
    p_[0] = {};
    p_[1] = {1U};
    p_[2] = {1U};
    p_[3] = {};
    for (std::size_t i = 256; i-- != 0;) {
      const std::uint32_t bit = number[i / 32U] >> (i % 32U) & 1U;
      swap(bit);
      add(q_, p_, t_);
      same_ = p_;
      add(p_, same_, t_);
      swap(bit);
    }
  }
  void swap(std::uint32_t bit) noexcept {
    for (std::size_t i = 0; i < 4; ++i) {
      fe_swap(p_[i], q_[i], bit);
    }
  }
  /** @brief Writes p: y, and whether x is odd. */
  void pack(span<std::byte> out) noexcept {
    t_[0] = fe_invert(p_[2]);
    t_[1] = fe_mul(p_[0], t_[0]);
    t_[2] = fe_mul(p_[1], t_[0]);
    fe_reduce(t_[1]);
    fe_reduce(t_[2]);
    t_[2][7] |= (t_[1][0] & 1U) << 31U;
    words_to(out, t_[2]);
  }
  /** @brief q = -key; false if it is not a point. */
  [[nodiscard]] bool unpack_negative(span<const std::byte> key) noexcept {
    words_from(q_[1], key);
    const std::uint32_t odd = q_[1][7] >> 31U;
    q_[1][7] &= 0x7FFFFFFFU;
    t_[0] = q_[1];
    fe_reduce(t_[0]);
    if (!(t_[0] == q_[1])) {
      return false;
    }
    // x = sqrt(u / v) with u = y^2 - 1 and v = d y^2 + 1, which is u v^3 (u v^7)^((p - 5) / 8), or that times sqrt(-1)
    q_[2] = {1U};
    t_[0] = fe_mul(q_[1], q_[1]);
    t_[1] = fe_mul(t_[0], d);
    t_[0] = fe_sub(t_[0], q_[2]); // u
    t_[1] = fe_add(t_[1], q_[2]); // v
    t_[2] = fe_mul(t_[1], t_[1]);
    t_[2] = fe_mul(t_[2], t_[1]); // v^3
    t_[3] = fe_mul(t_[2], t_[2]);
    t_[3] = fe_mul(t_[3], t_[1]);
    t_[3] = fe_mul(t_[3], t_[0]); // u v^7
    q_[0] = fe_power_2523(t_[3]);
    q_[0] = fe_mul(q_[0], t_[2]);
    q_[0] = fe_mul(q_[0], t_[0]);
    if (!is_root()) {
      q_[0] = fe_mul(q_[0], root_of_minus_one);
      if (!is_root()) {
        return false;
      }
    }
    fe_reduce(q_[0]);
    if (q_[0] == fe25519{} && odd != 0) {
      return false; // minus zero
    }
    if ((q_[0][0] & 1U) == odd) {
      q_[0] = fe_sub(fe25519{}, q_[0]);
    }
    q_[3] = fe_mul(q_[0], q_[1]);
    return true;
  }
  /** @brief Whether x^2 v = u. */
  [[nodiscard]] bool is_root() noexcept {
    t_[4] = fe_mul(q_[0], q_[0]);
    t_[4] = fe_mul(t_[4], t_[1]);
    t_[4] = fe_sub(t_[4], t_[0]);
    fe_reduce(t_[4]);
    return t_[4] == fe25519{};
  }

  soft_sha512 sha_{};
  array<std::byte, 64> hash_{};
  words secret_{};
  words once_{};
  words challenge_{};
  words s_{};
  point p_{};
  point q_{};
  point kept_{};
  point same_{};
  work t_{};
};

} // namespace reloco::detail
