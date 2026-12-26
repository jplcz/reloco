// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http_router.hpp
 * @brief Finds what a request is for: method and path against a table of routes. It allocates nothing.
 *
 * @code
 * http::path_params params;
 * if (http::match_path("/users/:id", "/users/42", params)) {
 *   params.find("id");                                   // optional<string_view>: "42"
 * }
 * @endcode
 *
 * In a pattern, `:name` stands for one segment, which is not empty, and `*name` at the end for all that is left. The
 * values are as they are in the path: still percent-encoded (`url.hpp` has `percent_decode`), so an encoded `/` does
 * not end a segment.
 */

#include "array.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>

namespace reloco::http {

struct RELOCO_POINTER path_param {
  string_view name;
  string_view value;
};

/** @brief What the names in a pattern stood for: views into the pattern and the path. */
class RELOCO_POINTER path_params {
public:
  static constexpr std::size_t max_size = 8; ///< A pattern with more names never matches.

  [[nodiscard]] constexpr span<const path_param> all() const noexcept RELOCO_LIFETIMEBOUND {
    return all_.as_span().first(size_);
  }
  [[nodiscard]] constexpr optional<string_view> find(string_view name) const noexcept {
    for (const path_param &p : all()) {
      if (p.name == name) {
        return p.value;
      }
    }
    return nullopt;
  }

  constexpr void clear() noexcept { size_ = 0; }
  [[nodiscard]] constexpr bool add(string_view name RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                   string_view value RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (size_ == max_size) {
      return false;
    }
    all_[size_] = path_param{name, value};
    ++size_;
    return true;
  }

private:
  array<path_param, max_size> all_{};
  std::size_t size_{0};
};

namespace detail {
/** @brief Cuts the first segment off @p rest, and the `/` after it. */
[[nodiscard]] constexpr string_view take_segment(string_view &rest) noexcept {
  std::size_t end = 0;
  while (end < rest.size() && rest[end] != '/') {
    ++end;
  }
  const string_view segment = rest.substr(0, end);
  rest = rest.substr(end);
  return segment;
}
} // namespace detail

/** @brief Whether @p path, without its query, is one that @p pattern describes; then @p params has the values. */
[[nodiscard]] constexpr bool match_path(string_view pattern RELOCO_LIFETIME_CAPTURE_BY(params),
                                        string_view path RELOCO_LIFETIME_CAPTURE_BY(params),
                                        path_params &params) noexcept {
  params.clear();
  for (;;) {
    if (pattern.empty() || path.empty()) {
      return pattern.empty() && path.empty();
    }
    if (pattern[0] != '/' || path[0] != '/') {
      return false;
    }
    pattern = pattern.substr(1);
    path = path.substr(1);
    if (!pattern.empty() && pattern[0] == '*') {
      return params.add(pattern.substr(1), path);
    }
    const string_view wanted = detail::take_segment(pattern);
    const string_view given = detail::take_segment(path);
    if (!wanted.empty() && wanted[0] == ':') {
      if (given.empty() || !params.add(wanted.substr(1), given)) {
        return false;
      }
    } else if (wanted != given) {
      return false;
    }
  }
}

/** @brief The path of a request's target: without the query, and without the scheme and host that a proxy is given. */
[[nodiscard]] constexpr string_view path_of(string_view target RELOCO_LIFETIMEBOUND) noexcept {
  if (!target.empty() && target[0] != '/') {
    for (std::size_t i = 0; i + 2 < target.size(); ++i) {
      if (target[i] == ':' && target[i + 1] == '/' && target[i + 2] == '/') {
        string_view rest = target.substr(i + 3);
        std::size_t end = 0;
        while (end < rest.size() && rest[end] != '/' && rest[end] != '?') {
          ++end;
        }
        rest = rest.substr(end);
        target = rest.empty() || rest[0] == '?' ? string_view("/") : rest;
        break;
      }
    }
  }
  std::size_t end = 0;
  while (end < target.size() && target[end] != '?') {
    ++end;
  }
  return target.substr(0, end);
}
/** @brief The query of a request's target, for `query_range` of `url.hpp`; empty if it has none. */
[[nodiscard]] constexpr string_view query_of(string_view target RELOCO_LIFETIMEBOUND) noexcept {
  std::size_t at = 0;
  while (at < target.size() && target[at] != '?') {
    ++at;
  }
  return at == target.size() ? string_view() : target.substr(at + 1);
}

} // namespace reloco::http
