// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "../lifetime.hpp"
#include "../string_view.hpp"

namespace reloco {
namespace detail {
/** The text of an argument that may be a literal, a C string or anything that converts to a view. */
[[nodiscard]] constexpr string_view text_arg(string_view text RELOCO_LIFETIMEBOUND) noexcept { return text; }
[[nodiscard]] constexpr string_view text_arg(const char *text RELOCO_LIFETIMEBOUND) noexcept {
  RELOCO_UNSAFE("the caller passes a NUL-terminated string, which the view borrows") { return string_view(text); }
}
} // namespace detail
} // namespace reloco
