// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file floating.hpp
 * @brief Whether a type is a floating-point one that may be used: none is without `RELOCO_ENABLE_FLOAT`.
 */

#include <type_traits>

namespace reloco::detail {

#ifdef RELOCO_ENABLE_FLOAT
template <typename T> inline constexpr bool is_float_v = std::is_floating_point_v<T>;
#else
template <typename T> inline constexpr bool is_float_v = false;
#endif

} // namespace reloco::detail
