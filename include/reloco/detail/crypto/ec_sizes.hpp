// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ec_sizes.hpp
 * @brief The sizes of what an engine of `ec_engine.hpp` takes. */

#include <cstddef>

namespace reloco::detail {
inline constexpr std::size_t ec_coordinate_size = 32;
inline constexpr std::size_t ec_scalar_size = 32;
inline constexpr std::size_t ec_point_size = 65; // 4, x and y
} // namespace reloco::detail
