// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file nullopt.hpp @brief `nullopt`, the empty value shared by `optional` and `optional_ref`. */

#include "compat.hpp"

namespace reloco {

struct RELOCO_EXPORT nullopt_t {
  struct init {};
  constexpr explicit nullopt_t(init) noexcept {}
};

inline constexpr nullopt_t nullopt{nullopt_t::init{}};

} // namespace reloco
