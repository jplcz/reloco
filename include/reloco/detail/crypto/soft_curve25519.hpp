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
#include "soft_sha512.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::detail {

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
