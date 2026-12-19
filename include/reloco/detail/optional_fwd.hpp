// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include <type_traits>

namespace reloco {

/**
 * `optional<T>` holds a `T` (`optional.hpp`), `optional<T &>` a reference (`optional_ref.hpp`). The primary template
 * is never defined and carries no lifetime attribute: clang's lifetime analysis gives every specialization the
 * primary's attribute too, so the owning form (`[[gsl::Owner]]`) and the reference form (`[[gsl::Pointer]]`) are
 * both partial specializations, told apart by the hidden second parameter. Always name it `optional<T>`.
 */
template <typename T, typename = void> class optional;

namespace detail {
template <typename T> using optional_owning_t = std::enable_if_t<!std::is_reference_v<T>>;
} // namespace detail

} // namespace reloco
