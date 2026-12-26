// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file url.hpp
 * @brief Splits a URL (RFC 3986) into its parts without copying, decodes and encodes percent escapes, and resolves a
 * reference such as a redirect's `Location`.
 *
 * @code
 * auto u = reloco::url_view::parse("https://example.org:8443/a%20b?x=1&y=2#top");
 * u->scheme();                              // "https"
 * u->host();                                // "example.org"; "::1" for http://[::1]/
 * u->port_or_default();                     // 8443; without one, the scheme's usual port
 * u->path();                                // "/a%20b", as written
 * for (auto p : u->query_pairs()) use(p.name, p.value);   // also as written: decode each
 *
 * auto path = reloco::percent_decode(u->path());          // result<string>: "/a b"
 * auto next = reloco::resolve_url(*u, "../other");        // result<string>
 * @endcode
 *
 * Parsing is strict: no spaces, control characters, `\` or bytes beyond ASCII, whole escapes only, and a host of
 * the characters RFC 3986 allows. Nothing is normalized. A decoded part may hold any byte, `/` and NUL included, so
 * split first and decode afterwards.
 */

#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "string.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <iterator>

namespace reloco {

/** @brief One `name=value` of a query, as written; the value is empty without a `=`. */
struct RELOCO_POINTER query_pair {
  string_view name;
  string_view value;
};

/** @brief The pairs of a query, between the `&`. Empty ones are left out. */
class RELOCO_POINTER query_range {
public:
  explicit constexpr query_range(string_view query RELOCO_LIFETIMEBOUND) noexcept : query_(query) {}

  class RELOCO_POINTER iterator {
  public:
    using value_type = query_pair;
    using difference_type = std::ptrdiff_t;
    using reference = query_pair;
    using pointer = void;
    using iterator_category = std::input_iterator_tag;

    iterator() noexcept = default;
    [[nodiscard]] query_pair operator*() const noexcept {
      const std::size_t eq = now_.find('=');
      return eq == string_view::npos ? query_pair{now_, string_view()}
                                     : query_pair{now_.substr(0, eq), now_.substr(eq + 1)};
    }
    iterator &operator++() noexcept {
      do {
        if (rest_.empty()) {
          now_ = string_view();
          return *this;
        }
        const std::size_t end = rest_.find('&');
        now_ = rest_.substr(0, end);
        rest_ = end == string_view::npos ? string_view() : rest_.substr(end + 1);
      } while (now_.empty());
      return *this;
    }
    iterator operator++(int) noexcept {
      iterator old = *this;
      ++*this;
      return old;
    }
    /** @brief Equal when as much is left: compare only iterators of one range. */
    friend bool operator==(const iterator &a, const iterator &b) noexcept {
      return a.rest_.size() == b.rest_.size() && a.now_.size() == b.now_.size();
    }
    friend bool operator!=(const iterator &a, const iterator &b) noexcept { return !(a == b); }

  private:
    friend class query_range;
    explicit iterator(string_view query RELOCO_LIFETIMEBOUND) noexcept : rest_(query) { ++*this; }
    string_view now_{};
    string_view rest_{};
  };
  [[nodiscard]] iterator begin() const noexcept { return iterator(query_); }
  [[nodiscard]] iterator end() const noexcept { return iterator(); }

private:
  string_view query_;
};

/** @brief The parts of an absolute URL with an authority (`scheme://host...`), as views of the text it was read from.
 */
class RELOCO_POINTER url_view {
public:
  /** @brief `invalid_argument` if @p text is not such a URL. */
  [[nodiscard]] RELOCO_API static result<url_view> parse(string_view text RELOCO_LIFETIMEBOUND) noexcept;

  [[nodiscard]] string_view text() const noexcept { return text_; }
  /** @brief As written; compare with `is_scheme`, since case does not count. */
  [[nodiscard]] string_view scheme() const noexcept { return scheme_; }
  [[nodiscard]] RELOCO_API bool is_scheme(string_view name) const noexcept;
  /** @brief `user` or `user:password`, if there is any. Browsers and clients should not send it on. */
  [[nodiscard]] optional<string_view> user_info() const noexcept { return user_; }
  /** @brief Without the brackets of an IPv6 address. Never empty for http, https, ws and wss. */
  [[nodiscard]] string_view host() const noexcept { return host_; }
  [[nodiscard]] bool is_ipv6_host() const noexcept { return ipv6_; }
  [[nodiscard]] optional<std::uint16_t> port() const noexcept { return port_; }
  /** @brief The port, or that of http, https, ws or wss; nothing for another scheme without a port. */
  [[nodiscard]] RELOCO_API optional<std::uint16_t> port_or_default() const noexcept;
  /** @brief Host and port as written, for a `Host` header: brackets and port included, user info not. */
  [[nodiscard]] string_view host_and_port() const noexcept { return host_port_; }
  /** @brief Empty or starting with `/`. */
  [[nodiscard]] string_view path() const noexcept { return path_; }
  /** @brief What follows `?`, if there is one. */
  [[nodiscard]] optional<string_view> query() const noexcept { return query_; }
  [[nodiscard]] query_range query_pairs() const noexcept { return query_range(query_.value_or(string_view())); }
  /** @brief What follows `#`, if there is one. It is not sent to a server. */
  [[nodiscard]] optional<string_view> fragment() const noexcept { return fragment_; }
  /** @brief Path and query as written: the target of a request, except that an empty path must be sent as `/`. */
  [[nodiscard]] string_view path_and_query() const noexcept { return path_query_; }

private:
  url_view() noexcept = default;
  string_view text_{};
  string_view scheme_{};
  optional<string_view> user_{};
  string_view host_{};
  string_view host_port_{};
  string_view path_{};
  string_view path_query_{};
  optional<string_view> query_{};
  optional<string_view> fragment_{};
  optional<std::uint16_t> port_{};
  bool ipv6_{false};
};

/** @brief What `percent_encode` leaves as it is, besides letters, digits and `-._~`. */
enum class url_part : std::uint8_t {
  component, ///< Nothing: for a name or value of a query, or one segment of a path.
  path       ///< Also `/`: for a whole path.
};

/** @brief @p text with its escapes decoded. `invalid_argument` for a `%` without two hex digits. */
[[nodiscard]] RELOCO_API result<string>
percent_decode(string_view text, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept;
/** @brief The same for a query of an HTML form, where `+` stands for a space. */
[[nodiscard]] RELOCO_API result<string>
form_decode(string_view text, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept;
/** @brief @p text with everything escaped that could mean something in that part of a URL. */
[[nodiscard]] RELOCO_API result<string>
percent_encode(string_view text, url_part part = url_part::component,
               allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept;

/**
 * @brief The URL that @p reference means on the page @p base (RFC 3986, section 5.2): absolute, `//host/path`, `/path`,
 * `path`, `?query` or `#fragment`, with `.` and `..` removed. `invalid_argument` if the outcome is not a valid URL.
 */
[[nodiscard]] RELOCO_API result<string>
resolve_url(const url_view &base, string_view reference,
            allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "url.ipp"
#endif

} // namespace reloco
