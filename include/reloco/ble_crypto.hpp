// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ble_crypto.hpp
 * @brief `ble::library_crypto`: what `ble_security.hpp` needs, by the crypto library that the program chose.
 *
 * @code
 * ble::host<1, 247, 3, 8, ble::security<ble::library_crypto>> host(mine, services);
 * @endcode
 *
 * The library is chosen as for `digest.hpp`. It must have AES-128 and P-256, which reloco has no code of its own for:
 * without one of the `RELOCO_CRYPTO_*` macros this does not compile, nor with those of Windows and Apple. For the
 * hardware of a chip write a class with the same members, whose `blocks` is as in `detail/crypto/block_engine.hpp`.
 */

#include "array.hpp"
#include "cmac.hpp"
#include "key_exchange.hpp"
#include "span.hpp"

#include <cstddef>

namespace reloco::ble {
namespace detail {

/** @brief See `library_crypto`. */
template <typename Blocks, reloco::detail::pk_kind Curve> struct crypto_of {
  using blocks = Blocks;
  using exchange = reloco::detail::ecdh<Curve>;
  static_assert(blocks::supported, "Bluetooth security needs a crypto library with AES: define one of the "
                                   "RELOCO_CRYPTO_* macros (see ble_crypto.hpp and digest.hpp)");

  /** @brief The public key for @p secret, of 32 bytes; false if it is no key. */
  [[nodiscard]] static bool public_key(span<const std::byte> secret, span<std::byte> x_and_y) noexcept {
    exchange me(secret);
    const auto key = me.public_key();
    if (key) {
      x_and_y.copy_from(key->as_span().subspan(1));
    }
    return key.has_value();
  }
  /** @brief What both sides get; false if @p theirs is not on the curve. */
  [[nodiscard]] static bool agree(span<const std::byte> secret, span<const std::byte> theirs,
                                  span<std::byte> shared) noexcept {
    exchange me(secret);
    typename exchange::public_key_type key{};
    key[0] = std::byte{4};
    key.as_span().subspan(1).copy_from(theirs);
    const auto x = me.agree(key);
    if (x) {
      shared.copy_from(x->expose().as_span());
    }
    return x.has_value();
  }
};

} // namespace detail

/** @brief AES and P-256 of the crypto library. A public key is x and y, with the highest byte of each first. */
using library_crypto = detail::crypto_of<reloco::detail::block_engine, reloco::detail::pk_kind::ecdsa_p256>;

} // namespace reloco::ble
