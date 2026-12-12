// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cache_line.hpp
 * @brief `cache_line_size`: the alignment that keeps independently written atomics on separate cache lines
 * (no false sharing). 64 by default; define `RELOCO_CACHE_LINE_SIZE` to override (e.g. 128 for Apple M-series
 * and some POWER cores).
 */

#include <cstddef>

namespace reloco {

#if defined(RELOCO_CACHE_LINE_SIZE)
inline constexpr std::size_t cache_line_size = RELOCO_CACHE_LINE_SIZE;
#else
inline constexpr std::size_t cache_line_size = 64;
#endif

} // namespace reloco
