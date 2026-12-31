// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file http2.ipp
 * @brief Out-of-line bodies for `http2.hpp`. Included from `http2.hpp` inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace http2 {

namespace detail {

inline constexpr string_view preface{"PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"};

inline constexpr std::uint8_t flag_end = 0x01; // or "ack"
inline constexpr std::uint8_t flag_whole = 0x04;
inline constexpr std::uint8_t flag_padded = 0x08;
inline constexpr std::uint8_t flag_priority = 0x20;

/** @brief Two numbers of four bytes, as most small frames have. */
[[nodiscard]] inline array<std::byte, 8> two_numbers(std::uint32_t a, std::uint32_t b) noexcept {
  array<std::byte, 8> what{};
  for (std::size_t i = 0; i < 4; ++i) {
    what[i] = static_cast<std::byte>(a >> (24U - 8U * i) & 0xFFU);
    what[4 + i] = static_cast<std::byte>(b >> (24U - 8U * i) & 0xFFU);
  }
  return what;
}
inline void write_head(span<std::byte> to, std::size_t size, std::uint8_t type, std::uint8_t flags,
                       stream_id id) noexcept {
  byte_writer w(to);
  const bool ok = w.try_write_u8(static_cast<std::uint8_t>(size >> 16U & 0xFFU)) &&
                  w.try_write_be(static_cast<std::uint16_t>(size & 0xFFFFU)) && w.try_write_u8(type) &&
                  w.try_write_u8(flags) && w.try_write_be(id);
  RELOCO_ASSERT(ok, "http2: a frame begins with 9 bytes");
}

/** @brief A regular header, as HTTP/2 wants it: a name in small letters, and nothing about the connection. */
[[nodiscard]] inline bool is_allowed(const http::header &h) noexcept {
  for (const char c : h.name) {
    if (c >= 'A' && c <= 'Z') {
      return false;
    }
  }
  return http::detail::is_token(h.name) && http::detail::all_of(h.value, http::detail::is_text_char) &&
         h.name != "connection" && h.name != "keep-alive" && h.name != "proxy-connection" &&
         h.name != "transfer-encoding" && h.name != "upgrade" && (h.name != "te" || h.value == "trailers");
}
[[nodiscard]] inline bool all_allowed(span<const http::header> list) noexcept {
  for (const http::header &h : list) {
    if (!is_allowed(h)) {
      return false;
    }
  }
  return true;
}
[[nodiscard]] inline bool is_target(string_view text) noexcept {
  return !text.empty() && http::detail::all_of(text, http::detail::is_target_char);
}

/** @brief Takes the headers that begin with ':' into @p e; false if they are not those of such a message. */
[[nodiscard]] inline bool read_pseudo(span<const http::header> list, event &e) noexcept {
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
  for (const http::header &h : list) {
    bool ok = false;
    if (e.kind == event_kind::response) {
      ok = h.name == ":status" && !has_status && h.value.size() == 3;
      has_status = true;
      for (const char c : h.value) {
        ok = ok && http::detail::is_digit(c);
        e.status = e.status * 10U + static_cast<unsigned>(c - '0');
      }
      ok = ok && e.status >= 100;
    } else if (h.name == ":method") {
      ok = once(has_method, e.method, h.value) && http::detail::is_token(h.value);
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
  if (e.kind == event_kind::response) {
    return has_status;
  }
  if (has_method && e.method == "CONNECT") {
    return has_authority && !has_scheme && !has_target;
  }
  return has_method && has_scheme && has_target;
}

/** @brief The size of the body, or -1 if it is not said; nothing if what is said makes no sense. */
[[nodiscard]] inline optional<std::int64_t> read_length(http::header_list headers) noexcept {
  const auto text = headers.find("content-length");
  if (!text.has_value()) {
    return std::int64_t{-1};
  }
  if (headers.count("content-length") != 1 || text->empty() || text->size() > 18) {
    return nullopt;
  }
  std::int64_t v = 0;
  for (const char c : *text) {
    if (!http::detail::is_digit(c)) {
      return nullopt;
    }
    v = v * 10 + (c - '0');
  }
  return v;
}

} // namespace detail

RELOCO_API session::session(http2::side which, const http2::rooms &memory, const settings &s) noexcept
    : side_(which), room_(memory), settings_(s), decoder_(memory.table_in), encoder_(memory.table_out) {
  RELOCO_ASSERT(memory.in.size() >= min_room && memory.out.size() >= min_room &&
                    memory.table_in.size() >= hpack::default_table && !memory.streams.empty(),
                "http2: too little room");
  settings_.window = std::min<std::uint32_t>(std::max<std::uint32_t>(s.window, 1024), 0x3FFFFFFF);
  settings_.connection_window =
      std::min<std::uint32_t>(std::max<std::uint32_t>(s.connection_window, 65535), 0x3FFFFFFF);
}

RELOCO_API result<void> session::start() noexcept {
  if (started_) {
    return reloco::unexpected(error::invalid_state);
  }
  started_ = true;
  preface_ = side_ == http2::side::client;
  if (preface_) {
    grow_out(detail::preface.size()).copy_from(detail::preface.as_bytes());
  }
  const bool server = side_ == http2::side::server;
  array<std::byte, 18> what{};
  byte_writer w(what.as_span());
  const auto most = static_cast<std::uint32_t>(std::min<std::size_t>(room_.streams.size(), UINT32_MAX));
  const auto text = static_cast<std::uint32_t>(std::min<std::size_t>(room_.text.size(), UINT32_MAX));
  // As many streams as there is memory for, or no pushed ones; windows; and how long headers may be.
  const bool ok = w.try_write_be(std::uint16_t{server ? std::uint16_t{3} : std::uint16_t{2}}) &&
                  w.try_write_be(server ? most : 0U) && w.try_write_be(std::uint16_t{4}) &&
                  w.try_write_be(settings_.window) && w.try_write_be(std::uint16_t{6}) && w.try_write_be(text);
  RELOCO_ASSERT(ok, "http2: three settings");
  put(frame::settings, 0, 0, what.as_span());
  if (settings_.connection_window > 65535U) {
    put_number(frame::window, 0, settings_.connection_window - 65535U);
    window_in_ = settings_.connection_window;
  }
  return {};
}

// Output.

RELOCO_API span<std::byte> session::grow_out(std::size_t size) noexcept {
  if (room_.out.size() - end_out_ < size && !held_) {
    for (std::size_t i = begin_out_; i < end_out_; ++i) {
      room_.out[i - begin_out_] = room_.out[i];
    }
    end_out_ -= begin_out_;
    begin_out_ = 0;
  }
  const std::size_t at = end_out_;
  end_out_ += size;
  return room_.out.subspan(at, size);
}
RELOCO_API void session::put(frame type, std::uint8_t flags, stream_id id, span<const std::byte> payload) noexcept {
  const span<std::byte> to = grow_out(head_size + payload.size());
  detail::write_head(to, payload.size(), static_cast<std::uint8_t>(type), flags, id);
  to.subspan(head_size).copy_from(payload);
}
RELOCO_API void session::put_number(frame type, stream_id id, std::uint32_t v) noexcept {
  const array<std::byte, 8> what = detail::two_numbers(v, 0);
  put(type, 0, id, what.as_span().first(4));
}
RELOCO_API void session::sent(std::size_t count) noexcept {
  RELOCO_ASSERT(count <= end_out_ - begin_out_, "http2: sent more than there was");
  held_ = false;
  begin_out_ += count;
  if (begin_out_ == end_out_) {
    begin_out_ = 0;
    end_out_ = 0;
  }
  settle();
}
RELOCO_API error session::fail(reason why, error e) noexcept {
  if (free_out() >= head_size + 8) {
    const array<std::byte, 8> what = detail::two_numbers(last_theirs_, static_cast<std::uint32_t>(why));
    put(frame::go_away, 0, 0, what.as_span());
  }
  failure_ = e;
  return e;
}
RELOCO_API void session::settle() noexcept {
  if (!started_ || failure_.has_value()) {
    return;
  }
  if (leave_due_ && has_room()) {
    leave_due_ = false;
    const array<std::byte, 8> what = detail::two_numbers(last_theirs_, 0);
    put(frame::go_away, 0, 0, what.as_span());
  }
  if (used_ >= settings_.connection_window / 2U && has_room()) {
    put_number(frame::window, 0, used_);
    window_in_ += used_;
    used_ = 0;
  }
  for (std::size_t i = 0; i < room_.streams.size() && has_room(); ++i) {
    const detail::stream s = room_.streams[i];
    if (s.id == 0) {
      continue;
    }
    if (s.reset_due) {
      put_number(frame::reset, s.id, static_cast<std::uint32_t>(s.why));
      room_.streams[i] = detail::stream();
    } else if (s.end_due) {
      room_.streams[i].end_due = false;
      put(frame::data, detail::flag_end, s.id, {});
      close_if_done(s.id);
    } else if (!s.paused && !s.their_end && s.used >= settings_.window / 2U) {
      put_number(frame::window, s.id, s.used);
      room_.streams[i].window_in += s.used;
      room_.streams[i].used = 0;
    }
  }
}

// Streams.

RELOCO_API optional<detail::stream &> session::find(stream_id id) noexcept {
  for (detail::stream &s : room_.streams) {
    if (s.id == id && id != 0 && !s.reset_due) {
      return s;
    }
  }
  return nullopt;
}
RELOCO_API bool session::open_stream(stream_id id) noexcept {
  for (detail::stream &s : room_.streams) {
    if (s.id == 0) {
      s = detail::stream();
      s.id = id;
      s.window_out = their_window_;
      s.window_in = std::max<std::int64_t>(settings_.window, 65535); // that holds until our settings have arrived
      return true;
    }
  }
  return false;
}
RELOCO_API void session::close_if_done(stream_id id) noexcept {
  if (const auto s = find(id); s.has_value() && s->their_end && s->our_end && !s->end_due) {
    *s = detail::stream();
    offences_ -= offences_ != 0 ? 1U : 0U;
  }
}
RELOCO_API std::size_t session::open() const noexcept {
  std::size_t n = 0;
  for (const detail::stream &s : room_.streams) {
    n += s.id != 0 ? 1U : 0U;
  }
  return n;
}
RELOCO_API void session::reset(stream_id id, reason why) noexcept {
  if (const auto s = find(id); s.has_value()) {
    s->reset_due = true;
    s->why = why;
  }
  settle();
}
RELOCO_API void session::pause(stream_id id) noexcept {
  if (const auto s = find(id); s.has_value()) {
    s->paused = true;
  }
}
RELOCO_API void session::resume(stream_id id) noexcept {
  if (const auto s = find(id); s.has_value()) {
    s->paused = false;
  }
  settle();
}
RELOCO_API void session::go_away() noexcept {
  if (!leaving_) {
    leaving_ = true;
    leave_due_ = true;
    settle();
  }
}
RELOCO_API result<void> session::offend() noexcept {
  ++offences_;
  if (offences_ > 100U + 2U * room_.streams.size()) {
    return reloco::unexpected(fail(reason::calm, error::security_violation));
  }
  return {};
}

// What is sent.

RELOCO_API result<void> session::write_block(stream_id id, span<const http::header> first,
                                             span<const http::header> rest, bool end) noexcept {
  if (!detail::all_allowed(rest)) {
    return reloco::unexpected(error::invalid_argument);
  }
  std::size_t most = hpack::encoder::most_to_begin;
  for (const http::header &h : first) {
    most += hpack::encoder::most(h);
  }
  for (const http::header &h : rest) {
    most += hpack::encoder::most(h);
  }
  if (most > max_frame || most > room_.out.size() - reserve - head_size) {
    return reloco::unexpected(error::message_too_large);
  }
  const std::size_t needs = most + reserve + head_size;
  if (free_out() < needs) {
    if (const auto s = find(id); s.has_value()) {
      s->needs = needs;
    } else {
      request_needs_ = needs;
    }
    return reloco::unexpected(error::busy);
  }
  // Nothing may fail from here on: the table is changed.
  const std::size_t before = end_out_ - begin_out_;
  const span<std::byte> room = grow_out(head_size + most);
  byte_writer w(room.subspan(head_size));
  bool ok = encoder_.begin(w).has_value();
  for (const http::header &h : first) {
    ok = ok && encoder_.add(w, h);
  }
  for (const http::header &h : rest) {
    ok = ok && encoder_.add(w, h);
  }
  RELOCO_ASSERT(ok, "http2: the headers are longer than they can be");
  const std::size_t size = w.position();
  detail::write_head(room, size, static_cast<std::uint8_t>(frame::headers),
                     static_cast<std::uint8_t>(detail::flag_whole | (end ? detail::flag_end : 0)), id);
  end_out_ = begin_out_ + before + head_size + size;
  return {};
}
RELOCO_API result<stream_id> session::request(const request_head &head, bool end) noexcept {
  if (failure_.has_value()) {
    return reloco::unexpected(*failure_);
  }
  if (!started_ || side_ != http2::side::client || leaving_ || they_leave_ || next_ours_ > 0x7FFFFFFFU) {
    return reloco::unexpected(error::invalid_state);
  }
  const bool connects = head.method == "CONNECT";
  if (!http::detail::is_token(head.method) || (!connects && (!detail::is_target(head.target) || head.scheme.empty())) ||
      (!head.authority.empty() && !detail::is_target(head.authority))) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (!may_open()) {
    request_needs_ = reserve;
    return reloco::unexpected(error::busy);
  }
  array<http::header, 4> first{};
  std::size_t n = 0;
  auto add = [&first, &n](string_view name, string_view value) noexcept {
    first[n] = http::header{name, value};
    ++n;
  };
  add(":method", head.method);
  if (!connects) {
    add(":scheme", head.scheme);
    add(":path", head.target);
  }
  if (!head.authority.empty()) {
    add(":authority", head.authority);
  }
  const stream_id id = next_ours_;
  RELOCO_RETURN_IF_ERROR(write_block(id, span<const http::header>(first).first(n), head.headers, end));
  next_ours_ += 2;
  (void)open_stream(id); // there is one free
  if (const auto s = find(id); s.has_value()) {
    s->head_sent = true;
    s->our_end = end;
    s->no_body = head.method == "HEAD";
  }
  return id;
}
RELOCO_API result<void> session::respond(stream_id id, unsigned status, span<const http::header> headers,
                                         bool end) noexcept {
  if (failure_.has_value()) {
    return reloco::unexpected(*failure_);
  }
  if (status < 100 || status > 999 || (status < 200 && end)) {
    return reloco::unexpected(error::invalid_argument);
  }
  const auto s = find(id);
  if (!s.has_value()) {
    return reloco::unexpected(error::not_found);
  }
  if (side_ != http2::side::server || s->head_sent) {
    return reloco::unexpected(error::invalid_state);
  }
  const array<char, 3> digits{{static_cast<char>('0' + status / 100U), static_cast<char>('0' + status / 10U % 10U),
                               static_cast<char>('0' + status % 10U)}};
  const array<http::header, 1> first{{{":status", string_view(digits.as_span())}}};
  RELOCO_RETURN_IF_ERROR(write_block(id, first.as_span(), headers, end));
  if (const auto again = find(id); again.has_value()) {
    again->head_sent = status >= 200;
    again->our_end = end;
  }
  close_if_done(id);
  return {};
}
RELOCO_API result<std::size_t> session::write(stream_id id, span<const std::byte> data, bool end) noexcept {
  if (failure_.has_value()) {
    return reloco::unexpected(*failure_);
  }
  const auto s = find(id);
  if (!s.has_value()) {
    return reloco::unexpected(error::not_found);
  }
  if (!s->head_sent || s->our_end) {
    return reloco::unexpected(error::invalid_state);
  }
  if (data.empty()) {
    s->our_end = end;
    s->end_due = end;
    settle();
    return std::size_t{0};
  }
  const std::int64_t window = std::max<std::int64_t>(std::min(s->window_out, window_out_), 0);
  const std::size_t room = free_out() > reserve + head_size ? free_out() - reserve - head_size : 0;
  const std::size_t wanted = std::min(data.size(), max_frame);
  std::size_t n = std::min({wanted, room, static_cast<std::size_t>(std::min<std::int64_t>(window, max_frame))});
  if (n < wanted && n == room && n < worth_it()) {
    n = 0; // rather a larger piece once there is room
  }
  const bool all = n == data.size();
  s->blocked = !all;
  if (n == 0) {
    return n;
  }
  s->window_out -= static_cast<std::int64_t>(n);
  window_out_ -= static_cast<std::int64_t>(n);
  s->our_end = all && end;
  put(frame::data, all && end ? detail::flag_end : std::uint8_t{0}, id, data.first(n));
  close_if_done(id);
  return n;
}
RELOCO_API result<void> session::finish(stream_id id, span<const http::header> trailers) noexcept {
  if (failure_.has_value()) {
    return reloco::unexpected(*failure_);
  }
  const auto s = find(id);
  if (!s.has_value()) {
    return reloco::unexpected(error::not_found);
  }
  if (!s->head_sent || s->our_end) {
    return reloco::unexpected(error::invalid_state);
  }
  if (trailers.empty()) {
    RELOCO_RETURN_IF_ERROR(write(id, {}, true));
    return {};
  }
  RELOCO_RETURN_IF_ERROR(write_block(id, {}, trailers, true));
  if (const auto again = find(id); again.has_value()) {
    again->our_end = true;
  }
  close_if_done(id);
  return {};
}

// What is received.

RELOCO_API span<std::byte> session::receive_room() noexcept {
  if (begin_in_ != block_) {
    for (std::size_t i = begin_in_; i < end_in_; ++i) {
      room_.in[block_ + i - begin_in_] = room_.in[i];
    }
    end_in_ -= begin_in_ - block_;
    begin_in_ = block_;
  }
  return room_.in.subspan(end_in_);
}
RELOCO_API void session::received(std::size_t count) noexcept {
  RELOCO_ASSERT(count <= room_.in.size() - end_in_, "http2: received more than there was room for");
  end_in_ += count;
}

RELOCO_API optional<stream_id> session::take_writable() noexcept {
  if (failure_.has_value()) {
    return nullopt;
  }
  if (request_needs_ != 0 && free_out() >= request_needs_ && may_open()) {
    request_needs_ = 0;
    return stream_id{0};
  }
  for (detail::stream &s : room_.streams) {
    if (s.id != 0 && s.needs != 0 && !s.reset_due && free_out() >= s.needs) {
      s.needs = 0;
      return s.id;
    }
  }
  const std::size_t enough = reserve + head_size + worth_it();
  if (window_out_ <= 0 || free_out() < enough) {
    return nullopt;
  }
  for (std::size_t n = 0; n < room_.streams.size(); ++n) {
    turn_ = turn_ + 1U < room_.streams.size() ? turn_ + 1U : 0;
    detail::stream &s = room_.streams[turn_];
    if (s.id != 0 && s.blocked && !s.reset_due && s.window_out > 0) {
      s.blocked = false;
      return s.id;
    }
  }
  return nullopt;
}
RELOCO_API bool session::find_event(event &e) noexcept {
  for (detail::stream &s : room_.streams) {
    if (s.id != 0 && s.refused && !s.reset_due) {
      e.kind = event_kind::reset;
      e.stream = s.id;
      e.why = reason::refused;
      e.end = true;
      s = detail::stream();
      return true;
    }
  }
  if (const auto id = take_writable(); id.has_value()) {
    e.kind = event_kind::writable;
    e.stream = *id;
    return true;
  }
  return false;
}

RELOCO_API result<event> session::next() noexcept {
  if (failure_.has_value()) {
    return reloco::unexpected(*failure_);
  }
  if (!started_) {
    return reloco::unexpected(error::invalid_state);
  }
  needs_input_ = false;
  for (;;) {
    settle();
    if (event e; find_event(e)) { // each time, as a frame may have opened a window
      return e;
    }
    if (free_out() < reserve) {
      return event(); // what comes may need an answer
    }
    skip_ = false;
    const result<event> e = take();
    if (!e || !skip_) {
      needs_input_ = e && e->kind == event_kind::none;
      return e;
    }
  }
}

RELOCO_API result<event> session::take() noexcept {
  const std::size_t have = end_in_ - begin_in_;
  if (!preface_) {
    const std::size_t n = std::min(have, detail::preface.size());
    if (string_view::from_bytes(room_.in.subspan(begin_in_, n)) != detail::preface.substr(0, n)) {
      return reloco::unexpected(fail(reason::protocol, error::bad_message));
    }
    if (n < detail::preface.size()) {
      return event();
    }
    preface_ = true;
    skip_ = true;
    begin_in_ += n;
    return event();
  }
  if (data_stream_ != 0) {
    return take_data();
  }
  if (have < head_size) {
    return event();
  }
  byte_reader in(room_.in.subspan(begin_in_, have));
  const auto high = in.try_read_u8();
  const auto low = in.try_read_be<std::uint16_t>();
  const auto kind = in.try_read_u8();
  const auto flags = in.try_read_u8();
  const auto stream = in.try_read_be<std::uint32_t>();
  if (!high || !low || !kind || !flags || !stream) {
    return event();
  }
  const std::size_t size = std::size_t{*high} << 16U | *low;
  const stream_id id = *stream & 0x7FFFFFFFU;
  const auto type = static_cast<frame>(*kind);
  if (size > max_frame) {
    return reloco::unexpected(fail(reason::frame_size, error::bad_message));
  }
  if ((block_stream_ != 0) != (type == frame::more_headers) || (block_stream_ != 0 && block_stream_ != id) ||
      (!settled_ && type != frame::settings)) {
    return reloco::unexpected(fail(reason::protocol, error::bad_message));
  }
  const bool padded = (type == frame::data || type == frame::headers) && (*flags & detail::flag_padded) != 0;
  if (type == frame::data) {
    if (id == 0 || (padded && size == 0)) {
      return reloco::unexpected(fail(reason::protocol, error::bad_message));
    }
    std::size_t padding = 0;
    if (padded) {
      const auto n = in.try_read_u8();
      if (!n) {
        return event();
      }
      padding = std::size_t{*n} + 1U;
      if (padding > size) {
        return reloco::unexpected(fail(reason::protocol, error::bad_message));
      }
    }
    begin_in_ += head_size + (padded ? 1U : 0U);
    data_stream_ = id;
    data_ends_ = (*flags & detail::flag_end) != 0;
    data_left_ = size - padding;
    padding_left_ = padding - (padded ? 1U : 0U);
    used_ += padded ? 1U : 0U;
    window_in_ -= static_cast<std::int64_t>(size);
    if (window_in_ < 0) {
      return reloco::unexpected(fail(reason::flow_control, error::bad_message));
    }
    const auto s = find(id);
    if (!s.has_value()) {
      const bool theirs = (id % 2U == 1U) == (side_ == http2::side::server);
      if (theirs ? id > last_theirs_ : id >= next_ours_) {
        return reloco::unexpected(fail(reason::protocol, error::bad_message));
      }
      return take_data(); // of one that was given up
    }
    s->window_in -= static_cast<std::int64_t>(size);
    s->used += padded ? 1U : 0U;
    if (s->window_in < 0) {
      return reloco::unexpected(fail(reason::flow_control, error::bad_message));
    }
    if (s->their_end || !s->head_came) {
      return malformed(id, true);
    }
    if (size == 0 && !data_ends_) {
      RELOCO_RETURN_IF_ERROR(offend());
    }
    return take_data();
  }
  if (head_size + size > room_.in.size() - block_) {
    return reloco::unexpected(fail(reason::calm, error::message_too_large));
  }
  if (have < head_size + size) {
    return event();
  }
  begin_in_ += head_size + size;
  RELOCO_ASSIGN_OR_RETURN(span<const std::byte> payload, in.try_read_bytes(size));
  if (type != frame::headers && type != frame::more_headers) {
    return take_control(type, *flags, id, payload);
  }
  if (type == frame::headers) {
    byte_reader head(payload);
    std::size_t padding = 0;
    if (padded) {
      const auto n = head.try_read_u8();
      padding = n ? std::size_t{*n} : size;
    }
    const bool ok = (*flags & detail::flag_priority) == 0 || head.try_skip(5).has_value();
    if (!ok || id == 0 || padding > head.remaining() || (padded && size == 0)) {
      return reloco::unexpected(fail(reason::protocol, error::bad_message));
    }
    payload = head.remaining_bytes().first(head.remaining() - padding);
    block_ = 0;
    block_stream_ = id;
    block_ends_ = (*flags & detail::flag_end) != 0;
  } else if (size == 0) {
    RELOCO_RETURN_IF_ERROR(offend());
  }
  // The pieces are put together at the beginning of the room; they only ever move towards it.
  for (std::size_t i = 0; i < payload.size(); ++i) {
    room_.in[block_ + i] = payload[i];
  }
  block_ += payload.size();
  if ((*flags & detail::flag_whole) != 0) {
    return take_block();
  }
  skip_ = true;
  return event();
}

RELOCO_API result<event> session::malformed(stream_id id, bool is_known) noexcept {
  const reason why = reason::protocol;
  RELOCO_RETURN_IF_ERROR(offend());
  if (!is_known) {
    skip_ = true;
    if (free_out() >= head_size + 4) {
      put_number(frame::reset, id, static_cast<std::uint32_t>(why));
    }
    return event();
  }
  reset(id, why);
  event e;
  e.kind = event_kind::reset;
  e.stream = id;
  e.why = why;
  e.end = true;
  return e;
}

RELOCO_API result<event> session::take_data() noexcept {
  const std::size_t have = end_in_ - begin_in_;
  const stream_id id = data_stream_;
  const std::size_t n = std::min(have, data_left_);
  const std::size_t padding = std::min(have - n, padding_left_);
  if (n + padding == 0 && data_left_ + padding_left_ != 0) {
    return event();
  }
  const span<const std::byte> data = room_.in.subspan(begin_in_, n);
  begin_in_ += n + padding;
  data_left_ -= n;
  padding_left_ -= padding;
  used_ += static_cast<std::uint32_t>(n + padding);
  const bool whole = data_left_ + padding_left_ == 0;
  if (whole) {
    data_stream_ = 0;
  }
  const auto s = find(id);
  if (!s.has_value()) {
    skip_ = true;
    return event();
  }
  const bool end = whole && data_ends_;
  s->used += static_cast<std::uint32_t>(n + padding);
  const auto size = static_cast<std::int64_t>(n);
  if (s->body_left >= 0) {
    if (size > s->body_left || (end && size != s->body_left)) {
      return malformed(id, true); // another size than was said
    }
    s->body_left -= size;
  }
  if (n == 0 && !end) {
    skip_ = true;
    return event();
  }
  s->their_end = end;
  close_if_done(id);
  event e;
  e.kind = event_kind::data;
  e.stream = id;
  e.data = data;
  e.end = end;
  return e;
}

RELOCO_API result<event> session::take_block() noexcept {
  const stream_id id = block_stream_;
  const std::size_t size = block_;
  block_ = 0;
  block_stream_ = 0;
  const auto all = decoder_.decode(room_.in.first(size), room_.text, room_.headers);
  if (!all) {
    const bool large = all.error() == error::capacity_exceeded;
    return reloco::unexpected(
        fail(large ? reason::calm : reason::compression, large ? error::message_too_large : error::bad_message));
  }
  return take_message(id, block_ends_, *all);
}
RELOCO_API result<event> session::take_message(stream_id id, bool ends, http::header_list all) noexcept {
  const bool server = side_ == http2::side::server;
  bool is_known = find(id).has_value();
  if (!is_known) {
    if ((id % 2U == 0) || (!server && id >= next_ours_)) {
      return reloco::unexpected(fail(reason::protocol, error::bad_message));
    }
    if (!server || id <= last_theirs_ || leaving_) {
      skip_ = true; // of one that was given up, or that came too late
      return event();
    }
    last_theirs_ = id;
  }
  event e;
  e.stream = id;
  e.end = ends;
  const bool trailers = is_known && find(id)->head_came;
  e.kind = trailers ? event_kind::trailers : server ? event_kind::request : event_kind::response;
  std::size_t pseudo = 0;
  while (pseudo < all.size() && all.all()[pseudo].name.starts_with(":")) {
    ++pseudo;
  }
  const span<const http::header> rest = all.all().subspan(pseudo);
  e.headers = http::header_list(rest);
  bool ok = detail::all_allowed(rest);
  ok = ok && (trailers ? pseudo == 0 && ends : detail::read_pseudo(all.all().first(pseudo), e));
  const optional<std::int64_t> length = trailers ? optional<std::int64_t>(-1) : detail::read_length(e.headers);
  if (!ok || !length.has_value() || (e.kind == event_kind::response && e.status < 200 && ends)) {
    return malformed(id, is_known);
  }
  if (!is_known && !open_stream(id)) {
    RELOCO_RETURN_IF_ERROR(offend());
    put_number(frame::reset, id, static_cast<std::uint32_t>(reason::refused));
    skip_ = true;
    return event();
  }
  is_known = true;
  if (const auto s = find(id); s.has_value()) {
    const bool empty = s->no_body || e.status == 204 || e.status == 304;
    if (!trailers) {
      s->body_left = empty ? 0 : *length;
      s->head_came = e.kind == event_kind::request || e.status >= 200;
    }
    if (ends && s->body_left > 0) {
      return malformed(id, e.kind != event_kind::request);
    }
    s->their_end = ends;
  }
  close_if_done(id);
  return e;
}

RELOCO_API result<event> session::take_control(frame type, std::uint8_t flags, stream_id id,
                                               span<const std::byte> payload) noexcept {
  byte_reader in(payload);
  const bool ack = (flags & detail::flag_end) != 0;
  const bool of_stream = type == frame::reset || type == frame::priority;
  const bool of_all = type == frame::settings || type == frame::ping || type == frame::go_away;
  if (type == frame::push || (of_stream && id == 0) || (of_all && id != 0)) {
    return reloco::unexpected(fail(reason::protocol, error::bad_message));
  }
  bool ok = true;
  event e;
  switch (type) {
  case frame::priority:
    ok = payload.size() == 5;
    break;
  case frame::window: {
    const auto more = in.try_read_be<std::uint32_t>();
    ok = payload.size() == 4;
    if (ok && more) {
      RELOCO_RETURN_IF_ERROR(take_window(id, *more & 0x7FFFFFFFU));
    }
    break;
  }
  case frame::ping:
    ok = payload.size() == 8;
    if (ok && !ack) {
      array<std::byte, 8> same{};
      same.as_span().copy_from(payload);
      put(frame::ping, detail::flag_end, 0, same.as_span());
    }
    break;
  case frame::settings:
    ok = ack ? payload.empty() : payload.size() % 6U == 0;
    if (ok && !ack) {
      if (!settled_) {
        settled_ = true;
        their_streams_ = UINT32_MAX; // unless it says otherwise
      }
      RELOCO_RETURN_IF_ERROR(take_settings(payload));
      put(frame::settings, detail::flag_end, 0, {});
    } else if (!settled_) {
      return reloco::unexpected(fail(reason::protocol, error::bad_message));
    }
    break;
  case frame::reset: {
    const auto why = in.try_read_be<std::uint32_t>();
    ok = payload.size() == 4;
    if (!ok || !why) {
      break;
    }
    const bool theirs = (id % 2U == 1U) == (side_ == http2::side::server);
    if (theirs ? id > last_theirs_ : id >= next_ours_) {
      return reloco::unexpected(fail(reason::protocol, error::bad_message));
    }
    const auto s = find(id);
    if (!s.has_value()) {
      break;
    }
    const bool early = !s->our_end;
    *s = detail::stream();
    if (early && side_ == http2::side::server) {
      RELOCO_RETURN_IF_ERROR(offend());
    }
    e.kind = event_kind::reset;
    e.stream = id;
    e.why = static_cast<reason>(*why);
    e.end = true;
    return e;
  }
  case frame::go_away: {
    const auto last = in.try_read_be<std::uint32_t>();
    const auto why = in.try_read_be<std::uint32_t>();
    ok = last && why;
    if (!ok) {
      break;
    }
    they_leave_ = true;
    for (detail::stream &s : room_.streams) {
      s.refused = s.refused || (side_ == http2::side::client && s.id > (*last & 0x7FFFFFFFU));
    }
    e.kind = event_kind::going_away;
    e.why = static_cast<reason>(*why);
    return e;
  }
  default: // of a later version
    break;
  }
  if (!ok) {
    return reloco::unexpected(fail(reason::frame_size, error::bad_message));
  }
  skip_ = true;
  return e;
}
RELOCO_API result<void> session::take_window(stream_id id, std::uint32_t more) noexcept {
  if (id == 0) {
    window_out_ += more;
    if (more == 0 || window_out_ > max_window) {
      return reloco::unexpected(fail(more == 0 ? reason::protocol : reason::flow_control, error::bad_message));
    }
    return {};
  }
  const bool theirs = (id % 2U == 1U) == (side_ == http2::side::server);
  if (theirs ? id > last_theirs_ : id >= next_ours_) {
    return reloco::unexpected(fail(reason::protocol, error::bad_message));
  }
  if (const auto s = find(id); s.has_value()) {
    s->window_out += more;
    if (more == 0 || s->window_out > max_window) {
      return reloco::unexpected(fail(more == 0 ? reason::protocol : reason::flow_control, error::bad_message));
    }
  }
  return {};
}
RELOCO_API result<void> session::take_settings(span<const std::byte> payload) noexcept {
  byte_reader in(payload);
  while (!in.at_end()) {
    RELOCO_ASSIGN_OR_RETURN(const std::uint16_t what, in.try_read_be<std::uint16_t>());
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t v, in.try_read_be<std::uint32_t>());
    reason why = reason::none;
    switch (what) {
    case 1:
      encoder_.set_limit(v);
      break;
    case 2:
      why = v > 1 || (v == 1 && side_ == http2::side::client) ? reason::protocol : reason::none;
      break;
    case 3:
      their_streams_ = v;
      break;
    case 4: {
      const std::int64_t more = std::int64_t{v} - std::int64_t{their_window_};
      why = v > max_window ? reason::flow_control : reason::none;
      for (detail::stream &s : room_.streams) {
        s.window_out += s.id != 0 ? more : 0;
        why = s.window_out > max_window ? reason::flow_control : why;
      }
      their_window_ = v;
      break;
    }
    case 5:
      why = v < max_frame || v > 0xFFFFFFU ? reason::protocol : reason::none;
      break; // 16 KiB in one frame are enough
    default:
      break;
    }
    if (why != reason::none) {
      return reloco::unexpected(fail(why, error::bad_message));
    }
  }
  return {};
}

} // namespace http2
