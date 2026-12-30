// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http_cookies.hpp
 * @brief Cookies (RFC 6265bis), for servers and for clients.
 *
 * @code
 * // the server
 * auto id = http::find_cookie(cookie_header, "session");                    // optional<string_view>
 * http::set_cookie c;
 * c.name = "session";
 * c.value = id_text;                                                        // Secure, HttpOnly and SameSite=Lax are
 * set c.max_age = 3600; response.header("Set-Cookie", *c.write(room));                            //
 * result<string_view>
 *
 * // the client
 * http::cookie_jar jar;
 * if (auto c = http::set_cookie::parse(header)) (void)jar.try_store(*c, "example.org", "/login", true, now);
 * auto text = jar.write("example.org", "/items", true, now, room);          // for the Cookie header; empty: none
 * @endcode
 *
 * - What a cookie says, the client can change. Sign it (`digest.hpp`), or let it be a random number that only you know
 *   the meaning of.
 * - The jar cannot know which domains are public, as `co.uk` is: it takes no cookies for a domain without a dot, and
 *   otherwise trusts the servers that you talk to.
 */

#include "allocator.hpp"
#include "array.hpp"
#include "civil_time.hpp"
#include "default_allocator.hpp"
#include "detail/http_parameters.hpp"
#include "detail/text_out.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::http {

/** @brief The value of the first cookie called @p name in a `Cookie` header: the one that fits best. */
[[nodiscard]] constexpr optional<string_view> find_cookie(string_view header RELOCO_LIFETIMEBOUND,
                                                          string_view name) noexcept {
  while (!header.empty()) {
    const std::size_t end = header.find(';');
    const string_view one = header.substr(0, end).trim_ascii();
    header = end == string_view::npos ? string_view() : header.substr(end + 1);
    const std::size_t equals = one.find('=');
    if (equals != string_view::npos && one.substr(0, equals).trim_ascii() == name) {
      return one.substr(equals + 1).trim_ascii();
    }
  }
  return nullopt;
}

namespace detail {
/** @brief Reads the dates of cookies, which are written in many ways: whatever has a time, a day, a month and a year.
 */
[[nodiscard]] inline optional<civil_time> read_cookie_date(string_view text) noexcept {
  constexpr string_view months = "janfebmaraprmayjunjulaugsepoctnovdec";
  const auto digit = [](char c) noexcept { return c >= '0' && c <= '9'; };
  const auto separates = [&digit](char c) noexcept {
    return !digit(c) && c != ':' && !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') &&
           static_cast<unsigned char>(c) < 0x7F;
  };
  array<unsigned, 3> clock{};
  unsigned day = 0;
  unsigned month = 0;
  optional<unsigned> year;
  bool timed = false;
  while (!text.empty()) {
    std::size_t n = 0;
    while (n < text.size() && !separates(text[n])) {
      ++n;
    }
    const string_view token = text.substr(0, n);
    text = text.substr(n == text.size() ? n : n + 1);
    // Up to three numbers with colons between them.
    array<unsigned, 3> numbers{};
    std::size_t count = 0;
    std::size_t digits = 0;
    std::size_t i = 0;
    for (; i < token.size() && (digit(token[i]) || (token[i] == ':' && digits != 0 && count < 2)); ++i) {
      if (token[i] == ':') {
        ++count;
        digits = 0;
      } else if (++digits <= 4) {
        numbers[count] = numbers[count] * 10U + static_cast<unsigned>(token[i] - '0');
      }
    }
    if (!timed && count == 2 && digits >= 1 && digits <= 2) {
      clock = numbers;
      timed = true;
    } else if (count == 0 && day == 0 && digits >= 1 && digits <= 2) {
      day = numbers[0];
    } else if (count == 0 && digits == 0 && month == 0 && token.size() >= 3) {
      for (unsigned m = 0; m < 12; ++m) {
        month = token.substr(0, 3).eq_ignore_ascii_case(months.substr(std::size_t{3} * m, 3)) ? m + 1 : month;
      }
    } else if (count == 0 && !year && (digits == 2 || digits == 4)) {
      year = numbers[0] + (digits == 4 ? 0U : numbers[0] < 70 ? 2000U : 1900U);
    }
  }
  if (!timed || !year || *year < 1601) {
    return nullopt;
  }
  const auto t = civil_time::from_parts(static_cast<int>(*year), month, day, clock[0], clock[1], clock[2]);
  return t ? optional<civil_time>(*t) : optional<civil_time>();
}
} // namespace detail

/** @brief Whether a cookie goes along when another site leads to this one. */
enum class same_site : std::uint8_t {
  lax,    ///< Only if the user follows a link.
  strict, ///< Never.
  none,   ///< Always; needs `secure`.
};

/** @brief A cookie as a server sets it. */
struct RELOCO_POINTER set_cookie {
  string_view name{};
  string_view value{};
  string_view domain{};             ///< Also for all below it; empty: only for the host that sets it.
  string_view path{};               ///< And all below it; empty: for that of the request.
  optional<std::int64_t> max_age{}; ///< In seconds; 0 or less deletes it. None: until the browser is closed.
  optional<civil_time> expires{};   ///< The older way to say so; `max_age` counts if there are both.
  http::same_site same_site{http::same_site::lax};
  bool secure{true};    ///< Only over TLS.
  bool http_only{true}; ///< Not for scripts in the page.

  /** @brief Reads a `Set-Cookie` header. `bad_message` if it has no name. What it says wrongly is left out, as browsers
   * do. */
  [[nodiscard]] static result<set_cookie> parse(string_view header RELOCO_LIFETIMEBOUND) noexcept {
    result<set_cookie> out{set_cookie()};
    if (auto ok = out->read(header); !ok) {
      out = reloco::unexpected(ok.error());
    }
    return out;
  }

  /** @brief Writes the `Set-Cookie` header to @p out. `invalid_argument` for characters that cannot be in one, and for
   * a cookie that no browser would take; `capacity_exceeded`. */
  [[nodiscard]] result<string_view> write(span<char> out RELOCO_LIFETIMEBOUND) const noexcept {
    const auto clean = [](string_view s, bool spaces) noexcept {
      for (const char ch : s) {
        if (ch <= (spaces ? '\x1F' : ' ') || ch > '~' || ch == ';' ||
            (!spaces && (ch == ',' || ch == '"' || ch == '\\'))) {
          return false;
        }
      }
      return true;
    };
    const bool host = name.starts_with("__Host-");
    if (!detail::is_token(name) || !clean(value, false) || !clean(domain, false) || !clean(path, true) ||
        (same_site == http::same_site::none && !secure) || (name.starts_with("__Secure-") && !secure) ||
        (host && (!secure || !domain.empty() || path != "/"))) {
      return reloco::unexpected(error::invalid_argument);
    }
    reloco::detail::text_out w(out);
    w.put(name);
    w.put("=");
    w.put(value);
    if (!domain.empty()) {
      w.put("; Domain=");
      w.put(domain);
    }
    if (!path.empty()) {
      w.put("; Path=");
      w.put(path);
    }
    if (max_age) {
      w.put("; Max-Age=");
      array<char, 20> digits{};
      std::size_t at = digits.size();
      auto rest = static_cast<std::uint64_t>(*max_age < 0 ? 0 : *max_age);
      do {
        digits[--at] = static_cast<char>('0' + rest % 10U);
        rest /= 10U;
      } while (rest != 0);
      w.put(string_view(span<const char>(digits.as_span().subspan(at))));
    }
    if (expires) {
      w.put("; Expires=");
      w.put(expires->to_http_date().view());
    }
    w.put(secure ? string_view("; Secure") : string_view());
    w.put(http_only ? string_view("; HttpOnly") : string_view());
    w.put(same_site == http::same_site::lax      ? string_view("; SameSite=Lax")
          : same_site == http::same_site::strict ? string_view("; SameSite=Strict")
                                                 : string_view("; SameSite=None"));
    return w.finish();
  }

private:
  [[nodiscard]] RELOCO_NOINLINE result<void> read(string_view header RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    secure = false;
    http_only = false;
    for (const char ch : header) {
      if (static_cast<unsigned char>(ch) < ' ' && ch != '\t') {
        return reloco::unexpected(error::bad_message);
      }
    }
    std::size_t end = header.find(';');
    const string_view pair = header.substr(0, end);
    const std::size_t equals = pair.find('=');
    name = equals == string_view::npos ? string_view() : pair.substr(0, equals).trim_ascii();
    if (name.empty()) {
      return reloco::unexpected(error::bad_message);
    }
    value = pair.substr(equals).substr(1).trim_ascii();
    while (end != string_view::npos) {
      header = header.substr(end + 1);
      end = header.find(';');
      const string_view one = header.substr(0, end);
      const std::size_t at = one.find('=');
      take(one.substr(0, at).trim_ascii(), at == string_view::npos ? string_view() : one.substr(at + 1).trim_ascii());
    }
    return {};
  }
  RELOCO_NOINLINE void take(string_view key, string_view v RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (key.eq_ignore_ascii_case(string_view("domain"))) {
      domain = v.starts_with(".") ? v.substr(1) : v;
    } else if (key.eq_ignore_ascii_case(string_view("path"))) {
      path = v.starts_with("/") ? v : string_view();
    } else if (key.eq_ignore_ascii_case(string_view("max-age"))) {
      const bool negative = v.starts_with("-");
      const string_view digits = v.substr(negative ? 1 : 0);
      std::int64_t n = 0;
      for (const char c : digits) {
        if (c < '0' || c > '9') {
          return;
        }
        n = n < 1'000'000'000'000 ? n * 10 + (c - '0') : n;
      }
      max_age = digits.empty() ? max_age : optional<std::int64_t>(negative ? -n : n);
    } else if (key.eq_ignore_ascii_case(string_view("expires"))) {
      const auto t = detail::read_cookie_date(v);
      expires = t ? t : expires;
    } else if (key.eq_ignore_ascii_case(string_view("secure"))) {
      secure = true;
    } else if (key.eq_ignore_ascii_case(string_view("httponly"))) {
      http_only = true;
    } else if (key.eq_ignore_ascii_case(string_view("samesite"))) {
      same_site = v.eq_ignore_ascii_case(string_view("strict")) ? http::same_site::strict
                  : v.eq_ignore_ascii_case(string_view("none")) ? http::same_site::none
                                                                : http::same_site::lax;
    }
  }
};

/** @brief The cookies of a client. */
class RELOCO_OWNER cookie_jar {
public:
  /** @brief At most @p most cookies; then the oldest makes room. */
  explicit cookie_jar(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator(), std::size_t most = 300) noexcept
      : all_(alloc), alloc_(alloc), most_(most == 0 ? 1 : most) {}

  /**
   * @brief Takes the cookie that @p host has set in its answer to a request for @p path, over TLS if @p secure. Whether
   * it was one that the host may set; an error if there is no memory.
   */
  [[nodiscard]] result<bool> try_store(const set_cookie &c, string_view host, string_view path, bool secure,
                                       const civil_time &now) noexcept {
    const bool wide = !c.domain.empty() && !c.domain.eq_ignore_ascii_case(host);
    const bool prefix = c.name.starts_with("__Secure-") || c.name.starts_with("__Host-");
    if ((wide && (c.domain.find('.') == string_view::npos || !is_under(host, c.domain))) || (c.secure && !secure) ||
        (prefix && !c.secure) || (c.name.starts_with("__Host-") && (!c.domain.empty() || c.path != "/")) ||
        c.name.size() + c.value.size() > 4096 || c.domain.size() > 255 || c.path.size() > 1024) {
      return false;
    }
    const string_view domain = c.domain.empty() ? host : c.domain;
    const string_view below = c.path.empty() ? directory_of(path) : c.path;
    for (std::size_t i = 0; i < all_.size(); ++i) {
      if (all_[i].name.view() == c.name && all_[i].domain.view().eq_ignore_ascii_case(domain) &&
          all_[i].path.view() == below) {
        (void)all_.try_erase_at(i);
        break;
      }
    }
    optional<civil_time> until = c.expires;
    if (c.max_age) {
      const auto end = civil_time::from_unix(now.unix_seconds() + (*c.max_age > 0 ? *c.max_age : 0));
      until = end ? optional<civil_time>(*end) : optional<civil_time>();
    }
    if (until && !(now < *until)) {
      return true; // that deleted it
    }
    RELOCO_RETURN_IF_ERROR(add(c, domain, below, until));
    if (all_.size() > most_) {
      (void)all_.try_erase_at(0);
    }
    return true;
  }

  /** @brief The `Cookie` header for a request, in @p out; empty if there is none to send. `capacity_exceeded`. */
  [[nodiscard]] result<string_view> write(string_view host, string_view path, bool secure, const civil_time &now,
                                          span<char> out RELOCO_LIFETIMEBOUND) const noexcept {
    const string_view target = path.substr(0, path.find('?'));
    reloco::detail::text_out w(out);
    // Those with longer paths first.
    for (std::size_t length = longest_path(~std::size_t{0}); length != 0; length = longest_path(length)) {
      for (const entry &e : all_) {
        if (e.path.size() != length || (e.secure && !secure) || (e.until && !(now < *e.until)) ||
            !(e.only_host ? e.domain.view().eq_ignore_ascii_case(host) : is_under(host, e.domain.view())) ||
            !covers(e.path.view(), target)) {
          continue;
        }
        w.put(w.size == 0 ? string_view() : string_view("; "));
        w.put(e.name.view());
        w.put("=");
        w.put(e.value.view());
      }
    }
    return w.finish();
  }
  [[nodiscard]] std::size_t size() const noexcept { return all_.size(); }
  void clear() noexcept { all_.clear(); }

private:
  struct entry {
    string name{};
    string value{};
    string domain{};
    string path{};
    optional<civil_time> until{};
    bool secure{false};
    bool only_host{true};
  };

  /** @brief Whether @p host is @p domain or below it; an address in digits is below nothing. */
  [[nodiscard]] static bool is_under(string_view host, string_view domain) noexcept {
    if (host.eq_ignore_ascii_case(domain)) {
      return true;
    }
    if (host.size() <= domain.size() || host[host.size() - domain.size() - 1] != '.' ||
        !host.substr(host.size() - domain.size()).eq_ignore_ascii_case(domain)) {
      return false;
    }
    const char last = host[host.size() - 1];
    return last < '0' || last > '9';
  }
  [[nodiscard]] static bool covers(string_view path, string_view target) noexcept {
    return target.starts_with(path) &&
           (target.size() == path.size() || path.ends_with("/") || target[path.size()] == '/');
  }
  [[nodiscard]] static string_view directory_of(string_view path RELOCO_LIFETIMEBOUND) noexcept {
    path = path.substr(0, path.find('?'));
    const std::size_t slash = path.rfind('/');
    return !path.starts_with("/") || slash == 0 ? string_view("/") : path.substr(0, slash);
  }
  [[nodiscard]] static RELOCO_NOINLINE result<void> copy(allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(to),
                                                         string_view from, string &to) noexcept {
    auto made = string::try_allocate(alloc, from);
    if (!made) {
      return reloco::unexpected(made.error());
    }
    to = std::move(*made);
    return {};
  }
  [[nodiscard]] static RELOCO_NOINLINE result<void> fill(allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(e), entry &e,
                                                         const set_cookie &c, string_view domain,
                                                         string_view path) noexcept {
    RELOCO_RETURN_IF_ERROR(copy(alloc, c.name, e.name));
    RELOCO_RETURN_IF_ERROR(copy(alloc, c.value, e.value));
    RELOCO_RETURN_IF_ERROR(copy(alloc, domain, e.domain));
    return copy(alloc, path, e.path);
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> add(const set_cookie &c, string_view domain, string_view path,
                                                 const optional<civil_time> &until) noexcept {
    RELOCO_RETURN_IF_ERROR(all_.try_emplace_back());
    const allocator_ref alloc = alloc_;
    const std::size_t at = all_.size() - 1;
    entry &e = all_[at];
    e.until = until;
    e.secure = c.secure;
    e.only_host = c.domain.empty();
    const result<void> done = fill(alloc, e, c, domain, path);
    if (!done) {
      (void)all_.try_erase_at(at);
    }
    return done;
  }
  /** @brief The length of the longest path that is shorter than @p than; 0 if there is none, as all begin with "/". */
  [[nodiscard]] std::size_t longest_path(std::size_t than) const noexcept {
    std::size_t out = 0;
    for (const entry &e : all_) {
      out = e.path.size() > out && e.path.size() < than ? e.path.size() : out;
    }
    return out;
  }

  vector<entry> all_;
  allocator_ref alloc_;
  std::size_t most_;
};

} // namespace reloco::http
