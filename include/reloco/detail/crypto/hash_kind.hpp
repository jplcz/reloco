// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

enum class hash_kind : std::uint8_t { sha1, sha256, sha384, sha512 };

[[nodiscard]] constexpr std::size_t hash_size(hash_kind kind) noexcept {
  return kind == hash_kind::sha1 ? 20U : kind == hash_kind::sha256 ? 32U : kind == hash_kind::sha384 ? 48U : 64U;
}
/** @brief What an engine calls it: one of the four. */
template <typename T>
[[nodiscard]] constexpr T hash_choice(hash_kind kind, T sha1, T sha256, T sha384, T sha512) noexcept {
  return kind == hash_kind::sha1     ? sha1
         : kind == hash_kind::sha256 ? sha256
         : kind == hash_kind::sha384 ? sha384
                                     : sha512;
}

} // namespace reloco::detail
