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

/** @brief How many entries a block needs (RFC 9204, 4.5.1.1). */
[[nodiscard]] inline result<std::uint64_t> read_needs(byte_reader &in, const table &t) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const std::uint8_t first, in.try_read_u8());
  RELOCO_ASSIGN_OR_RETURN(const std::uint64_t sent, hpack::detail::read_number(in, first, 8));
  if (sent == 0) {
    return std::uint64_t{0};
  }
  const std::uint64_t most = t.capacity() / table::overhead;
  const std::uint64_t round = saturating_sum(most, most);
  if (sent > round) {
    return reloco::unexpected(error::bad_message);
  }
  const std::uint64_t end = saturating_sum(t.inserted(), most);
  std::uint64_t needs = end / round * round + sent - 1U;
  if (needs > end) {
    if (needs <= round) {
      return reloco::unexpected(error::bad_message);
    }
    needs -= round;
  }
  if (needs == 0) {
    return reloco::unexpected(error::bad_message);
  }
  return needs;
}

/** @brief What the numbers of a block count from. */
struct counted {
  std::uint64_t needs{0};
  std::uint64_t base{0};
};
[[nodiscard]] inline result<http::header> remembered(const table &t RELOCO_LIFETIMEBOUND, const counted &c,
                                                     std::uint64_t number, bool after) noexcept {
  if (!after && number >= c.base) {
    return reloco::unexpected(error::bad_message);
  }
  const std::uint64_t at = after ? c.base + number : c.base - number - 1U;
  const optional<http::header> h = at < c.needs ? t.find(at) : nullopt;
  if (!h) {
    return reloco::unexpected(error::bad_message);
  }
  return *h;
}

[[nodiscard]] inline result<std::size_t> decode_all(span<const std::byte> block, const table &t,
                                                    span<char> text RELOCO_LIFETIME_CAPTURE_BY(list),
                                                    span<http::header> list) noexcept {
  byte_reader in(block);
  hpack::detail::text_room room(text);
  counted c;
  RELOCO_ASSIGN_OR_RETURN(c.needs, read_needs(in, t));
  RELOCO_ASSIGN_OR_RETURN(const std::uint8_t sign, in.try_read_u8());
  RELOCO_ASSIGN_OR_RETURN(const std::uint64_t from, hpack::detail::read_number(in, sign, 7));
  const bool before = (sign & 0x80U) != 0;
  if (c.needs > t.inserted() || (before && from >= c.needs)) {
    return reloco::unexpected(error::bad_message);
  }
  c.base = before ? c.needs - from - 1U : c.needs + from;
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
    } else { // of what is remembered: copied, as the table may change
      const bool whole = (first & 0x80U) != 0 || (first & 0xF0U) == 0x10U;
      const bool after = (first & 0xE0U) == 0;
      const unsigned bits = (first & 0x80U) != 0 ? 6 : whole || !after ? 4 : 3;
      RELOCO_ASSIGN_OR_RETURN(const std::uint64_t number, hpack::detail::read_number(in, first, bits));
      RELOCO_ASSIGN_OR_RETURN(const http::header old, remembered(t, c, number, after));
      RELOCO_ASSIGN_OR_RETURN(h.name, room.copy(old.name));
      RELOCO_ASSIGN_OR_RETURN(h.value, whole ? room.copy(old.value) : room.read(in));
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
  const auto n = detail::decode_all(block, table({}), text, list);
  if (!n) {
    return reloco::unexpected(n.error() == error::capacity_exceeded ? n.error() : error::bad_message);
  }
  return http::header_list(span<const http::header>(list).first(*n));
}

// ---- What is remembered ----

RELOCO_API std::size_t table::number_at(std::size_t at) const noexcept {
  return std::to_integer<std::size_t>(room_[at]) << 8U | std::to_integer<std::size_t>(room_[at + 1U]);
}
RELOCO_API http::header table::at(std::size_t begin) const noexcept {
  const std::size_t name = number_at(begin);
  const std::size_t value = number_at(begin + 2U);
  const span<const std::byte> text =
      span<const std::byte>(room_).subspan(saturating_sum(begin, head)).first(saturating_sum(name, value));
  return {string_view::from_bytes(text.first(name)), string_view::from_bytes(text.subspan(name))};
}
RELOCO_API void table::make_room(std::size_t size) noexcept {
  while (count_ != 0 && (size_ > limit_ || size > limit_ - size_)) {
    const std::size_t text = number_at(begin_) + number_at(begin_ + 2U);
    begin_ += text + around;
    size_ -= text + overhead;
    ++oldest_;
    --count_;
  }
}
RELOCO_API void table::set_limit(std::size_t limit) noexcept {
  limit_ = limit < room_.size() ? limit : room_.size();
  make_room(0);
}
RELOCO_API bool table::has_room(const http::header &h, std::uint64_t keep) const noexcept {
  const std::size_t needed = h.name.size() + h.value.size() + overhead;
  if (needed > limit_) {
    return false;
  }
  std::size_t left = size_;
  std::size_t from = begin_;
  for (std::uint64_t i = oldest_; needed > limit_ - left; ++i) {
    if (i >= keep || i == inserted()) {
      return false;
    }
    const std::size_t text = number_at(from) + number_at(from + 2U);
    from += text + around;
    left -= text + overhead;
  }
  return true;
}
RELOCO_API bool table::add(const http::header &h) noexcept {
  if (h.name.size() > limit_ || h.value.size() > limit_ || h.name.size() + h.value.size() + overhead > limit_) {
    return false;
  }
  const std::size_t text = h.name.size() + h.value.size();
  make_room(text + overhead);
  if (room_.size() - end_ < text + around) {
    for (std::size_t i = begin_; i < end_; ++i) {
      room_[i - begin_] = room_[i];
    }
    end_ -= begin_;
    begin_ = 0;
  }
  byte_writer w(room_.subspan(end_));
  const bool ok = w.try_write_be(static_cast<std::uint16_t>(h.name.size())) &&
                  w.try_write_be(static_cast<std::uint16_t>(h.value.size())) && w.try_write_bytes(h.name.as_bytes()) &&
                  w.try_write_bytes(h.value.as_bytes()) && w.try_write_be(static_cast<std::uint16_t>(text));
  RELOCO_ASSERT(ok, "qpack: an entry counts 32 bytes more than its text");
  end_ += text + around;
  size_ += text + overhead;
  ++count_;
  return true;
}
RELOCO_API optional<http::header> table::find(std::uint64_t number) const noexcept {
  if (number < oldest_ || number >= inserted()) {
    return nullopt;
  }
  std::size_t end = end_; // the newer ones are used more often
  for (std::uint64_t i = inserted() - 1U; i != number; --i) {
    end -= number_at(end - 2U) + around;
  }
  return at(end - number_at(end - 2U) - around);
}
RELOCO_API table::match table::look_up(const http::header &h, std::uint64_t before) const noexcept {
  match m;
  std::size_t end = end_;
  for (std::uint64_t i = inserted(); i != oldest_; --i) {
    const std::size_t begin = end - number_at(end - 2U) - around;
    const http::header one = at(begin);
    if (i <= before && one.name == h.name) {
      m.name = m.name ? m.name : optional<std::uint64_t>(i - 1U);
      if (one.value == h.value) {
        m.whole = i - 1U;
        return m;
      }
    }
    end = begin;
  }
  return m;
}

namespace detail {

/** @brief Looks how long a line is, of which a part may be missing. */
class RELOCO_POINTER line_scanner {
public:
  explicit line_scanner(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : in_(in) {}
  /** @brief A number in the lowest @p bits of the next byte, and what follows. */
  [[nodiscard]] std::uint64_t number(unsigned bits) noexcept {
    const std::uint64_t most = (std::uint64_t{1} << bits) - 1U;
    const std::uint64_t first = byte() & most;
    std::uint64_t v = first;
    bool more = first == most;
    for (unsigned shift = 0; more && !cut_ && !wrong_; shift += 7) {
      const std::uint64_t b = byte();
      wrong_ = shift > 56; // more than any number that QUIC has
      v += wrong_ ? 0U : (b & 0x7FU) << shift;
      more = (b & 0x80U) != 0;
    }
    return v;
  }
  void text(unsigned bits) noexcept {
    const std::uint64_t size = number(bits);
    cut_ = cut_ || size > in_.size() - at_;
    at_ += cut_ ? 0U : static_cast<std::size_t>(size);
  }
  [[nodiscard]] bool wrong() const noexcept { return wrong_; }
  /** @brief 0: it is not all there. */
  [[nodiscard]] std::size_t size() const noexcept { return cut_ ? 0 : at_; }

private:
  [[nodiscard]] std::uint64_t byte() noexcept {
    cut_ = cut_ || at_ == in_.size();
    if (cut_) {
      return 0;
    }
    ++at_;
    return std::to_integer<std::uint64_t>(in_[at_ - 1U]);
  }
  span<const std::byte> in_;
  std::size_t at_{0};
  bool cut_{false};
  bool wrong_{false};
};

/** @brief Those that are another one each time: they would only drive others out. */
[[nodiscard]] inline bool is_new_each_time(string_view name) noexcept {
  constexpr array<string_view, 14> names{{":path", "age", "content-length", "content-range", "date", "etag", "expires",
                                          "if-match", "if-modified-since", "if-none-match", "last-modified", "location",
                                          "range", "referer"}};
  for (const string_view one : names) {
    if (name == one) {
      return true;
    }
  }
  return false;
}
[[nodiscard]] inline std::size_t write_line(span<std::byte> to, std::uint8_t first, unsigned bits,
                                            std::uint64_t v) noexcept {
  byte_writer w(to);
  return hpack::detail::write_number(w, first, bits, v) ? w.position() : 0U;
}

} // namespace detail

// ---- Reading ----

RELOCO_API result<std::size_t> decoder::hear(span<const std::byte> in, span<char> scratch) noexcept {
  if (in.empty()) {
    return std::size_t{0};
  }
  const auto first = std::to_integer<std::uint8_t>(in[0]);
  const bool by_name = (first & 0x80U) != 0; // as the name of another one
  const bool by_text = !by_name && (first & 0x40U) != 0;
  detail::line_scanner scan(in);
  if (by_text) {
    scan.text(5);
  } else {
    (void)scan.number(by_name ? 6 : 5);
  }
  if (by_name || by_text) {
    scan.text(7);
  }
  if (scan.wrong()) {
    return reloco::unexpected(error::bad_message);
  }
  if (scan.size() == 0) {
    return std::size_t{0};
  }

  byte_reader line(in.first(scan.size()));
  RELOCO_ASSIGN_OR_RETURN(const std::uint8_t again, line.try_read_u8());
  hpack::detail::text_room room(scratch);
  http::header h;
  if (by_text) {
    RELOCO_ASSIGN_OR_RETURN(h.name, room.read(line, again, 5));
    RELOCO_ASSIGN_OR_RETURN(h.value, room.read(line));
  } else if (by_name && (first & 0x40U) != 0) {
    RELOCO_ASSIGN_OR_RETURN(h, detail::known_one(line, again, 6));
    RELOCO_ASSIGN_OR_RETURN(h.value, room.read(line));
  } else {
    RELOCO_ASSIGN_OR_RETURN(const std::uint64_t number, hpack::detail::read_number(line, again, by_name ? 6 : 5));
    if (!by_name && (first & 0x20U) != 0) {
      if (number > table_.capacity()) {
        return reloco::unexpected(error::bad_message);
      }
      table_.set_limit(static_cast<std::size_t>(number));
      return scan.size();
    }
    const optional<http::header> old =
        number < table_.inserted() ? table_.find(table_.inserted() - number - 1U) : nullopt;
    if (!old) {
      return reloco::unexpected(error::bad_message);
    }
    RELOCO_ASSIGN_OR_RETURN(h.name, room.copy(old->name)); // adding moves the table
    RELOCO_ASSIGN_OR_RETURN(h.value, by_name ? room.read(line) : room.copy(old->value));
  }
  if (!table_.add(h)) {
    return reloco::unexpected(error::bad_message);
  }
  return scan.size();
}
RELOCO_API result<bool> decoder::can_decode(span<const std::byte> block) const noexcept {
  byte_reader in(block);
  const auto needs = detail::read_needs(in, table_);
  if (!needs) {
    return reloco::unexpected(error::bad_message);
  }
  return *needs <= table_.inserted();
}
RELOCO_API result<http::header_list> decoder::decode(span<const std::byte> block, span<char> text,
                                                     span<http::header> list) noexcept {
  const auto n = detail::decode_all(block, table_, text, list);
  if (!n) {
    return reloco::unexpected(n.error() == error::capacity_exceeded ? n.error() : error::bad_message);
  }
  return http::header_list(span<const http::header>(list).first(*n));
}
RELOCO_API std::size_t decoder::acknowledge(std::uint64_t stream, span<const std::byte> block,
                                            span<std::byte> to) noexcept {
  byte_reader in(block);
  const std::uint64_t needs = detail::read_needs(in, table_).value_or(0);
  if (needs == 0) {
    return 0;
  }
  told_ = told_ < needs ? needs : told_; // says that, too
  return detail::write_line(to, 0x80, 7, stream);
}
RELOCO_API std::size_t decoder::give_up(std::uint64_t stream, span<std::byte> to) const noexcept {
  return table_.capacity() == 0 ? 0 : detail::write_line(to, 0x40, 6, stream);
}
RELOCO_API std::size_t decoder::report(span<std::byte> to) noexcept {
  if (told_ >= table_.inserted()) {
    return 0;
  }
  const std::size_t n = detail::write_line(to, 0x00, 6, table_.inserted() - told_);
  told_ = n == 0 ? told_ : table_.inserted();
  return n;
}

// ---- Writing ----

RELOCO_API void encoder::set_limit(std::uint64_t theirs) noexcept {
  most_ = theirs / table::overhead;
  table_.set_limit(theirs < table_.capacity() ? static_cast<std::size_t>(theirs) : table_.capacity());
  limit_due_ = table_.limit() != 0;
}
RELOCO_API std::uint64_t encoder::in_use(const encoded &now) const noexcept {
  std::uint64_t first = known_;
  first = now.needs != 0 && now.first < first ? now.first : first;
  for (const section &s : sections_.first(open_)) {
    first = s.first < first ? s.first : first;
  }
  return first;
}
/** @brief Puts a header into the table if it is worth that. */
RELOCO_API void encoder::add(const http::header &h, const encoded &now, byte_writer &lines) noexcept {
  const std::size_t text = h.name.size() + h.value.size();
  if (limit_due_ || text + table::overhead > table_.limit() / 4U || lines.remaining() < text + 12U ||
      detail::is_secret(h.name) || detail::is_new_each_time(h.name) || !table_.has_room(h, in_use(now))) {
    return;
  }
  const detail::match known = detail::look_up(h);
  const table::match old = table_.look_up(h, table_.inserted());
  if (old.whole) { // on its way
    return;
  }
  bool ok = true;
  if (known.number < detail::known.size()) {
    ok = hpack::detail::write_number(lines, 0xC0, 6, known.number) && hpack::detail::write_text(lines, h.value);
  } else if (old.name) { // read before the new one drives anything out
    ok = hpack::detail::write_number(lines, 0x80, 6, table_.inserted() - *old.name - 1U) &&
         hpack::detail::write_text(lines, h.value);
  } else {
    ok = hpack::detail::write_text(lines, h.name, 0x40, 5) && hpack::detail::write_text(lines, h.value);
  }
  ok = ok && table_.add(h);
  RELOCO_ASSERT(ok, "qpack: there was room for that");
}
RELOCO_API result<void> encoder::encode_one(byte_writer &w, const http::header &h, encoded &now,
                                            byte_writer &lines) noexcept {
  const detail::match known = detail::look_up(h);
  if (known.whole || detail::is_secret(h.name) || table_.limit() == 0) {
    return detail::encode_one(w, h);
  }
  const table::match old = open_ < sections_.size() ? table_.look_up(h, known_) : table::match();
  const optional<std::uint64_t> used = old.whole ? old.whole : known.number < detail::known.size() ? nullopt : old.name;
  if (used) { // all numbers count back from what was known to have come
    now.first = now.needs == 0 || *used < now.first ? *used : now.first;
    now.needs = *used < now.needs ? now.needs : *used + 1U;
  }
  if (old.whole) {
    return hpack::detail::write_number(w, 0x80, 6, known_ - *old.whole - 1U);
  }
  if (used) {
    RELOCO_RETURN_IF_ERROR(hpack::detail::write_number(w, 0x40, 4, known_ - *used - 1U));
    RELOCO_RETURN_IF_ERROR(hpack::detail::write_text(w, h.value));
  } else {
    RELOCO_RETURN_IF_ERROR(detail::encode_one(w, h));
  }
  add(h, now, lines);
  return {};
}
RELOCO_API result<encoder::encoded> encoder::encode(span<const http::header> first, span<const http::header> rest,
                                                    span<std::byte> to, byte_writer &lines) noexcept {
  if (limit_due_ && lines.remaining() >= 12) {
    limit_due_ = !hpack::detail::write_number(lines, 0x20, 5, table_.limit());
  }
  // The headers first, then what comes before them: only now it is known.
  constexpr std::size_t before = 6; // two numbers of up to 4096
  if (to.size() < before) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  encoded now;
  byte_writer w(to.subspan(before));
  bool good = true;
  for (const http::header &h : first) {
    good = good && encode_one(w, h, now, lines);
  }
  for (const http::header &h : rest) {
    good = good && encode_one(w, h, now, lines);
  }
  byte_writer start(to.first(before));
  good = good && hpack::detail::write_number(start, 0, 8, now.needs == 0 ? 0U : now.needs % (2U * most_) + 1U) &&
         hpack::detail::write_number(start, 0, 7, now.needs == 0 ? 0U : known_ - now.needs);
  if (!good) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const std::size_t gap = before - start.position();
  now.size = start.position() + w.position();
  for (std::size_t i = start.position(); gap != 0 && i < now.size; ++i) {
    to[i] = to[i + gap];
  }
  return now;
}
RELOCO_API void encoder::sent(std::uint64_t stream, const encoded &block) noexcept {
  if (block.needs != 0 && open_ < sections_.size()) {
    sections_[open_] = {stream, block.needs, block.first};
    ++open_;
  }
}
RELOCO_API void encoder::remove(std::size_t at) noexcept {
  --open_;
  for (std::size_t i = at; i < open_; ++i) {
    sections_[i] = sections_[i + 1U];
  }
}
RELOCO_API result<std::size_t> encoder::hear(span<const std::byte> in) noexcept {
  if (in.empty()) {
    return std::size_t{0};
  }
  const auto first = std::to_integer<std::uint8_t>(in[0]);
  const bool read = (first & 0x80U) != 0;
  const bool gave_up = !read && (first & 0x40U) != 0;
  detail::line_scanner scan(in);
  const std::uint64_t number = scan.number(read ? 7 : 6);
  if (scan.wrong()) {
    return reloco::unexpected(error::bad_message);
  }
  if (scan.size() == 0) {
    return std::size_t{0};
  }
  if (!read && !gave_up) {
    if (number == 0 || number > table_.inserted() - known_) {
      return reloco::unexpected(error::bad_message);
    }
    known_ += number;
    return scan.size();
  }
  bool found = false;
  for (std::size_t i = 0; i < open_ && !(read && found);) {
    if (sections_[i].stream != number) {
      ++i;
      continue;
    }
    found = true;
    known_ = read && sections_[i].needs > known_ ? sections_[i].needs : known_;
    remove(i);
  }
  if (read && !found) {
    return reloco::unexpected(error::bad_message);
  }
  return scan.size();
}

} // namespace qpack
