// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cmac_of.hpp
 * @brief CMAC of any cipher with blocks of 16 bytes, for `cmac.hpp` and for protocols that bring their own AES. */

#include "../../array.hpp"
#include "../../error.hpp"
#include "../../expected.hpp"
#include "../../secure_wipe.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"

#include <algorithm>
#include <cstddef>

namespace reloco {

/** @brief What a CMAC is. */
using cmac_tag = array<std::byte, 16>;

namespace detail {

/** @brief CMAC with blocks of 16 bytes that @p Blocks encrypts; see `block_engine.hpp` for what it has to have.
 *
 * Each block is added to what came out of the one before, and encrypted. The last one is different, so that nobody can
 * go on with the message: a number that only the key gives is added to it, L times 2, or L times 4 if it had to be
 * filled up, where L is a block of zeros, encrypted. */
template <typename Blocks> class cmac {
public:
  /** @brief With @p key, for one message. */
  explicit cmac(span<const std::byte> key) noexcept { good_ = blocks_.begin(key); }
  cmac(const cmac &) = delete;
  cmac &operator=(const cmac &) = delete;
  ~cmac() { secure_wipe(state_); }

  cmac &update(span<const std::byte> data) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!finished_, "cmac: update after finish");
    while (!data.empty()) {
      if (at_ == state_.size()) { // only when more follows: the last block is different
        encrypt();
        at_ = 0;
      }
      const std::size_t n = std::min(state_.size() - at_, data.size());
      const auto to = state_.as_span().subspan(at_, n);
      for (std::size_t i = 0; i < n; ++i) {
        to[i] ^= data[i];
      }
      at_ += n;
      data = data.subspan(n);
    }
    return *this;
  }
  /** @brief The proof, once. `unsupported_operation` if the library refused anything. */
  [[nodiscard]] result<cmac_tag> finish() & noexcept {
    RELOCO_ASSERT(!finished_, "cmac: finished twice");
    finished_ = true;
    cmac_tag last{};
    good_ = good_ && blocks_.encrypt(last.as_span());
    twice(last);
    if (at_ < state_.size()) {
      twice(last);
      state_[at_] ^= std::byte{0x80};
    }
    for (std::size_t i = 0; i < last.size(); ++i) {
      state_[i] ^= last[i];
    }
    secure_wipe(last);
    encrypt();
    if (!good_) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return state_;
  }

private:
  void encrypt() noexcept { good_ = good_ && blocks_.encrypt(state_.as_span()); }
  /** @brief Times 2 in the field of 2^128 elements: no branch, as the number is a secret. */
  static void twice(cmac_tag &v) noexcept {
    const auto top = std::to_integer<unsigned>(v[0]) >> 7U;
    unsigned carry = 0;
    for (std::size_t i = v.size(); i-- != 0;) {
      const auto b = std::to_integer<unsigned>(v[i]);
      v[i] = static_cast<std::byte>((b << 1U | carry) & 0xFFU);
      carry = b >> 7U;
    }
    v[15] ^= static_cast<std::byte>(top * 0x87U);
  }

  Blocks blocks_{};
  cmac_tag state_{};
  std::size_t at_{0}; // so much of the block is there
  bool good_{false};
  bool finished_{false};
};

} // namespace detail
} // namespace reloco
