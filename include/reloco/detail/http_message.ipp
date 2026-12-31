// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file http_message.ipp
 * @brief Out-of-line bodies for `http_message.hpp`. Included from it inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace http {
namespace detail {

/** @brief A regular header, as HTTP/2 and HTTP/3 want it: a name in small letters, and nothing about the connection. */
[[nodiscard]] inline bool is_allowed(const header &h) noexcept {
  for (const char c : h.name) {
    if (c >= 'A' && c <= 'Z') {
      return false;
    }
  }
  return is_token(h.name) && all_of(h.value, is_text_char) && h.name != "connection" && h.name != "keep-alive" &&
         h.name != "proxy-connection" && h.name != "transfer-encoding" && h.name != "upgrade" &&
         (h.name != "te" || h.value == "trailers");
}
RELOCO_API bool all_allowed(span<const header> list) noexcept {
  for (const header &h : list) {
    if (!is_allowed(h)) {
      return false;
    }
  }
  return true;
}
RELOCO_API bool is_target(string_view text) noexcept { return !text.empty() && all_of(text, is_target_char); }

RELOCO_API bool read_pseudo(span<const header> list, bool response, pseudo_headers &e) noexcept {
  bool has_status = false;
  bool has_method = false;
  bool has_target = false;
  bool has_scheme = false;
  bool has_authority = false;
  const auto once = [](bool &had, string_view &to, string_view value) noexcept {
    const bool ok = !had && is_target(value);
    had = true;
    to = value;
    return ok;
  };
  for (const header &h : list) {
    bool ok = false;
    if (response) {
      ok = h.name == ":status" && !has_status && h.value.size() == 3;
      has_status = true;
      for (const char c : h.value) {
        ok = ok && is_digit(c);
        e.status = e.status * 10U + static_cast<unsigned>(c - '0');
      }
      ok = ok && e.status >= 100;
    } else if (h.name == ":method") {
      ok = once(has_method, e.method, h.value) && is_token(h.value);
    } else if (h.name == ":path") {
      ok = once(has_target, e.target, h.value);
    } else if (h.name == ":scheme") {
      ok = once(has_scheme, e.scheme, h.value);
    } else if (h.name == ":authority") {
      ok = once(has_authority, e.authority, h.value);
    }
    if (!ok) {
      return false;
    }
  }
  if (response) {
    return has_status;
  }
  if (has_method && e.method == "CONNECT") {
    return has_authority && !has_scheme && !has_target;
  }
  return has_method && has_scheme && has_target;
}

RELOCO_API optional<std::int64_t> read_length(header_list headers) noexcept {
  const auto text = headers.find("content-length");
  if (!text.has_value()) {
    return std::int64_t{-1};
  }
  if (headers.count("content-length") != 1 || text->empty() || text->size() > 18) {
    return nullopt;
  }
  std::int64_t v = 0;
  for (const char c : *text) {
    if (!is_digit(c)) {
      return nullopt;
    }
    v = v * 10 + (c - '0');
  }
  return v;
}

} // namespace detail
} // namespace http
