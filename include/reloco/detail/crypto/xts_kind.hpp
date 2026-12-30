// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "../../array.hpp"

#include <cstddef>

namespace reloco::detail {

/** @brief The number of the sector, little-endian. */
using xts_tweak = array<std::byte, 16>;
inline constexpr std::size_t xts_max_size = std::size_t{1} << 24U; // IEEE 1619: 2^20 blocks

} // namespace reloco::detail
