// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file soft_ascon.hpp
 * @brief The Ascon permutation and the sponge that hashes with it (NIST SP 800-232), for `ascon.hpp`.
 *
 * The state is five words of 64 bits. A round adds a constant to one of them, puts each column of five bits through a
 * small box of AND, XOR and NOT, and mixes each word with itself turned by two distances. There are no tables and no
 * branches that depend on the data. Data goes into the first word or two (the rate); the others (the capacity) are
 * never seen from outside, which is what makes it a hash.
 *
 * @warning This code is NOT meant for security. Nobody reviewed it, and it is not hardened against side channels or
 * faults.
 */

#include "../../array.hpp"
#include "../../bit_ops.hpp"
#include "../../secure_wipe.hpp"
#include "../../span.hpp"
#include "../compat.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::detail {

/** @brief The state of Ascon. It stays where it is made, and is wiped in the end. */
class ascon_state {
public:
  ascon_state() noexcept = default;
  ascon_state(const ascon_state &) = delete;
  ascon_state &operator=(const ascon_state &) = delete;
  ~ascon_state() { secure_wipe(words_); }

  [[nodiscard]] std::uint64_t word(std::size_t i) const noexcept { return words_[i]; }
  void set(std::size_t i, std::uint64_t value) noexcept { words_[i] = value; }
  void add(std::size_t i, std::uint64_t value) noexcept { words_[i] ^= value; }
  /** @brief The byte at @p at, counted from the least of the first word. */
  [[nodiscard]] std::byte byte(std::size_t at) const noexcept {
    return static_cast<std::byte>(words_[at / 8U] >> (8U * (at % 8U)) & 0xFFU);
  }
  void add_byte(std::size_t at, std::byte value) noexcept {
    words_[at / 8U] ^= std::to_integer<std::uint64_t>(value) << (8U * (at % 8U));
  }
  void set_byte(std::size_t at, std::byte value) noexcept { add_byte(at, byte(at) ^ value); }

  /** @brief The last @p rounds of the twelve rounds. */
  RELOCO_NOINLINE void permute(unsigned rounds) noexcept {
    std::uint64_t a = words_[0];
    std::uint64_t b = words_[1];
    std::uint64_t c = words_[2];
    std::uint64_t d = words_[3];
    std::uint64_t e = words_[4];
    for (unsigned i = 12U - rounds; i < 12U; ++i) {
      c ^= 0xF0U - 0x0FU * i;
      // The box, for all 64 columns at once.
      a ^= e;
      e ^= d;
      c ^= b;
      const std::uint64_t ta = a ^ (~b & c);
      const std::uint64_t tb = b ^ (~c & d);
      const std::uint64_t tc = c ^ (~d & e);
      const std::uint64_t td = d ^ (~e & a);
      const std::uint64_t te = e ^ (~a & b);
      b = tb ^ ta;
      a = ta ^ te;
      d = td ^ tc;
      c = ~tc;
      e = te;
      a ^= rotate_right(a, 19) ^ rotate_right(a, 28);
      b ^= rotate_right(b, 61) ^ rotate_right(b, 39);
      c ^= rotate_right(c, 1) ^ rotate_right(c, 6);
      d ^= rotate_right(d, 10) ^ rotate_right(d, 17);
      e ^= rotate_right(e, 7) ^ rotate_right(e, 41);
    }
    words_ = {a, b, c, d, e};
  }

private:
  array<std::uint64_t, 5> words_{};
};

[[nodiscard]] constexpr std::uint64_t ascon_load(span<const std::byte> in, std::size_t at) noexcept {
  std::uint64_t v = 0;
  const span<const std::byte> eight = in.subspan(at, 8);
  for (std::size_t i = 0; i < 8; ++i) {
    v |= std::to_integer<std::uint64_t>(eight[i]) << (8U * i);
  }
  return v;
}

/** @brief Takes bytes in, then gives bytes out, eight at a time. */
class ascon_sponge {
public:
  static constexpr std::size_t rate = 8;
  explicit ascon_sponge(std::uint64_t start) noexcept {
    state_.set(0, start);
    state_.permute(12);
  }

  void absorb(span<const std::byte> data) noexcept {
    for (const std::byte b : data) {
      state_.add_byte(at_, b);
      ++at_;
      if (at_ == rate) {
        next();
      }
    }
  }
  /** @brief Ends what was taken in, so that no other data has the same state. */
  void pad() noexcept {
    state_.add_byte(at_, std::byte{1});
    next();
  }
  void squeeze(span<std::byte> out) noexcept {
    for (std::byte &b : out) {
      if (at_ == rate) {
        next();
      }
      b = state_.byte(at_);
      ++at_;
    }
  }

private:
  void next() noexcept {
    state_.permute(12);
    at_ = 0;
  }
  ascon_state state_;
  std::size_t at_{0};
};

} // namespace reloco::detail
