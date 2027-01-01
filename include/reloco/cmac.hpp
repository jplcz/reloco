// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cmac.hpp
 * @brief AES-CMAC (RFC 4493, SP 800-38B): a short proof that a message comes from somebody who has the key, for the
 * protocols that are made of AES alone, such as those of Bluetooth, LoRaWAN and EMV.
 *
 * @code
 * reloco::aes_128_cmac_hasher h(key);                     // 16 bytes
 * auto mac = h.update(header).update(message).finish();   // result<array<std::byte, 16>>
 * if (!mac || !reloco::ct_eq(mac->as_span(), theirs).declassify()) return refuse();
 *
 * auto same = reloco::aes_128_cmac(key, message);         // in one call
 * @endcode
 *
 * For protocols of your own, `hmac_sha256` (`digest.hpp`) is the better choice. The same key must not be used for
 * anything else, such as encryption.
 *
 * The blocks come from the crypto library, which is chosen as for `digest.hpp`. reloco has no AES of its own: without
 * a `RELOCO_CRYPTO_*` macro this does not compile.
 */

#include "detail/assert.hpp"
#include "detail/crypto/block_engine.hpp"
#include "detail/crypto/cmac_of.hpp"
#include "expected.hpp"
#include "span.hpp"

#include <cstddef>

namespace reloco {

namespace detail {

/** @brief See `aes_128_cmac_hasher`. */
template <typename Blocks> class checked_cmac : public cmac<Blocks> {
  static_assert(Blocks::supported, "AES-CMAC needs a crypto library: define one of the RELOCO_CRYPTO_* macros (see "
                                   "cmac.hpp and digest.hpp)");

public:
  static constexpr std::size_t key_size = 16;
  /** @brief With @p key, of 16 bytes, for one message. */
  explicit checked_cmac(span<const std::byte> key) noexcept : cmac<Blocks>(key) {
    RELOCO_ASSERT(key.size() == key_size, "aes_128_cmac: wrong size of key");
  }
};

} // namespace detail

/** @brief AES-128-CMAC of one message, piece by piece. It stays where it is made. */
using aes_128_cmac_hasher = detail::checked_cmac<detail::block_engine>;

/** @brief AES-128-CMAC of @p data with @p key, of 16 bytes. */
template <typename Blocks = detail::block_engine>
[[nodiscard]] result<cmac_tag> aes_128_cmac(span<const std::byte> key, span<const std::byte> data) noexcept {
  detail::checked_cmac<Blocks> h(key);
  return h.update(data).finish();
}

} // namespace reloco
