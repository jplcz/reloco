// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file text_out.hpp
 * @brief Puts a text together in the caller's memory.
 */

#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../span.hpp"
#include "../string_view.hpp"

#include <cstddef>

namespace reloco::detail {

/** @brief Counts all that is put, also what has no room. */
struct RELOCO_POINTER text_out {
  explicit text_out(span<char> to RELOCO_LIFETIMEBOUND) noexcept : out(to) {}
  void put(string_view s) noexcept {
    for (const char c : s) {
      if (size < out.size()) {
        out[size] = c;
      }
      ++size;
    }
  }
  /** @brief A value in quotes, as it is: there must be none in it. */
  void quoted(string_view name, string_view value) noexcept {
    put(name);
    put("=\"");
    put(value);
    put("\"");
  }
  [[nodiscard]] result<string_view> finish() const noexcept {
    if (size > out.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return string_view(span<const char>(out.first(size)));
  }
  span<char> out;
  std::size_t size{0};
};

} // namespace reloco::detail
