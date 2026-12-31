// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http3.hpp
 * @brief HTTP/3 (RFC 9114), for servers and clients: requests on a connection of QUIC (`quic.hpp`) that do not wait for
 * one another, even if something is lost. Without I/O or allocation.
 *
 * @code
 * quic::storage<16> streams;                                     // 12 requests at once, and 4 streams of HTTP/3's own
 * quic::connection c(quic::side::server, tls, streams.rooms(), http3::for_server(12), seed);    // with ALPN "h3"
 * http3::storage<16> memory;
 * http3::session server(c, memory.rooms());
 * for (;;) {
 *   while (std::size_t n = server.quic().poll(out, now())) send(out.first(n));
 *   ... wait for a datagram, until server.quic().wake_at() ...
 *   ok = server.quic().handle(datagram, now());
 *   for (;;) {
 *     auto e = server.next(now());                               // result<http3::event>
 *     if (!e || e->kind == http3::event_kind::none) break;       // after an error `poll` tells the other side why
 *     switch (e->kind) {
 *     case http3::event_kind::request:                           // e->method, target, authority, headers
 *       ok = server.respond(e->stream, 200, headers, false);
 *       n = server.write(e->stream, text, true);                 // result<size_t>: go on at `writable`
 *       break;
 *     case http3::event_kind::data: ... e->data ... break;       // and e->end
 *     case http3::event_kind::closed: return;
 *     ...
 *     }
 *   }
 * }
 * @endcode
 *
 * A client calls `request` instead, any time, and gets `response`, `data` and so on for that stream.
 *
 * - The session takes the events and the streams of the connection for itself: call only `poll`, `handle`, `wake_at`
 *   and `close` of `quic()`, and what tells its state.
 * - An event is good until the next call of `next`, or of `quic().handle`. What it has as `data` counts as taken then.
 * - `write` takes what there is room for. If that is not all there is an event `writable` for that stream later.
 *   Everything ends with `end`: of `respond`, `request`, `write` or `finish`.
 * - With `pause` a stream gets no more than the window of the connection until `resume`, while the others go on.
 * - The headers of a message may have half that window, and have to fit into `rooms::text`. The other side is told so.
 * - Names of headers are in small letters, and those that are about a connection are not allowed: `invalid_argument`.
 *   What is wrong in what others send ends that request, or the connection.
 * - Who opens requests and takes them back all the time is thrown out: `security_violation`.
 *
 * - What is more urgent is sent first (RFC 9218), if a client says so with `request_head::priority` or `prioritize`. Of
 *   what is as urgent, and that is all if nobody says anything, one goes after the other in the order of the requests.
 *
 * With memory for it, as `http3::storage<16, 8192, 4096>`, headers that were sent before are remembered and sent as a
 * number, in both directions. That needs two more streams; no request waits for that of this side.
 *
 * - A server may send what was not asked for yet, with `push`, if the client has allowed that: `allow_pushes`. Browsers
 * do not any more; it is of use between programs that know each other.
 */

#include "array.hpp"
#include "byte_cursor.hpp"
#include "detail/http_message.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hpack.hpp"
#include "http.hpp"
#include "http_priority.hpp"
#include "instant.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "qpack.hpp"
#include "quic.hpp"
#include "saturating.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::http3 {

using stream_id = quic::stream_id;

/** @brief Why a request or a connection ends (RFC 9114, 8.1, and RFC 9204, 6). */
enum class reason : std::uint64_t {
  none = 0x100,
  protocol = 0x101,
  internal = 0x102,
  stream_creation = 0x103,
  closed_critical_stream = 0x104,
  frame_unexpected = 0x105,
  frame = 0x106,
  excessive_load = 0x107,
  id = 0x108,
  settings = 0x109,
  missing_settings = 0x10A,
  rejected = 0x10B, ///< Nothing was done: the request can be sent again.
  cancelled = 0x10C,
  incomplete = 0x10D,
  message = 0x10E,
  connect = 0x10F,
  version_fallback = 0x110,
  headers = 0x200, ///< They cannot be decoded.
  encoder_stream = 0x201,
  decoder_stream = 0x202,
};

/** @brief The settings of a server's connection that takes @p requests at once: it has 4 streams more than that. */
[[nodiscard]] constexpr quic::settings for_server(std::uint16_t requests) noexcept {
  quic::settings s;
  s.their_streams = requests;
  s.their_one_way = 3;
  return s;
}
/** @brief Of a client's, which allows so many pushes at once; what the connection has more than 4 streams and those, or
 * 6 with a table, is for requests. */
[[nodiscard]] constexpr quic::settings for_client(std::uint16_t pushes = 0) noexcept {
  quic::settings s = for_server(0);
  s.their_one_way = static_cast<std::uint16_t>(s.their_one_way + pushes);
  return s;
}

enum class event_kind : std::uint8_t {
  none,        ///< Nothing until something comes.
  request,     ///< Of a client: `method`, `target`, `authority`, `scheme` and `headers`.
  response,    ///< `status` and `headers`. One below 200 is followed by another.
  promise,     ///< On the stream of a request: another one that the server answers by itself, as `push`, with its head.
  data,        ///< `data`; it may be empty at the end.
  trailers,    ///< `headers` after the data; always the end.
  reset,       ///< The other side has given up this request, or it was wrong; `why`.
  writable,    ///< `write` on this stream may go on, or what was `busy`.
  may_request, ///< `request`, which was `busy`, may go on.
  going_away,  ///< The other side takes no new requests; what it has begun goes on.
  closed,      ///< The connection has ended; `code`, and whether it was one of HTTP/3 or of QUIC.
};
struct RELOCO_POINTER event {
  event_kind kind{event_kind::none};
  stream_id stream{0};
  bool end{false}; ///< Nothing more comes on this stream.
  unsigned status{0};
  reason why{reason::none};
  std::uint64_t code{0};
  bool by_quic{false};
  optional<std::uint64_t> push{}; ///< The number of a push, with all events about it. A `reset` may have no stream.
  string_view method{};
  string_view target{};
  string_view authority{};
  string_view scheme{};
  http::header_list headers{};
  http::priority priority{}; ///< What a client said of its `request`.
  span<const std::byte> data{};
};

struct RELOCO_POINTER request_head {
  string_view method{"GET"};
  string_view target{"/"};
  string_view authority{};
  string_view scheme{"https"};
  span<const http::header> headers{};
  optional<http::priority> priority{}; ///< Adds that header.
};

namespace detail {

enum class role : std::uint8_t { free, request, pushed, unknown, pushing, control, encoder, decoder, ignored };

/** @brief What is known of a stream. */
struct stream {
  stream_id id{0};
  role is{role::free};
  std::uint64_t left{0}; // of the frame that is being read
  bool skips{false};     // that one is of no interest
  std::int64_t body_left{-1};
  bool look{false}; // there may be something to read
  bool paused{false};
  bool all_came{false}; // and was taken: nothing is left of it in the connection

  bool writable{false};
  bool told{false};      // the program knows this request
  bool head_came{false}; // the last one: no more of a status below 200
  bool trailers_came{false};
  bool their_end{false};
  bool head_sent{false};
  bool our_end{false};
  bool unwanted{false};  // the other side does not want what this one sends
  bool no_body{false};   // a response to HEAD
  bool reordered{false}; // what is urgent was said again
  bool blocked{false};   // its headers need more of the table, or nothing was promised yet
  optional<std::uint64_t> push{};
};

} // namespace detail

/** @brief The memory of a session, besides that of its connection. */
struct RELOCO_POINTER rooms {
  span<std::byte> out{};          ///< For the headers of one message to be sent, encoded, and 16 bytes.
  span<char> text{};              ///< Of the headers of one message that came.
  span<http::header> headers{};   ///< As many as one message may have, and 4.
  span<detail::stream> streams{}; ///< As many as the connection has.
  // None, or all of these: for headers that are remembered.
  span<std::byte> their_table{};   ///< What the other side may use, no more than `text`.
  span<std::byte> own_table{};     ///< What this side uses at most.
  span<qpack::section> sections{}; ///< For messages of this side on their way that use it.
  span<std::byte> lines{};         ///< For what one message adds to it: 1 KiB is good.
};
/** @brief Memory that is good for most, for a connection with @p Streams streams; with @p Table bytes, no more than @p
 * Size, for headers that each side remembers. */
template <std::size_t Streams, std::size_t Size = 8 * 1024, std::size_t Table = 0> class storage {
  static_assert(Table <= Size && Table < 65536,
                "http3: a table has less than 64 KiB, and no more than there is for text");

public:
  [[nodiscard]] http3::rooms rooms() noexcept RELOCO_LIFETIMEBOUND {
    return {out_.as_span(),         text_.as_span(),      headers_.as_span(),  streams_.as_span(),
            their_table_.as_span(), own_table_.as_span(), sections_.as_span(), lines_.as_span()};
  }

private:
  array<std::byte, Size + 16> out_{};
  array<char, Size> text_{};
  array<http::header, 100> headers_{};
  array<detail::stream, Streams> streams_{};
  array<std::byte, Table> their_table_{};
  array<std::byte, Table> own_table_{};
  array<qpack::section, Table == 0 ? 0 : 2 * Streams> sections_{};
  array<std::byte, Table == 0 ? 0 : 1024> lines_{};
};

/** @brief HTTP/3 on a connection; see the top of the file. @p Quic is a `quic::connection`. */
template <typename Quic> class RELOCO_POINTER session {
public:
  session(Quic &connection RELOCO_LIFETIMEBOUND, http3::rooms memory RELOCO_LIFETIMEBOUND) noexcept
      : quic_(connection), room_(memory), server_(connection.side() == quic::side::server),
        in_(memory.their_table.first(memory.their_table.size() < memory.text.size() ? memory.their_table.size()
                                                                                    : memory.text.size())),
        out_(memory.own_table, memory.sections) {
    const std::size_t most = quic_.window() / 2U - frame_head;
    limit_ = most < room_.text.size() ? most : room_.text.size();
  }
  session(const session &) = delete;
  session &operator=(const session &) = delete;
  ~session() = default;

  /** @brief The connection: for `poll`, `handle`, `wake_at` and `close`. */
  [[nodiscard]] Quic &quic() noexcept RELOCO_LIFETIMEBOUND { return quic_; }

  /**
   * @brief What has happened. After an error nothing goes on, but `quic().poll` tells the other side; it is one of
   * `bad_message` (that is no HTTP/3, or against its rules), `message_too_large` and `security_violation`.
   */
  [[nodiscard]] result<event> next(instant now) noexcept RELOCO_LIFETIMEBOUND {
    take_back();
    gather();
    if (!failure_ && !closed_) {
      begin();
      do {
        again_ = false;
        for (std::size_t i = 0; i < room_.streams.size() && !failure_; ++i) { // each has its turn
          const std::size_t slot = (turn_ + i) % room_.streams.size();
          event e = visit(slot);
          if (e.kind != event_kind::none) {
            turn_ = slot + (e.kind == event_kind::data ? 1U : 0U);
            return e;
          }
        }
      } while (again_ && !failure_);
      begin(); // there may be room for more pushes
    }
    if (failure_) {
      if (!failure_told_) {
        failure_told_ = true;
        quic_.close(static_cast<std::uint64_t>(why_), now);
      }
      return reloco::unexpected(*failure_);
    }
    return about_all();
  }

  /** @brief A client's request; with @p end it has no body. `busy` before the connection is ready, and if as many are
   * open as both sides allow: then an event `may_request` comes; `invalid_state` once one of both goes away. */
  [[nodiscard]] result<stream_id> request(const request_head &head, bool end) noexcept {
    if (failure_ || closed_ || server_ || leaving_ || leaves_at_) {
      return reloco::unexpected(error::invalid_state);
    }
    const http::priority_text urgency(head.priority.value_or(http::priority()));
    array<http::header, 5> first{};
    RELOCO_ASSIGN_OR_RETURN(const std::size_t n, write_pseudo(head, urgency.view(), first.as_span()));
    const optional<std::size_t> slot = free_slot();
    if (!control_ || !slot || !quic_.may_open(quic::direction::both)) {
      request_waits_ = true;
      return reloco::unexpected(error::busy);
    }
    RELOCO_ASSIGN_OR_RETURN(const span<const std::byte> what,
                            encode(first.as_span().first(n), head.headers)); // before a stream is used up
    RELOCO_ASSIGN_OR_RETURN(const stream_id id, quic_.open(quic::direction::both));
    (void)quic_.write(id, what, end); // the stream is new, and has room for all that `encode` makes
    order(id, head.priority.value_or(http::priority()));
    out_.sent(id, encoded_);
    detail::stream &s = room_.streams[*slot];
    s = detail::stream();
    s.id = id;
    s.is = detail::role::request;
    s.told = true;
    s.head_sent = true;
    s.our_end = end;
    s.no_body = head.method == "HEAD";
    return id;
  }
  /**
   * @brief A server's promise to answer something that the client has not asked for, but will want because of @p
   * request, whose answer has not ended yet: the stream for `respond` and so on. Best before what makes the client want
   * it. `unsupported_operation` if the client has allowed none so far, `busy` if there is no room for one now.
   */
  [[nodiscard]] result<stream_id> push(stream_id request, const request_head &head) noexcept {
    if (failure_ || closed_ || !server_ || leaves_at_) {
      return reloco::unexpected(error::invalid_state);
    }
    if (!push_limit_) {
      return reloco::unexpected(error::unsupported_operation);
    }
    if ((head.method != "GET" && head.method != "HEAD") || head.authority.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    const http::priority_text urgency(head.priority.value_or(http::priority()));
    array<http::header, 5> first{};
    RELOCO_ASSIGN_OR_RETURN(const std::size_t n, write_pseudo(head, urgency.view(), first.as_span()));
    RELOCO_RETURN_IF_ERROR(sending(request));
    const optional<std::size_t> slot = free_slot();
    if (next_push_ > *push_limit_ || !slot || !quic_.may_open(quic::direction::send_only)) {
      return reloco::unexpected(error::busy);
    }
    RELOCO_ASSIGN_OR_RETURN(const span<const std::byte> what,
                            encode(first.as_span().first(n), head.headers, next_push_));
    if (quic_.room(request, what.size()) < what.size()) {
      return reloco::unexpected(error::busy);
    }
    RELOCO_ASSIGN_OR_RETURN(const stream_id id, quic_.open(quic::direction::send_only));
    (void)quic_.write(request, what, false);
    out_.sent(request, encoded_);
    array<std::byte, 9> begin{};
    quic::writer w(begin.as_span());
    w.varint(1);
    w.varint(next_push_);
    const std::size_t size = w.size();
    (void)quic_.write(id, begin.as_span().first(size), false);
    detail::stream &s = room_.streams[*slot];
    s = detail::stream();
    s.id = id;
    s.is = detail::role::pushed;
    s.push = next_push_;
    s.told = true;
    s.their_end = true;
    ++next_push_;
    order(id, head.priority.value_or(http::priority()));
    return id;
  }
  /** @brief A client lets the server push, up to @p at_once answers at the same time, 16 at most. Once, at the
   * beginning; see also `for_client`. */
  void allow_pushes(std::size_t at_once) noexcept {
    if (!server_ && push_room_ == 0) {
      push_room_ = at_once < promises_.size() ? at_once : promises_.size();
      limit_due_ = push_room_ != 0;
    }
  }
  /** @brief A client does not want what was promised. Nothing more comes of it. `busy` if there is no room to say so.
   */
  [[nodiscard]] result<void> refuse_push(std::uint64_t push) noexcept {
    const auto at = promise_of(push);
    if (server_ || !at || !promises_[*at].promised || promises_[*at].over) {
      return reloco::unexpected(error::not_found);
    }
    if (const auto slot = find_push(push)) {
      give_up(*slot, reason::cancelled);
      return {};
    }
    RELOCO_RETURN_IF_ERROR(tell(frame::cancel_push, push));
    promises_[*at].over = true; // if its stream is on its way, that is given up when it comes
    allow_more();
    return {};
  }
  /** @brief A server's answer; with @p end it has no body. One with a status below 200 is followed by another. `busy`
   * if what was written before has to be sent first, and `writable` tells when; `not_found` if the client has given up.
   */
  [[nodiscard]] result<void> respond(stream_id id, unsigned status, span<const http::header> headers,
                                     bool end) noexcept {
    if (status < 100 || status > 999 || (status < 200 && end)) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_ASSIGN_OR_RETURN(const std::size_t slot, sending(id));
    if (!server_ || room_.streams[slot].head_sent) {
      return reloco::unexpected(error::invalid_state);
    }
    const array<char, 3> digits{{static_cast<char>('0' + status / 100U), static_cast<char>('0' + status / 10U % 10U),
                                 static_cast<char>('0' + status % 10U)}};
    const array<http::header, 1> first{{{":status", string_view(digits.as_span())}}};
    RELOCO_RETURN_IF_ERROR(send_headers(slot, first.as_span(), headers, end));
    room_.streams[slot].head_sent = status >= 200;
    free_if_done(slot);
    return {};
  }
  /** @brief Sends a part of the body: how much of it. If it was all, and @p end, that was the last. `broken_pipe` if
   * the other side does not want it. */
  [[nodiscard]] result<std::size_t> write(stream_id id, span<const std::byte> data, bool end) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::size_t slot, sending(id));
    if (!room_.streams[slot].head_sent) {
      return reloco::unexpected(error::invalid_state);
    }
    std::size_t n = 0;
    if (!data.empty()) {
      // Not in small pieces: rather once there is more room.
      const std::size_t wanted = saturating_sum(data.size(), frame_head);
      const std::size_t enough = quic_.window() / 4U < 1024 ? quic_.window() / 4U : 1024U;
      const std::size_t room = quic_.room(id, wanted < enough ? wanted : enough);
      if (room < wanted && room < enough) {
        return std::size_t{0};
      }
      n = data.size() < room - frame_head ? data.size() : room - frame_head;
      array<std::byte, frame_head> head{};
      quic::writer w(head.as_span());
      w.varint(static_cast<std::uint64_t>(frame::data));
      w.varint(n);
      const std::size_t size = w.size();
      (void)quic_.write(id, head.as_span().first(size), false);
    }
    const bool last = end && n == data.size();
    (void)quic_.write(id, data.first(n), last);
    if (n < data.size()) {
      (void)quic_.room(id, quic_.window() / 4U < 1024 ? quic_.window() / 4U : 1024U); // tells when to go on
    }
    room_.streams[slot].our_end = last;
    free_if_done(slot);
    return n;
  }
  /** @brief Ends the body with these headers. */
  [[nodiscard]] result<void> finish(stream_id id, span<const http::header> trailers) noexcept {
    if (trailers.empty()) {
      RELOCO_RETURN_IF_ERROR(write(id, {}, true));
      return {};
    }
    RELOCO_ASSIGN_OR_RETURN(const std::size_t slot, sending(id));
    if (!room_.streams[slot].head_sent) {
      return reloco::unexpected(error::invalid_state);
    }
    RELOCO_RETURN_IF_ERROR(send_headers(slot, {}, trailers, true));
    free_if_done(slot);
    return {};
  }
  /** @brief Gives up a request. Nothing more comes of it. */
  void reset(stream_id id, reason why = reason::cancelled) noexcept {
    if (const auto slot = find(id); slot && is_message(room_.streams[*slot].is)) {
      give_up(*slot, why);
    }
  }

  /** @brief Changes how urgent a request is. A client tells the server so: `busy` if there is no room for that now. A
   * server may know better than the client, and changes only what it sends itself. */
  [[nodiscard]] result<void> prioritize(stream_id id, http::priority p) noexcept {
    const auto slot = find(id);
    if (!slot || !is_message(room_.streams[*slot].is)) {
      return reloco::unexpected(error::not_found);
    }
    if (!server_) {
      const optional<std::uint64_t> push = room_.streams[*slot].push;
      const std::uint64_t number = push.value_or(stream_id{id});
      const http::priority_text text(p);
      array<std::byte, 24> what{};
      quic::writer w(what.as_span());
      w.varint(static_cast<std::uint64_t>(push ? frame::priority_of_push : frame::priority_of_request));
      w.varint(saturating_sum(quic::varint_size(number), text.view().size()));
      w.varint(number);
      w.raw(text.view().as_bytes());
      if (!control_ || quic_.room(*control_) < w.size()) {
        return reloco::unexpected(error::busy);
      }
      const std::size_t size = w.size();
      (void)quic_.write(*control_, what.as_span().first(size), false);
    }
    room_.streams[*slot].reordered = true;
    order(id, p);
    return {};
  }

  /** @brief Leaves what comes on a stream where it is until `resume`; the other side stops once there is no room. */
  void pause(stream_id id) noexcept {
    if (const auto slot = find(id)) {
      room_.streams[*slot].paused = true;
    }
  }
  void resume(stream_id id) noexcept {
    if (const auto slot = find(id)) {
      room_.streams[*slot].paused = false;
      room_.streams[*slot].look = true;
    }
  }

  /** @brief No new requests from now on; those that have begun go on. The connection can be closed once `open` is 0. */
  void go_away() noexcept {
    leave_due_ = leave_due_ || !leaving_;
    leaving_ = true;
  }
  /** @brief How many requests are open, and pushes. */
  [[nodiscard]] std::size_t open() const noexcept {
    std::size_t n = 0;
    for (const detail::stream &s : room_.streams) {
      n += is_message(s.is) ? 1U : 0U;
    }
    return n;
  }

private:
  enum class frame : std::uint64_t {
    data = 0,
    headers = 1,
    cancel_push = 3,
    settings = 4,
    push_promise = 5,
    go_away = 7,
    max_push_id = 0xD,
    priority_of_request = 0xF0700,
    priority_of_push = 0xF0701,
  };
  static constexpr std::size_t frame_head = 16;

  /** @brief What a client knows of a push; the one with number n is at n % 16. */
  struct promise {
    bool promised{false};
    bool head_only{false};
    bool over{false};
    bool untold{false}; // that it is over
  };

  // ---- Streams ----

  [[nodiscard]] static constexpr bool is_message(detail::role r) noexcept {
    return r == detail::role::request || r == detail::role::pushed;
  }

  [[nodiscard]] optional<std::size_t> find(stream_id id) const noexcept {
    for (std::size_t i = 0; i < room_.streams.size(); ++i) {
      if (room_.streams[i].is != detail::role::free && room_.streams[i].id == id) {
        return i;
      }
    }
    return nullopt;
  }
  [[nodiscard]] optional<std::size_t> free_slot() const noexcept {
    for (std::size_t i = 0; i < room_.streams.size(); ++i) {
      if (room_.streams[i].is == detail::role::free) {
        return i;
      }
    }
    return nullopt;
  }
  /** @brief A request on which this side may send. */
  [[nodiscard]] result<std::size_t> sending(stream_id id) const noexcept {
    const auto slot = find(id);
    if (!slot || !is_message(room_.streams[*slot].is) || !room_.streams[*slot].told) {
      return reloco::unexpected(error::not_found);
    }
    if (room_.streams[*slot].unwanted) {
      return reloco::unexpected(error::broken_pipe);
    }
    if (room_.streams[*slot].our_end) {
      return reloco::unexpected(error::invalid_state);
    }
    return *slot;
  }
  void free_if_done(std::size_t slot) noexcept {
    detail::stream &s = room_.streams[slot];
    if (s.their_end && (s.our_end || s.unwanted)) {
      const optional<std::uint64_t> push = s.push;
      s = detail::stream();
      push_over(push);
    }
  }
  void give_up(std::size_t slot, reason why) noexcept {
    const stream_id id = room_.streams[slot].id;
    if (!room_.streams[slot].their_end) {
      abandon(id);
    }
    quic_.reset(id, static_cast<std::uint64_t>(why));
    quic_.stop(id, static_cast<std::uint64_t>(why));
    const optional<std::uint64_t> push = room_.streams[slot].push;
    room_.streams[slot] = detail::stream();
    push_over(push);
    if (server_ && push) {
      (void)tell(frame::cancel_push, *push); // the client may never see to which push that stream belonged
    }
  }

  // ---- Pushes, as a client has them ----

  /** @brief Where there is something about a push; nothing if it is over for long, or not allowed yet. */
  [[nodiscard]] optional<std::size_t> promise_of(std::uint64_t push) const noexcept {
    if (push < push_base_ || push - push_base_ >= push_room_) {
      return nullopt;
    }
    return static_cast<std::size_t>(push % promises_.size());
  }
  void push_over(optional<std::uint64_t> push) noexcept {
    const auto at = push && !server_ ? promise_of(*push) : nullopt;
    if (at) {
      promises_[*at].over = true;
      allow_more();
    }
  }
  /** @brief The oldest ones that are over make room for others. */
  void allow_more() noexcept {
    for (;;) {
      promise &p = promises_[static_cast<std::size_t>(push_base_ % promises_.size())];
      if (!p.over || p.untold) {
        return;
      }
      p = promise();
      ++push_base_;
      limit_due_ = true;
    }
  }
  /** @brief Says a number on the control stream. */
  [[nodiscard]] result<void> tell(frame what, std::uint64_t number) noexcept {
    array<std::byte, 16> text{};
    quic::writer w(text.as_span());
    w.varint(static_cast<std::uint64_t>(what));
    w.varint(quic::varint_size(number));
    w.varint(number);
    const std::size_t size = w.size();
    if (!control_ || quic_.room(*control_) < size) {
      return reloco::unexpected(error::busy);
    }
    (void)quic_.write(*control_, text.as_span().first(size), false);
    return {};
  }
  /** @brief Tells the other encoder that nobody reads that stream any more. */
  void abandon(stream_id id) noexcept {
    array<std::byte, 10> line{};
    if (decoder_) {
      const std::size_t n = in_.give_up(id, line.as_span());
      if (quic_.room(*decoder_) < n) { // it reads nothing of what it is told
        fail(reason::excessive_load, error::security_violation);
        return;
      }
      (void)quic_.write(*decoder_, line.as_span().first(n), false);
    }
  }
  void fail(reason why, error e = error::bad_message) noexcept {
    if (!failure_) {
      failure_ = e;
      why_ = why;
    }
  }
  /** @brief Counts what nobody does often without bad intent. */
  void offend() noexcept {
    ++offences_;
    if (offences_ > 100U + 2U * room_.streams.size()) {
      fail(reason::excessive_load, error::security_violation);
    }
  }

  // ---- What this side sends ----

  /** @brief The connection's own streams go before all requests. */
  void order(stream_id id, http::priority p) noexcept {
    quic_.prioritize(id, static_cast<std::uint8_t>((p.urgency < 7U ? p.urgency : 7U) + 1U), p.incremental);
  }

  /** @brief What a request begins with; how many headers. */
  [[nodiscard]] static result<std::size_t> write_pseudo(const request_head &head RELOCO_LIFETIME_CAPTURE_BY(to),
                                                        string_view urgency RELOCO_LIFETIME_CAPTURE_BY(to),
                                                        span<http::header> to) noexcept {
    const bool connects = head.method == "CONNECT";
    if (!http::detail::is_target(head.method) ||
        (!connects && (!http::detail::is_target(head.target) || !http::detail::is_target(head.scheme))) ||
        (!head.authority.empty() && !http::detail::is_target(head.authority))) {
      return reloco::unexpected(error::invalid_argument);
    }
    std::size_t n = 0;
    to[n++] = {":method", head.method};
    if (!connects) {
      to[n++] = {":scheme", head.scheme};
      to[n++] = {":path", head.target};
    }
    if (!head.authority.empty()) {
      to[n++] = {":authority", head.authority};
    }
    if (head.priority) {
      to[n++] = {"priority", urgency};
    }
    return n;
  }
  /** @brief A frame with these headers, in `rooms::out`; the promise of a push if it has a number. */
  [[nodiscard]] result<span<const std::byte>>
  encode(span<const http::header> first, span<const http::header> rest,
         optional<std::uint64_t> push = nullopt) noexcept RELOCO_LIFETIMEBOUND {
    if (!http::detail::all_allowed(rest)) {
      return reloco::unexpected(error::invalid_argument);
    }
    const std::size_t counted = saturating_sum(qpack::section_size(first), qpack::section_size(rest));
    if (counted > their_limit_ || room_.out.size() < frame_head) {
      return reloco::unexpected(error::message_too_large);
    }
    const std::size_t room = encoder_ ? quic_.room(*encoder_) : 0U;
    byte_writer lines(room_.lines.first(room < room_.lines.size() ? room : room_.lines.size()));
    const auto done = out_.encode(first, rest, room_.out.subspan(frame_head), lines);
    const std::size_t added = lines.position();
    if (added != 0) { // also if the message is not sent
      (void)quic_.write(*encoder_, room_.lines.first(added), false);
    }
    if (!done || done->size > quic_.window() - frame_head) {
      return reloco::unexpected(error::message_too_large);
    }
    encoded_ = *done;
    const std::size_t size = done->size;
    const std::size_t number = push ? quic::varint_size(*push) : 0U;
    const std::size_t whole = saturating_sum(size, number);
    const std::size_t begin = frame_head - 1U - quic::varint_size(whole) - number;
    quic::writer w(room_.out.subspan(begin).first(frame_head - begin));
    w.varint(static_cast<std::uint64_t>(push ? frame::push_promise : frame::headers));
    w.varint(whole);
    if (push) {
      w.varint(*push);
    }
    return span<const std::byte>(room_.out.subspan(begin).first(saturating_sum(frame_head - begin, size)));
  }
  [[nodiscard]] result<void> send_headers(std::size_t slot, span<const http::header> first,
                                          span<const http::header> rest, bool end) noexcept {
    const stream_id id = room_.streams[slot].id;
    RELOCO_ASSIGN_OR_RETURN(const span<const std::byte> what, encode(first, rest));
    if (quic_.room(id, what.size()) < what.size()) {
      return reloco::unexpected(error::busy);
    }
    (void)quic_.write(id, what, end);
    out_.sent(id, encoded_);
    room_.streams[slot].our_end = end;
    return {};
  }
  /** @brief Opens the stream that this side says its settings on, and tells that it goes away. */
  void begin() noexcept {
    if (!control_ && quic_.may_open(quic::direction::send_only)) {
      if (const auto id = quic_.open(quic::direction::send_only)) {
        control_ = *id;
        quic_.prioritize(*id, 0, true);
        const std::uint64_t table = open_for_table() ? in_.capacity() : 0U;
        const std::uint64_t waiting = room_.streams.size();
        array<std::byte, 48> what{};
        quic::writer w(what.as_span());
        w.varint(0); // a control stream
        w.varint(static_cast<std::uint64_t>(frame::settings));
        w.varint(1U + quic::varint_size(limit_) +
                 (table == 0 ? 0U : 2U + quic::varint_size(table) + quic::varint_size(waiting)));
        w.varint(6); // the size of headers
        w.varint(limit_);
        if (table != 0) {
          w.varint(1);
          w.varint(table);
          w.varint(7); // so many requests may wait for it
          w.varint(waiting);
        }
        const std::size_t size = w.size();
        (void)quic_.write(*id, what.as_span().first(size), false);
      }
    }
    if (control_ && leave_due_) {
      leave_due_ = false;
      const std::uint64_t first = server_ ? next_theirs_[0] * 4U : push_base_ + push_room_; // of pushes, for a client
      (void)tell(frame::go_away, first);
    }
    if (control_ && limit_due_ && !leaving_) {
      limit_due_ = !tell(frame::max_push_id, push_base_ + push_room_ - 1U).has_value();
    }
  }

  /** @brief The streams for what is remembered; whether the other side may use the table. */
  [[nodiscard]] bool open_for_table() noexcept {
    if (in_.capacity() != 0) {
      decoder_ = open_own(std::byte{3});
    }
    if (!room_.own_table.empty() && !room_.sections.empty()) {
      encoder_ = open_own(std::byte{2});
    }
    return decoder_.has_value();
  }
  [[nodiscard]] optional<stream_id> open_own(std::byte type) noexcept {
    const auto id = quic_.open(quic::direction::send_only);
    if (!id) {
      return nullopt;
    }
    const array<std::byte, 1> what{{type}};
    (void)quic_.write(*id, what.as_span(), false);
    quic_.prioritize(*id, 0, true);
    return *id;
  }

  // ---- What comes ----

  /** @brief What the last event had as data is not needed any more. */
  void take_back() noexcept {
    if (shown_ != 0) {
      quic_.consume(shown_of_, shown_);
      shown_ = 0;
    }
  }
  /** @brief Takes all events of the connection. */
  void gather() noexcept {
    for (;;) {
      const quic::event e = quic_.next();
      switch (e.kind) {
      case quic::event_kind::none:
        return;
      case quic::event_kind::ready:
        break;
      case quic::event_kind::closed:
        closed_ = true;
        closed_code_ = e.code;
        closed_by_quic_ = !e.by_application;
        return;
      case quic::event_kind::readable:
        if (const auto slot = found(e.stream)) {
          room_.streams[*slot].look = true;
        }
        break;
      case quic::event_kind::writable:
        if (const auto slot = find(e.stream)) {
          room_.streams[*slot].writable = true;
        } else if (decoder_ && e.stream == *decoder_) {
          unblock();
        }
        break;
      case quic::event_kind::reset:
        given_up(e.stream, e.code, true);
        break;
      case quic::event_kind::stopped:
        given_up(e.stream, e.code, false);
        break;
      }
    }
  }
  /** @brief The slot of a stream, which may be a new one of the other side. */
  [[nodiscard]] optional<std::size_t> found(stream_id id) noexcept {
    if ((quic::opener_of(id) == quic::side::server) == server_) {
      return find(id);
    }
    const bool both = quic::is_both_ways(id);
    if (both && !server_) {
      fail(reason::stream_creation); // a server opens no such streams
      return nullopt;
    }
    const std::size_t kind = both ? 0 : 1;
    if (both && leaving_ && !leave_due_ && id / 4U >= next_theirs_[kind]) { // it was told
      refuse(id);
      return nullopt;
    }
    while (next_theirs_[kind] <=
           id / 4U) { // it opens all before it, as the connection does; those that are no more were done
      const stream_id one = next_theirs_[kind] << 2U | id % 4U;
      ++next_theirs_[kind];
      const auto slot = free_slot();
      if (slot) {
        room_.streams[*slot].id = one;
        room_.streams[*slot].is = both ? detail::role::request : detail::role::unknown;
      } else {
        refuse(one);
      }
    }
    return find(id);
  }
  /** @brief Those that waited for the table try again. */
  void unblock() noexcept {
    for (detail::stream &s : room_.streams) {
      again_ = again_ || s.blocked;
      s.look = s.look || s.blocked;
      s.blocked = false;
    }
  }
  void refuse(stream_id id) noexcept {
    abandon(id);
    quic_.reset(id, static_cast<std::uint64_t>(reason::rejected));
    quic_.stop(id, static_cast<std::uint64_t>(reason::rejected));
  }
  /** @brief The other side has given up sending, or wants no more of what this one sends. */
  void given_up(stream_id id, std::uint64_t code, bool sending) noexcept {
    if ((control_ && id == *control_) || (encoder_ && id == *encoder_) || (decoder_ && id == *decoder_)) {
      fail(reason::closed_critical_stream);
      return;
    }
    const auto slot = found(id);
    if (!slot) {
      return;
    }
    detail::stream &s = room_.streams[*slot];
    if (s.is == detail::role::control || s.is == detail::role::encoder || s.is == detail::role::decoder) {
      fail(reason::closed_critical_stream);
      return;
    }
    if (s.is == detail::role::ignored) {
      return; // both at once
    }
    if (!is_message(s.is)) {
      s = detail::stream();
      return;
    }
    const bool pushed = s.is == detail::role::pushed;
    if (!sending && !server_) { // the server knows enough; its answer goes on
      s.unwanted = true;
      free_if_done(*slot);
      return;
    }
    s.look = false;
    s.is = detail::role::ignored; // until that was told
    s.body_left = static_cast<std::int64_t>(code & 0x7FFFFFFFFFFFFFFFU);
    if (server_ && !pushed) {
      offend();
    }
  }

  [[nodiscard]] static event of(event_kind kind, stream_id id) noexcept {
    event e;
    e.kind = kind;
    e.stream = id;
    return e;
  }
  /** @brief What there is about one stream. */
  [[nodiscard]] event visit(std::size_t slot) noexcept RELOCO_LIFETIMEBOUND {
    const stream_id id = room_.streams[slot].id;
    switch (room_.streams[slot].is) {
    case detail::role::free:
      return {};
    case detail::role::ignored: {
      const auto why = static_cast<reason>(room_.streams[slot].body_left);
      const optional<std::uint64_t> push = room_.streams[slot].push;
      const bool told = is_told(slot);
      give_up(slot, reason::cancelled);
      return told ? ended(id, why, push) : event();
    }
    case detail::role::request:
      break;
    case detail::role::pushed:
      if (!server_ && !is_told(slot)) { // what it is comes with the promise
        room_.streams[slot].blocked = room_.streams[slot].blocked || room_.streams[slot].look;
        room_.streams[slot].look = false;
        return {};
      }
      break;
    default:
      if (room_.streams[slot].look) {
        read_own(slot);
        report();
      }
      return {};
    }
    if (leaves_at_ && !server_ && id >= *leaves_at_ && quic::is_both_ways(id)) { // it will not be answered
      give_up(slot, reason::cancelled);
      return ended(id, reason::rejected, nullopt);
    }
    if (room_.streams[slot].writable) {
      room_.streams[slot].writable = false;
      if (!room_.streams[slot].our_end) {
        event e = of(event_kind::writable, id);
        e.push = room_.streams[slot].push;
        return e;
      }
    }
    while (room_.streams[slot].look && !room_.streams[slot].paused && !failure_) {
      const event e = read_request(slot);
      if (e.kind != event_kind::none) {
        return e;
      }
    }
    return {};
  }
  /** @brief Whether the program knows of it. */
  [[nodiscard]] bool is_told(std::size_t slot) const noexcept {
    const auto at = room_.streams[slot].push && !server_ ? promise_of(*room_.streams[slot].push) : nullopt;
    return room_.streams[slot].told || (at && promises_[*at].promised);
  }
  [[nodiscard]] static event ended(stream_id id, reason why, optional<std::uint64_t> push) noexcept {
    event e = of(event_kind::reset, id);
    e.push = push;
    e.why = why;
    e.end = true;
    return e;
  }
  [[nodiscard]] event about_all() noexcept {
    event e;
    if (closed_ && !closed_told_) {
      closed_told_ = true;
      e.kind = event_kind::closed;
      e.code = closed_code_;
      e.by_quic = closed_by_quic_;
    } else if (closed_) {
      return e;
    } else if (const auto push = push_untold()) {
      e = ended(0, reason::cancelled, *push);
    } else if (they_leave_untold_) {
      they_leave_untold_ = false;
      e.kind = event_kind::going_away;
    } else if (request_waits_ && control_ && free_slot() && quic_.may_open(quic::direction::both)) {
      request_waits_ = false;
      e.kind = event_kind::may_request;
    }
    return e;
  }

  /** @brief A push that the server has taken back before its stream came. */
  [[nodiscard]] optional<std::uint64_t> push_untold() noexcept {
    for (std::uint64_t push = push_base_; push - push_base_ < push_room_; ++push) {
      promise &p = promises_[static_cast<std::size_t>(push % promises_.size())];
      if (p.untold) {
        p.untold = false;
        allow_more();
        return push;
      }
    }
    return nullopt;
  }

  /** @brief The head of a frame. */
  struct frame_start {
    std::uint64_t type{0};
    std::uint64_t size{0};
    std::size_t bytes{0}; // 0: it is not all there
  };
  [[nodiscard]] static frame_start read_head(span<const std::byte> in) noexcept {
    quic::reader r(in);
    frame_start h;
    h.type = r.varint();
    h.size = r.varint();
    h.bytes = r.good() ? in.size() - r.rest().size() : 0;
    return h;
  }

  /** @brief Done with @p n bytes of the @p have that came; with @p end nothing comes after those. */
  void take(std::size_t slot, std::size_t n, std::size_t have, bool end) noexcept {
    quic_.consume(room_.streams[slot].id, n);
    room_.streams[slot].all_came = end && n == have;
  }
  /** @brief Reads one thing of a request. Sets `look` to false if nothing more is there. */
  [[nodiscard]] event read_request(std::size_t slot) noexcept RELOCO_LIFETIMEBOUND {
    const stream_id id = room_.streams[slot].id;
    const quic::received_part in = quic_.read(id);
    const std::size_t have = in.data.size();
    const bool end = in.end || room_.streams[slot].all_came;
    const frame_start h = read_head(in.data);
    detail::stream &s = room_.streams[slot];
    if (s.left != 0) {
      const std::size_t n = s.left < have ? static_cast<std::size_t>(s.left) : have;
      if (n == 0) {
        s.look = false;
        if (end) {
          fail(reason::frame); // it ends in the middle of a frame
        }
        return {};
      }
      s.left -= n;
      if (s.skips) {
        take(slot, n, have, end);
        return {};
      }
      s.all_came = end && n == have; // once this was shown
      return show_data(slot, n, end && n == have);
    }
    if (have == 0 && !end) {
      s.look = false;
      return {};
    }
    if (have == 0) {
      return at_end(slot);
    }
    if (h.bytes == 0) {
      s.look = false;
      if (end) {
        fail(reason::frame);
      }
      return {};
    }
    switch (h.type) {
    case static_cast<std::uint64_t>(frame::data):
      if (!s.head_came || s.trailers_came) {
        fail(reason::frame_unexpected);
        return {};
      }
      s.left = h.size;
      s.skips = false;
      take(slot, h.bytes, have, end);
      return {};
    case static_cast<std::uint64_t>(frame::headers):
      if (s.trailers_came) {
        fail(reason::frame_unexpected);
        return {};
      }
      if (h.size > limit_ + 2U) {
        return wrong(slot, reason::excessive_load);
      }
      if (h.size > have - h.bytes) {
        s.look = false;
        if (end) {
          fail(reason::frame);
        }
        return {};
      }
      return take_message(slot, h.bytes, static_cast<std::size_t>(h.size), have, end);
    case static_cast<std::uint64_t>(frame::push_promise):
      if (server_ || s.is != detail::role::request) {
        fail(reason::frame_unexpected);
        return {};
      }
      if (h.size > limit_ + 10U) {
        fail(reason::excessive_load); // its headers would be missing in the table
        return {};
      }
      if (h.size > have - h.bytes) {
        s.look = false;
        if (end) {
          fail(reason::frame);
        }
        return {};
      }
      return take_promise(slot, h.bytes, static_cast<std::size_t>(h.size), have, end);
    case static_cast<std::uint64_t>(frame::cancel_push):
    case static_cast<std::uint64_t>(frame::settings):
    case static_cast<std::uint64_t>(frame::go_away):
    case static_cast<std::uint64_t>(frame::max_push_id):
    case 2: // those of HTTP/2
    case 6:
    case 8:
    case 9:
      fail(reason::frame_unexpected);
      return {};
    default:
      s.left = h.size;
      s.skips = true;
      take(slot, h.bytes, have, end);
      return {};
    }
  }
  /** @brief A message that makes no sense. */
  [[nodiscard]] event wrong(std::size_t slot, reason why) noexcept {
    const stream_id id = room_.streams[slot].id;
    const optional<std::uint64_t> push = room_.streams[slot].push;
    const bool told = is_told(slot);
    give_up(slot, why);
    offend();
    return told ? ended(id, why, push) : event();
  }
  [[nodiscard]] event show_data(std::size_t slot, std::size_t n, bool ends) noexcept RELOCO_LIFETIMEBOUND {
    detail::stream &s = room_.streams[slot];
    const auto size = static_cast<std::int64_t>(n);
    ends = ends && s.left == 0;
    if (s.body_left >= 0) {
      if (size > s.body_left || (ends && size != s.body_left)) {
        return wrong(slot, reason::message); // another size than was said
      }
      s.body_left -= size;
    }
    const stream_id id = s.id;
    event e = of(event_kind::data, id);
    e.end = ends;
    e.push = s.push;
    shown_of_ = id;
    shown_ = n;
    if (ends) {
      s.their_end = true;
      s.look = false;
      free_if_done(slot);
    }
    e.data = quic_.read(id).data.first(n);
    return e;
  }
  /** @brief The other side has sent all. */
  [[nodiscard]] event at_end(std::size_t slot) noexcept {
    detail::stream &s = room_.streams[slot];
    s.look = false;
    if (!s.head_came) {
      return wrong(slot, reason::incomplete);
    }
    if (s.body_left > 0 && !s.trailers_came) {
      return wrong(slot, reason::message);
    }
    if (s.their_end) {
      return {};
    }
    const bool untold = !s.trailers_came;
    event e = untold ? of(event_kind::data, s.id) : event();
    e.push = s.push;
    s.their_end = true;
    free_if_done(slot);
    e.end = untold;
    return e;
  }
  /** @brief Whether the headers at @p at can be read now; if not, this stream waits. */
  [[nodiscard]] bool can_read(std::size_t slot, std::size_t at, std::size_t size) noexcept {
    const auto ready = in_.can_decode(quic_.read(room_.streams[slot].id).data.subspan(at).first(size));
    if (ready && *ready && (!decoder_ || quic_.room(*decoder_, 10) >= 10)) { // for `acknowledge`
      return true;
    }
    room_.streams[slot].look = false;
    room_.streams[slot].blocked = true;
    if (!ready) {
      fail(reason::headers);
    }
    return false;
  }
  /** @brief Tells the other encoder that they were read. */
  void acknowledge(stream_id id, std::size_t at, std::size_t size) noexcept {
    if (decoder_) {
      array<std::byte, 10> line{};
      const std::size_t n = in_.acknowledge(id, quic_.read(id).data.subspan(at).first(size), line.as_span());
      (void)quic_.write(*decoder_, line.as_span().first(n), false);
    }
  }
  /** @brief The headers that begin with ':'. */
  [[nodiscard]] static std::size_t count_pseudo(span<const http::header> all) noexcept {
    std::size_t n = 0;
    while (n < all.size() && all[n].name.starts_with(":")) {
      ++n;
    }
    return n;
  }
  /** @brief The frame has the number of a push, and then the headers of a request. */
  [[nodiscard]] event take_promise(std::size_t slot, std::size_t at, std::size_t size, std::size_t have,
                                   bool end) noexcept RELOCO_LIFETIMEBOUND {
    const stream_id id = room_.streams[slot].id;
    const type_start number = read_type(quic_.read(id).data.subspan(at).first(size));
    const std::uint64_t push = number.type;
    if (number.bytes == 0) {
      fail(reason::frame);
      return {};
    }
    if (push >= push_base_ + push_room_) { // also if none are allowed
      fail(reason::id);
      return {};
    }
    const std::size_t begin = saturating_sum(at, number.bytes);
    const std::size_t rest_size = size - number.bytes;
    if (!can_read(slot, begin, rest_size)) {
      return {};
    }
    const auto all = in_.decode(quic_.read(id).data.subspan(begin).first(rest_size), room_.text, room_.headers);
    if (all) {
      acknowledge(id, begin, rest_size);
    }
    take(slot, saturating_sum(at, size), have, end);
    if (!all) {
      fail(all.error() == error::capacity_exceeded ? reason::excessive_load : reason::headers);
      return {};
    }
    const auto where = promise_of(push);
    if (!where || promises_[*where].promised ||
        promises_[*where].over) { // it was taken back, or promised because of another request, too
      return {};
    }
    const std::size_t pseudo = count_pseudo(all->all());
    event e = of(event_kind::promise, id);
    e.push = push;
    e.headers = http::header_list(all->all().subspan(pseudo));
    http::detail::pseudo_headers p;
    const bool ok = http::detail::all_allowed(e.headers.all()) &&
                    http::detail::read_pseudo(all->all().first(pseudo), false, p) &&
                    (p.method == "GET" || p.method == "HEAD") && !p.authority.empty();
    if (!ok) {
      fail(reason::message);
      return {};
    }
    promises_[*where].promised = true;
    promises_[*where].head_only = p.method == "HEAD";
    e.method = p.method;
    e.target = p.target;
    e.scheme = p.scheme;
    e.authority = p.authority;
    unblock();
    return e;
  }
  [[nodiscard]] event take_message(std::size_t slot, std::size_t at, std::size_t size, std::size_t have,
                                   bool end) noexcept RELOCO_LIFETIMEBOUND {
    const stream_id id = room_.streams[slot].id;
    if (!can_read(slot, at, size)) {
      return {};
    }
    const auto all = in_.decode(quic_.read(id).data.subspan(at).first(size), room_.text, room_.headers);
    if (all) {
      acknowledge(id, at, size);
    }
    take(slot, saturating_sum(at, size), have, end);
    if (!all) {
      if (all.error() == error::capacity_exceeded) {
        return wrong(slot, reason::excessive_load);
      }
      fail(reason::headers);
      return {};
    }
    const bool ends = room_.streams[slot].all_came;
    detail::stream &s = room_.streams[slot];
    const bool trailers = s.head_came;
    event e = of(trailers ? event_kind::trailers : server_ ? event_kind::request : event_kind::response, id);
    e.push = s.push;
    const std::size_t pseudo = count_pseudo(all->all());
    const span<const http::header> rest = all->all().subspan(pseudo);
    e.headers = http::header_list(rest);
    e.end = ends || trailers;
    bool ok = http::detail::all_allowed(rest);
    if (trailers) {
      ok = ok && pseudo == 0 && s.body_left <= 0;
    } else {
      http::detail::pseudo_headers p;
      ok = ok && http::detail::read_pseudo(all->all().first(pseudo), !server_, p);
      e.status = p.status;
      e.method = p.method;
      e.target = p.target;
      e.scheme = p.scheme;
      e.authority = p.authority;
      const optional<std::int64_t> length = http::detail::read_length(e.headers);
      const bool early = !server_ && p.status < 200;
      ok = ok && length && !(early && ends);
      if (ok && !early) {
        const bool empty = s.no_body || p.status == 204 || p.status == 304;
        s.body_left = empty ? 0 : *length;
        s.head_came = true;
        ok = !(ends && s.body_left > 0);
      }
    }
    if (!ok) {
      return wrong(slot, reason::message);
    }
    if (!trailers && server_) {
      e.priority = priority_of(slot, e.headers);
    }
    s.told = true;
    s.trailers_came = trailers;
    if (ends) {
      s.their_end = true;
      s.look = false;
      free_if_done(slot);
    }
    return e;
  }

  /** @brief What the client wants for a new request, which is then so. */
  [[nodiscard]] http::priority priority_of(std::size_t slot, http::header_list headers) noexcept {
    const stream_id id = room_.streams[slot].id;
    http::priority p;
    for (const http::header &h : headers.all()) {
      if (h.name == "priority") {
        p = http::read_priority(h.value, p).value_or(p);
      }
    }
    for (early_priority &one : early_) { // what was said on its own is newer
      if (one.used && one.id == id) {
        one.used = false;
        p = one.what;
      }
    }
    order(id, p);
    return p;
  }
  void take_priority(std::size_t control, std::size_t at_byte, std::size_t size, bool of_push) noexcept {
    const span<const std::byte> in = quic_.read(room_.streams[control].id).data.subspan(at_byte).first(size);
    const type_start of = read_type(in);
    const auto p = http::read_priority(string_view::from_bytes(in.subspan(of.bytes)));
    if (of.bytes == 0 || (of_push ? !push_limit_ || of.type > *push_limit_ : of.type % 4U != 0)) {
      fail(of.bytes == 0 ? reason::frame : reason::id);
      return;
    }
    if (!p) {
      return;
    }
    if (of_push) {
      if (const auto slot = find_push(of.type); slot && !room_.streams[*slot].reordered) {
        order(room_.streams[*slot].id, *p);
      }
      return;
    }
    if (const auto slot = find(of.type); slot && room_.streams[*slot].told) {
      if (room_.streams[*slot].is == detail::role::request && !room_.streams[*slot].reordered) {
        order(of.type, *p);
      }
      return;
    }
    if (of.type / 4U < next_theirs_[0] && !find(of.type)) {
      return; // it is over
    }
    std::size_t at = early_turn_;
    for (std::size_t i = 0; i < early_.size(); ++i) {
      at = early_[i].used && early_[i].id == of.type ? i : at;
    }
    early_[at] = {true, of.type, *p};
    early_turn_ = (early_turn_ + 1U) % early_.size();
  }

  /** @brief Reads a stream that is about the connection. */
  void read_own(std::size_t slot) noexcept {
    const stream_id id = room_.streams[slot].id;
    while (!failure_ && room_.streams[slot].look) {
      const quic::received_part in = quic_.read(id);
      const std::size_t have = in.data.size();
      const bool end = in.end || room_.streams[slot].all_came;
      const frame_start h = read_head(in.data);
      const type_start t = read_type(in.data);
      detail::stream &s = room_.streams[slot];
      if (have == 0) {
        s.look = false;
        if (end) {
          if (s.is != detail::role::unknown && s.is != detail::role::pushing) {
            fail(reason::closed_critical_stream);
          }
          s = detail::stream();
        }
        return;
      }
      std::size_t used = 0;
      if (s.is == detail::role::unknown) {
        if (t.bytes != 0 && learn_role(slot, t.type)) {
          used = t.bytes;
        }
      } else if (s.is == detail::role::pushing) {
        used = t.bytes;
        if (used != 0) {
          begin_push(slot, t.type, used, have, end);
          return;
        }
      } else if (s.left != 0) {
        used = s.left < have ? static_cast<std::size_t>(s.left) : have;
        s.left -= used;
      } else if (s.is == detail::role::control) {
        used = read_control(slot, h, have);
      } else {
        used = read_line(slot, have);
      }
      if (used == 0) {
        room_.streams[slot].look = false; // until more has come
        return;
      }
      take(slot, used, have, end);
    }
  }
  /** @brief What a stream in one direction begins with. */
  struct type_start {
    std::uint64_t type{0};
    std::size_t bytes{0}; // 0: it is not all there
  };
  [[nodiscard]] static type_start read_type(span<const std::byte> in) noexcept {
    quic::reader r(in);
    type_start t;
    t.type = r.varint();
    t.bytes = r.good() ? in.size() - r.rest().size() : 0;
    return t;
  }
  /** @brief False if there is nothing more to read of it. */
  [[nodiscard]] bool learn_role(std::size_t slot, std::uint64_t type) noexcept {
    if (type == 1) {
      if (push_room_ == 0) {
        fail(server_ ? reason::stream_creation : reason::id);
        return false;
      }
      room_.streams[slot].is = detail::role::pushing;
      return true;
    }
    if (type > 3) {
      quic_.stop(room_.streams[slot].id, static_cast<std::uint64_t>(reason::stream_creation));
      room_.streams[slot] = detail::stream();
      return false;
    }
    const detail::role is = type == 0   ? detail::role::control
                            : type == 2 ? detail::role::encoder
                                        : detail::role::decoder;
    for (const detail::stream &other : room_.streams) {
      if (other.is == is) {
        fail(reason::stream_creation); // there is only one of each
        return false;
      }
    }
    room_.streams[slot].is = is;
    return true;
  }
  /** @brief The stream of a push says which one it is; from there on it is like a response. */
  void begin_push(std::size_t slot, std::uint64_t push, std::size_t used, std::size_t have, bool end) noexcept {
    bool wrong = push >= push_base_ + push_room_;
    for (const detail::stream &other : room_.streams) {
      wrong = wrong || (other.push && *other.push == push);
    }
    if (wrong) {
      fail(reason::id); // not allowed, or twice
      return;
    }
    take(slot, used, have, end);
    const auto at = promise_of(push);
    room_.streams[slot].is = detail::role::pushed;
    room_.streams[slot].our_end = true; // nothing is sent on it
    room_.streams[slot].push = push;
    room_.streams[slot].no_body = at && promises_[*at].head_only;
    if (!at || promises_[*at].over) {
      give_up(slot, reason::cancelled);
      return;
    }
    again_ = true;
  }
  /** @brief Reads what the other side says about what is remembered: how many bytes; 0 if it is not all there. */
  [[nodiscard]] std::size_t read_line(std::size_t slot, std::size_t have) noexcept {
    const stream_id id = room_.streams[slot].id;
    const bool encoder = room_.streams[slot].is == detail::role::encoder;
    const auto n = encoder ? in_.hear(quic_.read(id).data, room_.text) : out_.hear(quic_.read(id).data);
    if (!n || (*n == 0 && have >= quic_.window())) { // or it is too long for any table
      fail(encoder ? reason::encoder_stream : reason::decoder_stream);
      return 0;
    }
    if (encoder && *n != 0) {
      unblock();
    }
    return *n;
  }
  /** @brief Says that something new was remembered. */
  void report() noexcept {
    array<std::byte, 10> line{};
    if (decoder_ && quic_.room(*decoder_) >= line.size()) {
      const std::size_t n = in_.report(line.as_span());
      (void)quic_.write(*decoder_, line.as_span().first(n), false);
    }
  }
  /** @brief Reads one frame of the control stream: how many bytes; 0 if it is not all there. */
  [[nodiscard]] std::size_t read_control(std::size_t slot, const frame_start &h, std::size_t have) noexcept {
    if (h.bytes == 0) {
      return 0;
    }
    const bool settings = h.type == static_cast<std::uint64_t>(frame::settings);
    if (settings == settled_) {
      fail(settings ? reason::frame_unexpected : reason::missing_settings); // once, and first
      return 0;
    }
    const bool number = h.type == static_cast<std::uint64_t>(frame::go_away) ||
                        h.type == static_cast<std::uint64_t>(frame::max_push_id) ||
                        h.type == static_cast<std::uint64_t>(frame::cancel_push);
    const bool urgent = h.type == static_cast<std::uint64_t>(frame::priority_of_request);
    const bool of_push = h.type == static_cast<std::uint64_t>(frame::priority_of_push);
    if (h.type == 0 || h.type == 1 || h.type == 2 || h.type == 5 || h.type == 6 || h.type == 8 || h.type == 9 ||
        ((urgent || of_push || h.type == static_cast<std::uint64_t>(frame::max_push_id)) && !server_)) {
      fail(reason::frame_unexpected);
      return 0;
    }
    if (!settings && !number && !urgent && !of_push) {
      room_.streams[slot].left = h.size;
      return h.bytes;
    }
    if (h.size > (number ? 8U : quic_.window() / 2U - frame_head)) {
      fail(number ? reason::frame : reason::excessive_load);
      return 0;
    }
    if (h.size > have - h.bytes) {
      return 0;
    }
    const auto size = static_cast<std::size_t>(h.size);
    if (settings) {
      settled_ = true;
      const said what = read_settings(quic_.read(room_.streams[slot].id).data.subspan(h.bytes).first(size));
      their_limit_ = what.limit;
      if (encoder_) {
        out_.set_limit(what.table);
      }
      if (what.wrong != reason::none) {
        fail(what.wrong);
      }
    } else if (urgent || of_push) {
      take_priority(slot, h.bytes, size, of_push);
    } else {
      const type_start v = read_type(quic_.read(room_.streams[slot].id).data.subspan(h.bytes).first(size));
      if (v.bytes == 0 || v.bytes != size) {
        fail(reason::frame);
      } else {
        take_number(h.type, v.type);
      }
    }
    return failure_ ? 0 : saturating_sum(h.bytes, size);
  }
  void take_number(std::uint64_t type, std::uint64_t v) noexcept {
    if (type == static_cast<std::uint64_t>(frame::go_away)) {
      if ((leaves_at_ && v > *leaves_at_) || (!server_ && v % 4U != 0)) {
        fail(reason::id);
      }
      they_leave_untold_ = they_leave_untold_ || !leaves_at_;
      leaves_at_ = v;
    } else if (type == static_cast<std::uint64_t>(frame::max_push_id)) {
      if (push_limit_ && v < *push_limit_) {
        fail(reason::id);
      }
      push_limit_ = v;
    } else if (server_) { // the client does not want a push
      const auto slot = find_push(v);
      if (v >= next_push_) {
        fail(reason::id);
      } else if (slot) {
        room_.streams[*slot].is = detail::role::ignored; // until that was told
        room_.streams[*slot].body_left = static_cast<std::int64_t>(reason::cancelled);
        again_ = true;
      }
    } else if (v >= push_base_ + push_room_) {
      fail(reason::id);
    } else if (const auto at = promise_of(v); at && !find_push(v) && !promises_[*at].over) {
      promises_[*at].over = true;
      promises_[*at].untold = promises_[*at].promised;
      allow_more();
    }
  }
  [[nodiscard]] optional<std::size_t> find_push(std::uint64_t push) const noexcept {
    for (std::size_t i = 0; i < room_.streams.size(); ++i) {
      if (room_.streams[i].is == detail::role::pushed && room_.streams[i].push == push) {
        return i;
      }
    }
    return nullopt;
  }
  struct said {
    std::uint64_t limit{~std::uint64_t{0}};
    std::uint64_t table{0};
    reason wrong{reason::none};
  };
  [[nodiscard]] static said read_settings(span<const std::byte> in) noexcept {
    quic::reader r(in);
    said all;
    std::uint64_t seen = 0;
    while (!r.empty() && r.good()) {
      const std::uint64_t what = r.varint();
      const std::uint64_t v = r.varint();
      if (!r.good()) {
        break;
      }
      if (what < 64) {
        if ((what >= 2 && what <= 5) || (seen >> what & 1U) != 0) { // of HTTP/2, or twice
          all.wrong = reason::settings;
          return all;
        }
        seen |= std::uint64_t{1} << what;
      }
      all.limit = what == 6 ? v : all.limit;
      all.table = what == 1 ? v : all.table;
    }
    all.wrong = r.good() ? reason::none : reason::frame;
    return all;
  }

  /** @brief Of a request that has not come yet: they are on different streams. */
  struct early_priority {
    bool used{false};
    stream_id id{0};
    http::priority what{};
  };

  Quic &quic_;
  http3::rooms room_;
  bool server_;
  std::size_t limit_{0}; // of the headers of a message
  std::uint64_t their_limit_{~std::uint64_t{0}};
  qpack::decoder in_;
  qpack::encoder out_;
  qpack::encoder::encoded encoded_{}; // the last one
  optional<stream_id> encoder_{};     // streams of this side, for what is remembered
  optional<stream_id> decoder_{};
  bool again_{false}; // some that waited for the table can go on
  optional<error> failure_{};
  reason why_{reason::none};
  bool failure_told_{false};
  optional<stream_id> control_{}; // of this side
  bool settled_{false};           // the settings of the other side have come
  bool leaving_{false};           // this one goes away
  bool leave_due_{false};         // and has to say so
  optional<std::uint64_t> leaves_at_{};
  bool they_leave_untold_{false};
  bool request_waits_{false};
  bool closed_{false};
  bool closed_told_{false};
  bool closed_by_quic_{false};
  std::uint64_t closed_code_{0};
  optional<std::uint64_t> push_limit_{}; // the last number that the client allows a server
  std::uint64_t next_push_{0};
  std::uint64_t push_base_{0}; // of a client: those before are over
  std::size_t push_room_{0};
  bool limit_due_{false};
  array<promise, 16> promises_{};
  array<std::uint64_t, 2> next_theirs_{}; // so many streams it has opened: requests, and in one direction
  std::uint32_t offences_{0};
  array<early_priority, 4> early_{};
  std::size_t early_turn_{0};
  std::size_t turn_{0};
  stream_id shown_of_{0};
  std::size_t shown_{0};
};

} // namespace reloco::http3
