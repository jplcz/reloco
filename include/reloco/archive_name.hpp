// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file archive_name.hpp
 * @brief Whether a name out of an archive may be used as the name of a file. For `tar.hpp`, `cpio.hpp` and `zip.hpp`.
 */

#include "path.hpp"
#include "string_view.hpp"

namespace reloco {

/**
 * @brief Whether @p name stays in the directory that an archive is unpacked into, on any system: it is not empty or
 * absolute, has no `..`, no backslash, no colon and no control characters. Links in the archive can still lead out of
 * it: check where they point as well, or do not make them.
 */
[[nodiscard]] constexpr bool is_safe_archive_name(string_view name) noexcept {
  if (name.empty() || name[0] == '/') {
    return false;
  }
  for (const char c : name) {
    if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F || c == '\\' || c == ':') {
      return false;
    }
  }
  for (const path_component c : path_view(name).components()) {
    if (c.kind == path_component_kind::parent) {
      return false;
    }
  }
  return true;
}

} // namespace reloco
