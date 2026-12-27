// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

enum class aead_kind : std::uint8_t { aes_128_gcm, aes_256_gcm, chacha20_poly1305 };

[[nodiscard]] constexpr std::size_t aead_key_size(aead_kind kind) noexcept {
  return kind == aead_kind::aes_128_gcm ? 16U : 32U;
}
inline constexpr std::size_t aead_nonce_size = 12;
inline constexpr std::size_t aead_tag_size = 16;
/** @brief Of the data, and of what is authenticated with it: some libraries count in 31 bits. */
inline constexpr std::size_t aead_max_size = std::size_t{1} << 30U;

} // namespace reloco::detail
