// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ini.hpp
 * @brief Reads settings of the form `key = value` in `[sections]` (INI files), without allocating.
 *
 * @code
 * auto speed = reloco::ini_find(text, "uart0", "speed");      // result<string_view>: not_found
 *
 * reloco::ini_reader settings(text);                          // or all of them
 * for (;;) {
 *   auto e = settings.next();                                 // result<optional<ini_entry>>
 *   if (!e) return complain(settings.line(), e.error());      // bad_message: neither a key, a section nor a comment
 *   if (!e->has_value()) break;
 *   use((*e)->section, (*e)->key, (*e)->value);
 * }
 * @endcode
 *
 * There is no standard for these files. This is what most of them have in common:
 *
 * - Lines that begin with `;` or `#` are comments; behind a value there are none, as it may have such a character.
 * - Spaces around sections, keys and values do not count. One pair of quotes around a value is removed, to keep spaces.
 *   Nothing else is special in it.
 * - A key may come more than once, and a section too, which then goes on. `ini_find` takes the last one.
 * - Names are compared as they are, also in upper and lower case.
 *
 * For anything with structure there are `toml.hpp` and `json.hpp`.
 */

#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "string_view.hpp"

#include <cstddef>

namespace reloco {

struct RELOCO_POINTER ini_entry {
  string_view section{}; ///< Empty before the first one.
  string_view key{};
  string_view value{}; ///< Empty for a line with a key alone, if these are allowed.
  bool has_value{true};
};

struct ini_options {
  bool keys_alone{false}; ///< A line without `=` is a key without a value, not an error.
};

/** @brief The entries of a file one after the other. */
class RELOCO_POINTER ini_reader {
public:
  constexpr explicit ini_reader(string_view text RELOCO_LIFETIMEBOUND, ini_options options = {}) noexcept
      : rest_(text), options_(options) {
    if (rest_.starts_with("\xEF\xBB\xBF")) {
      rest_ = rest_.substr(3);
    }
  }

  /** @brief The next key and its value; nothing at the end. After `bad_message` it goes on with the next line. */
  [[nodiscard]] result<optional<ini_entry>> next() noexcept {
    while (!rest_.empty()) {
      const std::size_t end = rest_.find('\n');
      const string_view line = rest_.substr(0, end).trim_ascii();
      rest_ = end == string_view::npos ? string_view() : rest_.substr(end + 1);
      ++line_;
      if (line.empty() || line[0] == ';' || line[0] == '#') {
        continue;
      }
      if (line[0] == '[') {
        if (!line.ends_with(']')) {
          return reloco::unexpected(error::bad_message);
        }
        section_ = line.substr(1, line.size() - 2).trim_ascii();
        continue;
      }
      const std::size_t equals = line.find('=');
      const string_view key = line.substr(0, equals).trim_ascii_end();
      if (key.empty() || (equals == string_view::npos && !options_.keys_alone)) {
        return reloco::unexpected(error::bad_message);
      }
      if (equals == string_view::npos) {
        return optional<ini_entry>(ini_entry{section_, key, string_view(), false});
      }
      string_view value = line.substr(equals + 1).trim_ascii_start();
      if (value.size() > 1 && value[0] == '"' && value.ends_with('"')) {
        value = value.substr(1, value.size() - 2);
      }
      return optional<ini_entry>(ini_entry{section_, key, value, true});
    }
    return optional<ini_entry>();
  }
  /** @brief The line, from 1, of what `next` gave or refused. */
  [[nodiscard]] constexpr std::size_t line() const noexcept { return line_; }

private:
  string_view rest_;
  string_view section_{};
  std::size_t line_{0};
  ini_options options_;
};

/** @brief The last value of @p key in @p section, or before the first section if that is empty. `not_found`, or
 * `bad_message` if any line of @p text is wrong. */
[[nodiscard]] inline result<string_view> ini_find(string_view text RELOCO_LIFETIMEBOUND, string_view section,
                                                  string_view key, ini_options options = {}) noexcept {
  ini_reader all(text, options);
  optional<string_view> found;
  for (;;) {
    const auto e = all.next();
    if (!e) {
      return reloco::unexpected(e.error());
    }
    if (!e->has_value()) {
      break;
    }
    const ini_entry &entry = **e;
    if (entry.section == section && entry.key == key) {
      found = entry.value;
    }
  }
  if (!found.has_value()) {
    return reloco::unexpected(error::not_found);
  }
  return *found;
}

} // namespace reloco
