// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http_range.hpp
 * @brief Conditional and partial requests of HTTP (RFC 9110): `If-None-Match`, `Range` and their relatives. It
 * allocates nothing and does no I/O; `io/http_files.hpp` sends files with it.
 *
 * @code
 * const http::etag_text tag = http::etag_of(size, modified);              // "5a3-18f2c0a1b2c3"
 * const http::file_answer a = http::answer_for(request, {size, modified, tag.view()});
 * // a.status is 200, 206, 304, 412 or 416, and for 200 and 206 a.offset and a.length say which bytes to send.
 *
 * auto part = http::parse_content_range(response.headers.find("content-range").value_or(""));     // bytes 100-199/500
 * @endcode
 *
 * A request for several ranges at once is answered with the whole file, as RFC 9110 allows.
 */

#include "array.hpp"
#include "civil_time.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "http.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::http {

/** @brief What a request is compared with. */
struct RELOCO_POINTER file_facts {
  std::uint64_t size{0};
  optional<civil_time> modified{}; ///< Empty if not known.
  string_view etag{};              ///< With its quotes, and `W/` if it is a weak one; empty for none.
};

/** @brief Some of the bytes of something. */
struct byte_range {
  std::uint64_t offset{0};
  std::uint64_t length{0};
};

/** @brief How to answer a request for a file. */
struct file_answer {
  unsigned status{200}; ///< 200, 206, 304, 412 or 416.
  byte_range bytes{};   ///< To send, for 200 and 206.
};

namespace detail::range {

/** @brief A short text that is built from pieces. */
template <std::size_t Capacity> class short_text {
public:
  [[nodiscard]] string_view view() const & noexcept RELOCO_LIFETIMEBOUND {
    return string_view(text_.as_span().first(size_));
  }
  string_view view() && = delete;

  void put(char c) noexcept {
    if (size_ < Capacity) {
      text_[size_] = c;
      ++size_;
    }
  }
  void put(string_view s) noexcept {
    for (const char c : s) {
      put(c);
    }
  }
  /** @brief Writes @p n in base 10 or 16. */
  void number(std::uint64_t n, unsigned base) noexcept {
    constexpr string_view digits("0123456789abcdef");
    std::uint64_t scale = 1;
    while (n / scale >= base) {
      scale *= base;
    }
    for (; scale != 0; scale /= base) {
      put(digits[static_cast<std::size_t>(n / scale % base)]);
    }
  }

private:
  array<char, Capacity> text_{};
  std::size_t size_{0};
};

/** @brief Digits, all of them; one that does not fit in 64 bits is the largest number, as it is beyond any file. */
[[nodiscard]] constexpr optional<std::uint64_t> digits(string_view text) noexcept {
  std::uint64_t n = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return nullopt;
    }
    const auto d = static_cast<unsigned>(c - '0');
    n = n > (UINT64_MAX - d) / 10U ? UINT64_MAX : n * 10U + d;
  }
  return text.empty() ? optional<std::uint64_t>() : optional<std::uint64_t>(n);
}
[[nodiscard]] constexpr string_view trimmed(string_view s RELOCO_LIFETIMEBOUND) noexcept {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
    s.remove_prefix(1);
  }
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
    s.remove_suffix(1);
  }
  return s;
}
/** @brief `bytes` and the @p end after it, in any case: what follows, or nothing. */
[[nodiscard]] constexpr optional<string_view> after_unit(string_view s RELOCO_LIFETIMEBOUND, char end) noexcept {
  const string_view unit("bytes");
  if (s.size() <= unit.size() || s[unit.size()] != end) {
    return nullopt;
  }
  for (std::size_t i = 0; i < unit.size(); ++i) {
    if ((static_cast<unsigned char>(s[i]) | 0x20U) != static_cast<unsigned char>(unit[i])) {
      return nullopt;
    }
  }
  return trimmed(s.substr(unit.size() + 1));
}
[[nodiscard]] constexpr string_view opaque_part(string_view tag RELOCO_LIFETIMEBOUND) noexcept {
  return tag.starts_with("W/") ? tag.substr(2) : tag;
}
[[nodiscard]] constexpr bool is_weak(string_view tag) noexcept { return tag.starts_with("W/"); }

/** @brief Whether a list of tags, or `*`, has @p etag. The strong comparison is never true for weak ones. */
[[nodiscard]] constexpr bool list_has(string_view list, string_view etag, bool strong) noexcept {
  list = trimmed(list);
  if (list == string_view("*")) {
    return true;
  }
  while (!list.empty()) {
    const string_view rest = opaque_part(list);
    if (rest.empty() || rest.front() != '"') {
      return false; // not a list of tags
    }
    std::size_t end = 1; // a tag may have commas in it
    while (end < rest.size() && rest[end] != '"') {
      ++end;
    }
    if (end == rest.size()) {
      return false;
    }
    const string_view tag = rest.substr(0, end + 1);
    const bool weak = is_weak(list) || is_weak(etag);
    if (!etag.empty() && tag == opaque_part(etag) && !(strong && weak)) {
      return true;
    }
    list = trimmed(rest.substr(end + 1));
    while (!list.empty() && (list.front() == ',' || list.front() == ' ' || list.front() == '\t')) {
      list.remove_prefix(1);
    }
  }
  return false;
}
/** @brief The same for all headers called @p name. */
[[nodiscard]] inline bool any_has(const header_list &headers, string_view name, string_view etag,
                                  bool strong) noexcept {
  for (const header &h : headers.all()) {
    const bool same = h.name.size() == name.size() && header_list(span<const header>(&h, 1)).count(name) != 0;
    if (same && list_has(h.value, etag, strong)) {
      return true;
    }
  }
  return false;
}
[[nodiscard]] inline optional<std::int64_t> date_in(const header_list &headers, string_view name) noexcept {
  const auto text = headers.find(name);
  if (!text.has_value()) {
    return nullopt;
  }
  const auto date = civil_time::parse_http_date(*text);
  return date ? optional<std::int64_t>(date->unix_seconds()) : optional<std::int64_t>();
}

} // namespace detail::range

/** @brief An entity tag, or a `Content-Range`. */
using etag_text = detail::range::short_text<56>;
using content_range_text = detail::range::short_text<72>;

/** @brief A tag made of a size and a time, which changes when the file does, if its clock is fine enough. */
[[nodiscard]] inline etag_text etag_of(std::uint64_t size, civil_time modified) noexcept {
  etag_text out;
  out.put('"');
  out.number(size, 16);
  out.put('-');
  out.number(static_cast<std::uint64_t>(modified.unix_seconds()), 16);
  out.put('-');
  out.number(modified.nanosecond(), 16);
  out.put('"');
  return out;
}

/**
 * @brief The bytes that a `Range` header asks for, of something with @p size bytes: `bytes=0-99`, `bytes=100-` or
 * `bytes=-50`. Nothing if the header is to be ignored: it asks for several ranges, in other units, or makes no sense.
 * `out_of_range` if there are no such bytes (416).
 */
[[nodiscard]] inline result<optional<byte_range>> parse_range(string_view value, std::uint64_t size) noexcept {
  using found = optional<byte_range>;
  const auto spec = detail::range::after_unit(detail::range::trimmed(value), '=');
  if (!spec.has_value()) {
    return found();
  }
  std::size_t dash = 0;
  while (dash < spec->size() && (*spec)[dash] != '-') {
    ++dash;
  }
  if (dash == spec->size()) {
    return found();
  }
  const string_view before = spec->substr(0, dash);
  const string_view after = spec->substr(dash + 1);
  const auto first = detail::range::digits(before);
  const auto last = detail::range::digits(after);
  if ((!before.empty() && !first.has_value()) || (!after.empty() && !last.has_value()) ||
      (before.empty() && after.empty())) {
    return found();
  }
  if (!first.has_value()) { // the last so many
    const std::uint64_t count = last.value_or(0) < size ? last.value_or(0) : size;
    if (count == 0) {
      return reloco::unexpected(error::out_of_range);
    }
    return found(byte_range{size - count, count});
  }
  if (last.has_value() && *last < *first) {
    return found();
  }
  if (*first >= size) {
    return reloco::unexpected(error::out_of_range);
  }
  const std::uint64_t left = size - *first;
  const std::uint64_t wanted = last.has_value() && *last - *first < left ? *last - *first + 1U : left;
  return found(byte_range{*first, wanted < left ? wanted : left});
}

/** @brief The value of a `Content-Range`. */
struct content_range {
  optional<byte_range> bytes{};   ///< Nothing for the `bytes` without a range that comes with status 416.
  optional<std::uint64_t> size{}; ///< Of the whole, if the server knows it.
};
/** @brief Reads the value of a `Content-Range`: `bytes 100-199/500`. */
[[nodiscard]] inline result<content_range> parse_content_range(string_view value) noexcept {
  const auto spec = detail::range::after_unit(detail::range::trimmed(value), ' ');
  if (!spec.has_value()) {
    return reloco::unexpected(error::bad_message);
  }
  std::size_t slash = 0;
  while (slash < spec->size() && (*spec)[slash] != '/') {
    ++slash;
  }
  if (slash == spec->size()) {
    return reloco::unexpected(error::bad_message);
  }
  const string_view range = spec->substr(0, slash);
  const string_view whole = spec->substr(slash + 1);
  content_range out;
  out.size = detail::range::digits(whole);
  if (!out.size.has_value() && whole != string_view("*")) {
    return reloco::unexpected(error::bad_message);
  }
  if (range == string_view("*")) {
    return out.size.has_value() ? result<content_range>(out) : reloco::unexpected(error::bad_message);
  }
  std::size_t dash = 0;
  while (dash < range.size() && range[dash] != '-') {
    ++dash;
  }
  if (dash == range.size()) {
    return reloco::unexpected(error::bad_message);
  }
  const auto first = detail::range::digits(range.substr(0, dash));
  const auto last = detail::range::digits(range.substr(dash + 1));
  if (!first.has_value() || !last.has_value() || *last < *first || *last == UINT64_MAX ||
      (out.size.has_value() && *last >= *out.size)) {
    return reloco::unexpected(error::bad_message);
  }
  out.bytes = byte_range{*first, *last - *first + 1U};
  return out;
}
/** @brief The value of the `Content-Range` for the answer @p a about something with @p size bytes. */
[[nodiscard]] inline content_range_text content_range_for(const file_answer &a, std::uint64_t size) noexcept {
  content_range_text out;
  out.put("bytes ");
  if (a.bytes.length == 0) {
    out.put('*');
  } else {
    out.number(a.bytes.offset, 10);
    out.put('-');
    out.number(a.bytes.offset + (a.bytes.length - 1U), 10);
  }
  out.put('/');
  out.number(size, 10);
  return out;
}

/** @brief Decides what a GET or HEAD request gets, in the order that RFC 9110 (13.2.2) has. */
[[nodiscard]] inline file_answer answer_for(const request_head &request, const file_facts &file) noexcept {
  const header_list &h = request.headers;
  const bool head = request.method == string_view("HEAD");
  const bool reads = head || request.method == string_view("GET");
  const optional<std::int64_t> modified =
      file.modified.has_value() ? optional<std::int64_t>(file.modified->unix_seconds()) : optional<std::int64_t>();
  if (h.count("if-match") != 0) {
    if (!detail::range::any_has(h, "if-match", file.etag, true)) {
      return {412, {}};
    }
  } else if (const auto since = detail::range::date_in(h, "if-unmodified-since");
             since.has_value() && modified.has_value() && *modified > *since) {
    return {412, {}};
  }
  if (h.count("if-none-match") != 0) {
    if (detail::range::any_has(h, "if-none-match", file.etag, false)) {
      return {reads ? 304U : 412U, {}};
    }
  } else if (const auto since = detail::range::date_in(h, "if-modified-since");
             reads && since.has_value() && modified.has_value() && *modified <= *since) {
    return {304, {}};
  }
  const file_answer whole{200, {0, file.size}};
  const auto range = h.find("range");
  if (head || !reads || !range.has_value() || h.count("range") != 1) {
    return whole;
  }
  if (const auto condition = h.find("if-range"); condition.has_value()) { // the rest, but only of the same thing
    const string_view c = *condition;
    const bool is_tag = !c.empty() && (c.front() == '"' || detail::range::is_weak(c));
    const auto date = detail::range::date_in(h, "if-range");
    const bool same = is_tag ? detail::range::list_has(c, file.etag, true)
                             : date.has_value() && modified.has_value() && *date == *modified;
    if (!same) {
      return whole;
    }
  }
  const auto bytes = parse_range(*range, file.size);
  if (!bytes) {
    return {416, {}};
  }
  return bytes->has_value() ? file_answer{206, **bytes} : whole;
}

/** @brief The media type for the extension of @p path, or `application/octet-stream`. Texts are said to be UTF-8. */
[[nodiscard]] inline string_view media_type_of(string_view path) noexcept {
  struct entry {
    string_view extension;
    string_view type;
  };
  static constexpr array<entry, 40> known{{{"html", "text/html; charset=utf-8"},
                                           {"htm", "text/html; charset=utf-8"},
                                           {"css", "text/css; charset=utf-8"},
                                           {"js", "text/javascript; charset=utf-8"},
                                           {"mjs", "text/javascript; charset=utf-8"},
                                           {"json", "application/json"},
                                           {"map", "application/json"},
                                           {"txt", "text/plain; charset=utf-8"},
                                           {"md", "text/markdown; charset=utf-8"},
                                           {"csv", "text/csv; charset=utf-8"},
                                           {"xml", "application/xml"},
                                           {"svg", "image/svg+xml"},
                                           {"png", "image/png"},
                                           {"jpg", "image/jpeg"},
                                           {"jpeg", "image/jpeg"},
                                           {"gif", "image/gif"},
                                           {"webp", "image/webp"},
                                           {"avif", "image/avif"},
                                           {"bmp", "image/bmp"},
                                           {"ico", "image/x-icon"},
                                           {"woff", "font/woff"},
                                           {"woff2", "font/woff2"},
                                           {"ttf", "font/ttf"},
                                           {"otf", "font/otf"},
                                           {"mp3", "audio/mpeg"},
                                           {"ogg", "audio/ogg"},
                                           {"opus", "audio/ogg"},
                                           {"wav", "audio/wav"},
                                           {"flac", "audio/flac"},
                                           {"m4a", "audio/mp4"},
                                           {"mp4", "video/mp4"},
                                           {"webm", "video/webm"},
                                           {"m3u8", "application/vnd.apple.mpegurl"},
                                           {"wasm", "application/wasm"},
                                           {"pdf", "application/pdf"},
                                           {"zip", "application/zip"},
                                           {"gz", "application/gzip"},
                                           {"zst", "application/zstd"},
                                           {"tar", "application/x-tar"},
                                           {"webmanifest", "application/manifest+json"}}};
  std::size_t dot = path.size();
  while (dot != 0 && path[dot - 1] != '.' && path[dot - 1] != '/') {
    --dot;
  }
  if (dot != 0 && path[dot - 1] == '.') {
    const string_view extension = path.substr(dot);
    for (const entry &e : known) {
      bool same = e.extension.size() == extension.size();
      for (std::size_t i = 0; same && i < extension.size(); ++i) {
        const char c = extension[i];
        same = (c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c) == e.extension[i];
      }
      if (same) {
        return e.type;
      }
    }
  }
  return "application/octet-stream";
}

} // namespace reloco::http
