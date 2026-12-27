// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

/** @brief What `signature.hpp` and `key_exchange.hpp` do with a pair of keys. */
enum class pk_kind : std::uint8_t { ed25519, ecdsa_p256, x25519 };

inline constexpr std::size_t pk_secret_size = 32;
inline constexpr std::size_t pk_signature_size = 64;
/** @brief A point of P-256 is 4, x and y, the numbers with their highest byte first. */
[[nodiscard]] constexpr std::size_t pk_public_size(pk_kind kind) noexcept {
  return kind == pk_kind::ecdsa_p256 ? 65U : 32U;
}

} // namespace reloco::detail
