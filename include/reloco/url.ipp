// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file url.ipp
 * @brief Out-of-line bodies for `url.hpp`. Included from `url.hpp` inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail::url {

[[nodiscard]] constexpr bool is_alpha(char c) noexcept { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
[[nodiscard]] constexpr bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }
[[nodiscard]] constexpr int hex_value(char c) noexcept {
  return is_digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}
[[nodiscard]] constexpr char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
[[nodiscard]] constexpr bool is_unreserved(char c) noexcept {
  return is_alpha(c) || is_digit(c) || c == '-' || c == '.' || c == '_' || c == '~';
}
[[nodiscard]] inline bool contains(string_view set, char c) noexcept { return set.find(c) != string_view::npos; }

/** @brief Whether @p text has only unreserved characters, whole escapes, sub-delims and those of @p more. */
[[nodiscard]] inline bool is_made_of(string_view text, string_view more) noexcept {
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '%') {
      if (text.size() - i < 3 || hex_value(text[i + 1]) < 0 || hex_value(text[i + 2]) < 0) {
        return false;
      }
      i += 2;
    } else if (!is_unreserved(c) && !contains(string_view("!$&'()*+,;="), c) && !contains(more, c)) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] inline bool same_text(string_view a, string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (lower(a[i]) != lower(b[i])) {
      return false;
    }
  }
  return true;
}

/** @brief The scheme that begins @p text, or nothing. */
[[nodiscard]] inline optional<string_view> scheme_of(string_view text RELOCO_LIFETIMEBOUND) noexcept {
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == ':') {
      return i == 0 ? optional<string_view>() : optional<string_view>(text.substr(0, i));
    }
    if (!is_alpha(c) && (i == 0 || (!is_digit(c) && c != '+' && c != '-' && c != '.'))) {
      return nullopt;
    }
  }
  return nullopt;
}

[[nodiscard]] inline result<string> decode(string_view text, bool plus,
                                           allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  string out(alloc);
  RELOCO_RETURN_IF_ERROR(out.try_reserve(text.size()));
  for (std::size_t i = 0; i < text.size(); ++i) {
    char c = text[i];
    if (c == '%') {
      const int high = i + 2 < text.size() ? hex_value(text[i + 1]) : -1;
      const int low = i + 2 < text.size() ? hex_value(text[i + 2]) : -1;
      if (high < 0 || low < 0) {
        return reloco::unexpected(error::invalid_argument);
      }
      c = static_cast<char>(static_cast<unsigned char>(high * 16 + low));
      i += 2;
    } else if (plus && c == '+') {
      c = ' ';
    }
    RELOCO_RETURN_IF_ERROR(out.try_push_back(c));
  }
  return out;
}

/** @brief Appends @p path without its `.` and `..` segments. */
[[nodiscard]] inline result<void> append_plain_path(string &out, string_view path) noexcept {
  const std::size_t root = out.size();
  while (!path.empty()) { // path starts with '/'
    const std::size_t end = path.find('/', 1);
    const string_view segment = path.substr(0, end);
    path = end == string_view::npos ? string_view() : path.substr(end);
    if (segment == string_view("/.") || segment == string_view("/..")) {
      if (segment.size() == 3) {
        while (out.size() > root) {
          const char last = out.view().back();
          (void)out.try_pop_back();
          if (last == '/') {
            break;
          }
        }
      }
      if (path.empty()) {
        RELOCO_RETURN_IF_ERROR(out.try_push_back('/'));
      }
      continue;
    }
    RELOCO_RETURN_IF_ERROR(out.try_append(segment));
  }
  return {};
}

} // namespace detail::url

RELOCO_API result<url_view> url_view::parse(string_view text) noexcept {
  const auto bad = [] { return reloco::unexpected(error::invalid_argument); };
  url_view u;
  u.text_ = text;
  const optional<string_view> scheme = detail::url::scheme_of(text);
  if (!scheme.has_value()) {
    return bad();
  }
  u.scheme_ = *scheme;
  string_view rest = text.substr(scheme->size() + 1);
  if (!rest.starts_with(string_view("//"))) {
    return bad();
  }
  rest = rest.substr(2);
  const std::size_t authority_end = rest.find_first_of(string_view("/?#"));
  string_view authority = rest.substr(0, authority_end);
  rest = authority_end == string_view::npos ? string_view() : rest.substr(authority_end);

  if (const std::size_t at = authority.find('@'); at != string_view::npos) {
    u.user_ = authority.substr(0, at);
    authority = authority.substr(at + 1);
    if (!detail::url::is_made_of(*u.user_, string_view(":"))) {
      return bad();
    }
  }
  u.host_port_ = authority;
  string_view port;
  bool has_port = false;
  if (authority.starts_with('[')) {
    const std::size_t close = authority.find(']');
    if (close == string_view::npos) {
      return bad();
    }
    u.host_ = authority.substr(1, close - 1);
    u.ipv6_ = true;
    for (std::size_t i = 0; i < u.host_.size(); ++i) {
      if (detail::url::hex_value(u.host_[i]) < 0 && u.host_[i] != ':' && u.host_[i] != '.') {
        return bad();
      }
    }
    if (u.host_.find(':') == string_view::npos) {
      return bad();
    }
    const string_view after = authority.substr(close + 1);
    has_port = after.starts_with(':');
    if (!after.empty() && !has_port) {
      return bad();
    }
    port = has_port ? after.substr(1) : string_view();
  } else {
    const std::size_t colon = authority.find(':');
    has_port = colon != string_view::npos;
    u.host_ = authority.substr(0, colon);
    port = has_port ? authority.substr(colon).substr(1) : string_view();
    if (!detail::url::is_made_of(u.host_, string_view())) {
      return bad();
    }
  }
  if (!port.empty()) {
    std::uint32_t number = 0;
    for (std::size_t i = 0; i < port.size(); ++i) {
      if (!detail::url::is_digit(port[i])) {
        return bad();
      }
      number = number * 10U + static_cast<std::uint32_t>(port[i] - '0');
      if (number > 65535U) {
        return bad();
      }
    }
    u.port_ = static_cast<std::uint16_t>(number);
  }

  if (const std::size_t hash = rest.find('#'); hash != string_view::npos) {
    u.fragment_ = rest.substr(hash + 1);
    rest = rest.substr(0, hash);
  }
  u.path_query_ = rest;
  const std::size_t question = rest.find('?');
  u.path_ = rest.substr(0, question);
  if (question != string_view::npos) {
    u.query_ = rest.substr(question + 1);
  }
  if (!detail::url::is_made_of(u.path_, string_view(":@/")) ||
      !detail::url::is_made_of(u.query_.value_or(string_view()), string_view(":@/?")) ||
      !detail::url::is_made_of(u.fragment_.value_or(string_view()), string_view(":@/?"))) {
    return bad();
  }
  const bool known = u.is_scheme(string_view("http")) || u.is_scheme(string_view("https")) ||
                     u.is_scheme(string_view("ws")) || u.is_scheme(string_view("wss"));
  if (known && u.host_.empty()) {
    return bad();
  }
  return u;
}

RELOCO_API bool url_view::is_scheme(string_view name) const noexcept { return detail::url::same_text(scheme_, name); }

RELOCO_API optional<std::uint16_t> url_view::port_or_default() const noexcept {
  if (port_.has_value()) {
    return port_;
  }
  if (is_scheme(string_view("http")) || is_scheme(string_view("ws"))) {
    return std::uint16_t{80};
  }
  if (is_scheme(string_view("https")) || is_scheme(string_view("wss"))) {
    return std::uint16_t{443};
  }
  return nullopt;
}

RELOCO_API result<string> percent_decode(string_view text, allocator_ref alloc) noexcept {
  return detail::url::decode(text, false, alloc);
}
RELOCO_API result<string> form_decode(string_view text, allocator_ref alloc) noexcept {
  return detail::url::decode(text, true, alloc);
}

RELOCO_API result<string> percent_encode(string_view text, url_part part, allocator_ref alloc) noexcept {
  constexpr string_view digits("0123456789ABCDEF");
  string out(alloc);
  RELOCO_RETURN_IF_ERROR(out.try_reserve(text.size()));
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (detail::url::is_unreserved(c) || (part == url_part::path && c == '/')) {
      RELOCO_RETURN_IF_ERROR(out.try_push_back(c));
      continue;
    }
    const auto v = static_cast<unsigned char>(c);
    RELOCO_RETURN_IF_ERROR(out.try_push_back('%'));
    RELOCO_RETURN_IF_ERROR(out.try_push_back(digits[v >> 4U]));
    RELOCO_RETURN_IF_ERROR(out.try_push_back(digits[v & 15U]));
  }
  return out;
}

RELOCO_API result<string> resolve_url(const url_view &base, string_view reference, allocator_ref alloc) noexcept {
  string out(alloc);
  const std::size_t hash = reference.find('#');
  const string_view fragment = hash == string_view::npos ? string_view() : reference.substr(hash);
  string_view rest = reference.substr(0, hash);

  const bool absolute = detail::url::scheme_of(rest).has_value();
  string_view head; // up to where the path begins
  if (absolute || rest.starts_with(string_view("//"))) {
    const std::size_t scheme_end = absolute ? rest.find(':') + 1 : 0;
    if (!rest.substr(scheme_end).starts_with(string_view("//"))) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (!absolute) {
      RELOCO_RETURN_IF_ERROR(out.try_append(base.scheme()));
      RELOCO_RETURN_IF_ERROR(out.try_push_back(':'));
    }
    const std::size_t end = rest.find_first_of(string_view("/?"), scheme_end + 2);
    head = rest.substr(0, end);
    rest = end == string_view::npos ? string_view() : rest.substr(end);
    RELOCO_RETURN_IF_ERROR(out.try_append(head));
    const std::size_t question = rest.find('?');
    RELOCO_RETURN_IF_ERROR(detail::url::append_plain_path(out, rest.substr(0, question)));
    if (question != string_view::npos) {
      RELOCO_RETURN_IF_ERROR(out.try_append(rest.substr(question)));
    }
  } else {
    RELOCO_RETURN_IF_ERROR(out.try_append(base.scheme()));
    RELOCO_RETURN_IF_ERROR(out.try_append(string_view("://")));
    RELOCO_RETURN_IF_ERROR(out.try_append(base.host_and_port()));
    const std::size_t question = rest.find('?');
    const string_view path = rest.substr(0, question);
    if (path.empty()) {
      RELOCO_RETURN_IF_ERROR(out.try_append(base.path()));
    } else if (path.starts_with('/')) {
      RELOCO_RETURN_IF_ERROR(detail::url::append_plain_path(out, path));
    } else {
      string merged(alloc);
      const std::size_t slash = base.path().rfind('/');
      RELOCO_RETURN_IF_ERROR(
          merged.try_append(slash == string_view::npos ? string_view("/") : base.path().substr(0, slash + 1)));
      RELOCO_RETURN_IF_ERROR(merged.try_append(path));
      RELOCO_RETURN_IF_ERROR(detail::url::append_plain_path(out, merged.view()));
    }
    if (question != string_view::npos) {
      RELOCO_RETURN_IF_ERROR(out.try_append(rest.substr(question)));
    } else if (path.empty() && base.query().has_value()) {
      RELOCO_RETURN_IF_ERROR(out.try_push_back('?'));
      RELOCO_RETURN_IF_ERROR(out.try_append(*base.query()));
    }
  }
  RELOCO_RETURN_IF_ERROR(out.try_append(fragment));
  if (const result<url_view> valid = url_view::parse(out.view()); !valid) {
    return reloco::unexpected(valid.error());
  }
  return out;
}
