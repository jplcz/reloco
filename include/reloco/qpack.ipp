// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file qpack.ipp
 * @brief Out-of-line bodies for `qpack.hpp`. Included from `qpack.hpp` inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace qpack {

namespace detail {

/** @brief What both sides know from the beginning (RFC 9204, appendix A); the first one is number 0. */
inline constexpr array<http::header, 99> known{
    {{":authority", ""},
     {":path", "/"},
     {"age", "0"},
     {"content-disposition", ""},
     {"content-length", "0"},
     {"cookie", ""},
     {"date", ""},
     {"etag", ""},
     {"if-modified-since", ""},
     {"if-none-match", ""},
     {"last-modified", ""},
     {"link", ""},
     {"location", ""},
     {"referer", ""},
     {"set-cookie", ""},
     {":method", "CONNECT"},
     {":method", "DELETE"},
     {":method", "GET"},
     {":method", "HEAD"},
     {":method", "OPTIONS"},
     {":method", "POST"},
     {":method", "PUT"},
     {":scheme", "http"},
     {":scheme", "https"},
     {":status", "103"},
     {":status", "200"},
     {":status", "304"},
     {":status", "404"},
     {":status", "503"},
     {"accept", "*/*"},
     {"accept", "application/dns-message"},
     {"accept-encoding", "gzip, deflate, br"},
     {"accept-ranges", "bytes"},
     {"access-control-allow-headers", "cache-control"},
     {"access-control-allow-headers", "content-type"},
     {"access-control-allow-origin", "*"},
     {"cache-control", "max-age=0"},
     {"cache-control", "max-age=2592000"},
     {"cache-control", "max-age=604800"},
     {"cache-control", "no-cache"},
     {"cache-control", "no-store"},
     {"cache-control", "public, max-age=31536000"},
     {"content-encoding", "br"},
     {"content-encoding", "gzip"},
     {"content-type", "application/dns-message"},
     {"content-type", "application/javascript"},
     {"content-type", "application/json"},
     {"content-type", "application/x-www-form-urlencoded"},
     {"content-type", "image/gif"},
     {"content-type", "image/jpeg"},
     {"content-type", "image/png"},
     {"content-type", "text/css"},
     {"content-type", "text/html; charset=utf-8"},
     {"content-type", "text/plain"},
     {"content-type", "text/plain;charset=utf-8"},
     {"range", "bytes=0-"},
     {"strict-transport-security", "max-age=31536000"},
     {"strict-transport-security", "max-age=31536000; includesubdomains"},
     {"strict-transport-security", "max-age=31536000; includesubdomains; preload"},
     {"vary", "accept-encoding"},
     {"vary", "origin"},
     {"x-content-type-options", "nosniff"},
     {"x-xss-protection", "1; mode=block"},
     {":status", "100"},
     {":status", "204"},
     {":status", "206"},
     {":status", "302"},
     {":status", "400"},
     {":status", "403"},
     {":status", "421"},
     {":status", "425"},
     {":status", "500"},
     {"accept-language", ""},
     {"access-control-allow-credentials", "FALSE"},
     {"access-control-allow-credentials", "TRUE"},
     {"access-control-allow-headers", "*"},
     {"access-control-allow-methods", "get"},
     {"access-control-allow-methods", "get, post, options"},
     {"access-control-allow-methods", "options"},
     {"access-control-expose-headers", "content-length"},
     {"access-control-request-headers", "content-type"},
     {"access-control-request-method", "get"},
     {"access-control-request-method", "post"},
     {"alt-svc", "clear"},
     {"authorization", ""},
     {"content-security-policy", "script-src 'none'; object-src 'none'; base-uri 'none'"},
     {"early-data", "1"},
     {"expect-ct", ""},
     {"forwarded", ""},
     {"if-range", ""},
     {"origin", ""},
     {"purpose", "prefetch"},
     {"server", ""},
     {"timing-allow-origin", "*"},
     {"upgrade-insecure-requests", "1"},
     {"user-agent", ""},
     {"x-forwarded-for", ""},
     {"x-frame-options", "deny"},
     {"x-frame-options", "sameorigin"}}};

struct match {
  std::size_t number{known.size()}; // as large as this: there is none
  bool whole{false};
};
[[nodiscard]] inline match look_up(const http::header &h) noexcept {
  match m;
  for (std::size_t i = 0; i < known.size(); ++i) {
    if (known[i].name == h.name) {
      if (known[i].value == h.value) {
        return {i, true};
      }
      m.number = m.number == known.size() ? i : m.number;
    }
  }
  return m;
}
/** @brief Those that nobody between may remember either. */
[[nodiscard]] inline bool is_secret(string_view name) noexcept {
  return name == "authorization" || name == "cookie" || name == "set-cookie" || name == "proxy-authorization";
}

[[nodiscard]] inline result<void> encode_one(byte_writer &w, const http::header &h) noexcept {
  const match m = look_up(h);
  if (m.whole) {
    return hpack::detail::write_number(w, 0xC0, 6, m.number);
  }
  const bool secret = is_secret(h.name);
  if (m.number < known.size()) {
    RELOCO_RETURN_IF_ERROR(hpack::detail::write_number(w, secret ? 0x70 : 0x50, 4, m.number));
  } else {
    RELOCO_RETURN_IF_ERROR(hpack::detail::write_text(w, h.name, secret ? 0x30 : 0x20, 3));
  }
  return hpack::detail::write_text(w, h.value);
}

/** @brief A header of the table; nothing for a wrong number. */
[[nodiscard]] inline result<http::header> known_one(byte_reader &in, std::uint8_t first, unsigned bits) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const std::uint64_t number, hpack::detail::read_number(in, first, bits));
  if (number >= known.size()) {
    return reloco::unexpected(error::bad_message);
  }
  return known[static_cast<std::size_t>(number)];
}

[[nodiscard]] inline result<std::size_t> decode_all(span<const std::byte> block,
                                                    span<char> text RELOCO_LIFETIME_CAPTURE_BY(list),
                                                    span<http::header> list) noexcept {
  byte_reader in(block);
  hpack::detail::text_room room(text);
  RELOCO_ASSIGN_OR_RETURN(const std::uint8_t needs, in.try_read_u8());
  RELOCO_ASSIGN_OR_RETURN(const std::uint8_t base, in.try_read_u8());
  RELOCO_ASSIGN_OR_RETURN(const std::uint64_t from, hpack::detail::read_number(in, base, 7));
  (void)from;
  if (needs != 0 || (base & 0x80U) != 0) { // of what was remembered, which is nothing
    return reloco::unexpected(error::bad_message);
  }
  std::size_t n = 0;
  while (in.remaining() != 0) {
    RELOCO_ASSIGN_OR_RETURN(const std::uint8_t first, in.try_read_u8());
    http::header h;
    if ((first & 0xC0U) == 0xC0U) {
      RELOCO_ASSIGN_OR_RETURN(h, known_one(in, first, 6));
    } else if ((first & 0xD0U) == 0x50U) {
      RELOCO_ASSIGN_OR_RETURN(h, known_one(in, first, 4));
      RELOCO_ASSIGN_OR_RETURN(h.value, room.read(in));
    } else if ((first & 0xE0U) == 0x20U) {
      RELOCO_ASSIGN_OR_RETURN(h.name, room.read(in, first, 3));
      RELOCO_ASSIGN_OR_RETURN(h.value, room.read(in));
    } else {
      return reloco::unexpected(error::bad_message);
    }
    if (n == list.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    list[n] = h;
    ++n;
  }
  return n;
}

} // namespace detail

RELOCO_API std::size_t section_size(span<const http::header> list) noexcept {
  std::size_t n = 0;
  for (const http::header &h : list) {
    n += h.name.size() + h.value.size() + 32U;
  }
  return n;
}
RELOCO_API result<std::size_t> encode(span<const http::header> first, span<const http::header> rest,
                                      span<std::byte> to) noexcept {
  byte_writer w(to);
  bool good = w.try_write_u8(0) && w.try_write_u8(0);
  for (const http::header &h : first) {
    good = good && detail::encode_one(w, h);
  }
  for (const http::header &h : rest) {
    good = good && detail::encode_one(w, h);
  }
  if (!good) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  return w.position();
}
RELOCO_API result<http::header_list> decode(span<const std::byte> block, span<char> text,
                                            span<http::header> list) noexcept {
  const auto n = detail::decode_all(block, text, list);
  if (!n) {
    return reloco::unexpected(n.error() == error::capacity_exceeded ? n.error() : error::bad_message);
  }
  return http::header_list(span<const http::header>(list).first(*n));
}

} // namespace qpack
