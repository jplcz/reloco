// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

enum class hash_kind : std::uint8_t { sha1, sha256 };

[[nodiscard]] constexpr std::size_t hash_size(hash_kind kind) noexcept { return kind == hash_kind::sha1 ? 20U : 32U; }

} // namespace reloco::detail
