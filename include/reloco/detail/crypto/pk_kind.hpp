// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

/** @brief What `signature.hpp` and `key_exchange.hpp` do with a pair of keys. */
enum class pk_kind : std::uint8_t { ed25519, ecdsa_p256, x25519, ecdsa_p384 };

[[nodiscard]] constexpr bool is_ecdsa(pk_kind kind) noexcept {
  return kind == pk_kind::ecdsa_p256 || kind == pk_kind::ecdsa_p384;
}
/** @brief Of a secret key, and of each number in a point or a signature. */
[[nodiscard]] constexpr std::size_t pk_secret_size(pk_kind kind) noexcept {
  return kind == pk_kind::ecdsa_p384 ? 48U : 32U;
}
[[nodiscard]] constexpr std::size_t pk_signature_size(pk_kind kind) noexcept { return 2U * pk_secret_size(kind); }
/** @brief A point of ECDSA is 4, x and y, the numbers with their highest byte first. */
[[nodiscard]] constexpr std::size_t pk_public_size(pk_kind kind) noexcept {
  return is_ecdsa(kind) ? 1U + 2U * pk_secret_size(kind) : 32U;
}

} // namespace reloco::detail
