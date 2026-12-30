// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xts.hpp
 * @brief AES-XTS (IEEE 1619): encryption of the sectors of a disk, by the crypto library of your choice.
 *
 * @code
 * reloco::aes_256_xts disk(key);                   // 64 bytes: two independent keys; stays where it is made
 * auto ok = disk.encrypt(sector, number);          // in place; the number of the sector is part of it
 * ok = disk.decrypt(sector, number);
 * @endcode
 *
 * This is what dm-crypt calls `aes-xts-plain64`, with sectors of any size that has whole blocks of 16 bytes.
 *
 * - It takes no more room than the data, and so it **cannot notice changes**: who can write to the disk can bring back
 *   what a sector had before, or turn a block into garbage. For messages use `aead.hpp`; against changes of a disk that
 *   is only read, `merkle_tree.hpp`.
 * - The same data in the same sector always looks the same.
 * - Both halves of the key are random or derived (`hkdf.hpp`), and not the same: that is refused.
 *
 * The library is chosen as for `digest.hpp`, whose table has the macros. reloco has no AES of its own: without one of
 * them this does not compile when it is used.
 */

#include "constant_time.hpp"
#include "detail/assert.hpp"
#include "detail/crypto/xts_engine.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

namespace detail {

/** @brief AES-XTS with one key; see `xts.hpp`. It stays where it is made. */
template <std::size_t KeySize> class aes_xts {
  static_assert(KeySize != 0 && xts_engine::supported,
                "AES-XTS needs a crypto library: define one of the RELOCO_CRYPTO_* macros (see digest.hpp)");

public:
  static constexpr std::size_t key_size = KeySize;

  /** @brief With @p key, of `key_size` bytes, which the library copies, and wipes at the end. If its halves are the
   * same, or the library refuses it, nothing is ever encrypted: `unsupported_operation`. */
  explicit aes_xts(span<const std::byte> key) noexcept {
    RELOCO_ASSERT(key.size() == key_size, "aes_xts: wrong size of key");
    ok_ = !ct_eq(key.first(key_size / 2), key.subspan(key_size / 2)).declassify() && engine_.begin(key);
  }
  aes_xts(const aes_xts &) = delete;
  aes_xts &operator=(const aes_xts &) = delete;
  ~aes_xts() = default;

  /** @brief Encrypts sector @p number in place. `invalid_argument` if it has no whole blocks of 16 bytes, none, or more
   * than 16 MiB. */
  [[nodiscard]] result<void> encrypt(span<std::byte> sector, std::uint64_t number) noexcept {
    return crypt(true, sector, number);
  }
  /** @brief Decrypts sector @p number in place. Whatever is there becomes something: see the file comment. */
  [[nodiscard]] result<void> decrypt(span<std::byte> sector, std::uint64_t number) noexcept {
    return crypt(false, sector, number);
  }

private:
  [[nodiscard]] result<void> crypt(bool encrypting, span<std::byte> sector, std::uint64_t number) noexcept {
    if (sector.empty() || sector.size() % 16 != 0 || sector.size() > xts_max_size) {
      return reloco::unexpected(error::invalid_argument);
    }
    xts_tweak tweak{};
    for (std::size_t i = 0; i < 8; ++i) {
      tweak[i] = static_cast<std::byte>(number >> (8U * i) & 0xFFU);
    }
    if (!ok_ || !engine_.crypt(encrypting, tweak, sector)) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return {};
  }

  xts_engine engine_{};
  bool ok_{false};
};

} // namespace detail

/** @brief With AES-128, and a key of 32 bytes. */
using aes_128_xts = detail::aes_xts<32>;
/** @brief With AES-256, and a key of 64 bytes. */
using aes_256_xts = detail::aes_xts<64>;

} // namespace reloco
