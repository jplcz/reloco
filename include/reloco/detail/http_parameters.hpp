// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http_parameters.hpp
 * @brief What stands behind the semicolons and commas of an HTTP header: `text/html; charset="utf-8"`.
 */

#include "../optional.hpp"
#include "../string_view.hpp"

#include <cstddef>

namespace reloco::http::detail {

/** @brief RFC 9110 `tchar`: what methods and the names of headers are made of. */
[[nodiscard]] constexpr bool is_token_char(char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
         string_view("!#$%&'*+-.^_`|~").find(c) != string_view::npos;
}
[[nodiscard]] constexpr bool is_token(string_view s) noexcept {
  for (const char c : s) {
    if (!is_token_char(c)) {
      return false;
    }
  }
  return !s.empty();
}

/** @brief Something like `name=value` or `name="value"`; without a value if there is no `=`. */
struct RELOCO_POINTER parameter {
  string_view name;
  string_view value;
  bool has_value{false};
};

/** @brief Takes the text up to @p separator, or to the end, from the front of @p rest; one in quotes does not count. */
[[nodiscard]] RELOCO_LT_RETURN(header) constexpr string_view
    take_element(string_view &rest RELOCO_LT_INNER(header), char separator) noexcept {
  bool quoted = false;
  std::size_t i = 0;
  for (; i < rest.size() && (quoted || rest[i] != separator); ++i) {
    if (rest[i] == '"') {
      quoted = !quoted;
    } else if (quoted && rest[i] == '\\') {
      ++i;
    }
  }
  i = i > rest.size() ? rest.size() : i;
  const string_view out = rest.substr(0, i).trim_ascii();
  rest = rest.substr(i == rest.size() ? i : i + 1);
  return out;
}
/** @brief Splits an element. The value is without its quotes; escapes in it stay as they are. */
[[nodiscard]] constexpr parameter split_parameter(string_view element RELOCO_LIFETIMEBOUND) noexcept {
  const std::size_t equals = element.find('=');
  parameter out{element.substr(0, equals).trim_ascii(), {}, equals != string_view::npos};
  if (out.has_value) {
    out.value = element.substr(equals).substr(1).trim_ascii();
    if (out.value.size() >= 2 && out.value[0] == '"' && out.value[out.value.size() - 1] == '"') {
      out.value = out.value.substr(1, out.value.size() - 2);
    }
  }
  return out;
}
/** @brief The value of @p name, in any case, behind the first semicolon of @p header. */
[[nodiscard]] RELOCO_NOINLINE constexpr optional<string_view> find_parameter(string_view header RELOCO_LIFETIMEBOUND,
                                                                             string_view name) noexcept {
  (void)take_element(header, ';');
  while (!header.empty()) {
    const parameter p = split_parameter(take_element(header, ';'));
    if (p.has_value && p.name.eq_ignore_ascii_case(name)) {
      return p.value;
    }
  }
  return nullopt;
}

} // namespace reloco::http::detail
