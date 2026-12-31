// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http2.hpp
 * @brief HTTP/2 (RFC 9113), for servers and clients: many requests at once on one connection. Without I/O or
 * allocation; `io/http2.hpp` runs it on a connection.
 *
 * @code
 * http2::storage<16> memory;                                    // for 16 requests at once; some 60 KiB
 * http2::session server(http2::side::server, memory.rooms());
 * auto ok = server.start();
 * for (;;) {
 *   while (!server.output().empty()) server.sent(send(server.output()));
 *   auto e = server.next();                                     // result<http2::event>
 *   if (!e) return e.error();                                   // the other side was told why: send `output` once more
 *   switch (e->kind) {
 *   case http2::event_kind::none: server.received(receive(server.receive_room())); break;
 *   case http2::event_kind::request:                            // e->method, target, authority, headers
 *     ok = server.respond(e->stream, 200, {{{"content-type", "text/plain"}}}, false);
 *     n = server.write(e->stream, text, true);                  // result<size_t>: go on at `writable`
 *     break;
 *   case http2::event_kind::data: ... e->data ... break;        // and e->end
 *   ...
 *   }
 * }
 * @endcode
 *
 * A client calls `request` instead, any time after `start`, and gets `response`, `data` and so on for that stream.
 *
 * - An event is good until the next call of `next`, `received` or `receive_room`.
 * - `write` takes what the other side and `output` have room for. If that is not all there is an event `writable` for
 *   that stream later. Everything ends with `end`: of `respond`, `request`, `write` or `finish`.
 * - What was received may be sent again as soon as `next` is called. With `pause` a stream gets no more than
 *   `settings::window` until `resume`, while the others go on.
 * - Names of headers are in small letters, and those that are about a connection (`connection`, `transfer-encoding`)
 *   are not allowed: `invalid_argument`. What is wrong in what others send ends that stream, or the connection.
 * - Who opens requests and takes them back all the time (CVE-2023-44487), sends headers without end (CVE-2024-27316) or
 *   more than there is room for is thrown out: `security_violation` or `message_too_large`.
 * - Both sides have to know that this is HTTP/2: by ALPN "h2" with TLS, or by agreement ("h2c", prior knowledge). There
 *   is no upgrade from HTTP/1.1, no server push, and priorities are ignored, as nearly everybody does.
 */

#include "array.hpp"
#include "byte_cursor.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "detail/http_message.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hpack.hpp"
#include "http.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {
namespace http2 {

/** @brief Why a stream or a connection ends. */
enum class reason : std::uint32_t {
  none = 0,
  protocol = 1,
  internal = 2,
  flow_control = 3,
  settings_timeout = 4,
  stream_closed = 5,
  frame_size = 6,
  refused = 7, ///< Nothing was done: the request can be sent again.
  cancel = 8,
  compression = 9,
  connect = 10,
  calm = 11, ///< The other side asks for too much.
  security = 12,
  http_1_1 = 13,
};

enum class side : std::uint8_t { client, server };

using stream_id = std::uint32_t;

struct settings {
  std::uint32_t window{256 * 1024};             ///< How much may come of each stream before it was taken.
  std::uint32_t connection_window{1024 * 1024}; ///< And of all together.
};

enum class event_kind : std::uint8_t {
  none,       ///< Nothing: receive more, or send `output`.
  request,    ///< Of a client: `method`, `target`, `authority`, `scheme` and `headers`.
  response,   ///< `status` and `headers`. One below 200 is followed by another.
  data,       ///< `data`; it may be empty at the end.
  trailers,   ///< `headers` after the data; always the end.
  reset,      ///< The other side has given up this stream; `why`.
  writable,   ///< `write` on this stream may go on, or what was `busy`; of stream 0: `request`.
  going_away, ///< The other side takes no new requests; what it has begun goes on.
};
struct RELOCO_POINTER event {
  event_kind kind{event_kind::none};
  stream_id stream{0};
  bool end{false}; ///< Nothing more comes on this stream.
  unsigned status{0};
  reason why{reason::none};
  string_view method{};
  string_view target{};
  string_view authority{};
  string_view scheme{};
  http::header_list headers{};
  span<const std::byte> data{};
};

struct RELOCO_POINTER request_head {
  string_view method{"GET"};
  string_view target{"/"};
  string_view authority{};
  string_view scheme{"https"};
  span<const http::header> headers{};
};

namespace detail {

/** @brief What is known of one request and its response. */
struct stream {
  stream_id id{0}; // 0: free
  std::int64_t window_out{0};
  std::int64_t window_in{0};
  std::uint32_t used{0};      // received and not given back
  std::int64_t body_left{-1}; // by content-length
  bool head_came{false};      // the last one: no more of a status below 200
  bool head_sent{false};
  bool no_body{false}; // a response to HEAD
  bool their_end{false};
  bool our_end{false};
  bool blocked{false};
  std::size_t needs{0}; // so much room there has to be for headers that did not fit; 0: none wait
  bool paused{false};
  bool refused{false};   // by "going away", and not told yet
  bool end_due{false};   // to be sent once there is room
  bool reset_due{false}; // the same, and until then this is as good as closed
  reason why{reason::none};
};

} // namespace detail

/** @brief The memory of a session. */
struct RELOCO_POINTER rooms {
  span<std::byte> in{};           ///< At least 512 bytes. Headers of a request, or anything but data, have to fit.
  span<std::byte> out{};          ///< At least 512.
  span<std::byte> table_in{};     ///< At least 4096: headers that the other side has sent before.
  span<std::byte> table_out{};    ///< May be empty: the headers are longer then.
  span<char> text{};              ///< Of the headers of one message.
  span<http::header> headers{};   ///< As many as one message may have, and 4.
  span<detail::stream> streams{}; ///< As many as may be open at once.
};

/** @brief Memory that is good for most: @p Streams requests at once, and @p Size bytes for headers or data at a time.
 */
template <std::size_t Streams, std::size_t Size = 16 * 1024> class storage {
public:
  [[nodiscard]] http2::rooms rooms() noexcept RELOCO_LIFETIMEBOUND {
    return {in_.as_span(),   out_.as_span(),     table_in_.as_span(), table_out_.as_span(),
            text_.as_span(), headers_.as_span(), streams_.as_span()};
  }

private:
  array<std::byte, Size + 16> in_{};
  array<std::byte, Size + 1024> out_{};
  array<std::byte, 8192> table_in_{};
  array<std::byte, 8192> table_out_{};
  array<char, Size / 2> text_{};
  array<http::header, 100> headers_{};
  array<detail::stream, Streams> streams_{};
};

/** @brief One connection; see the file comment. */
class RELOCO_POINTER session {
public:
  static constexpr std::size_t min_room = 512;

  RELOCO_API session(http2::side which, const http2::rooms &memory, const settings &s = {}) noexcept;
  session(const session &) = delete;
  session &operator=(const session &) = delete;
  ~session() = default;

  /** @brief Begins, once. A client may send requests at once. */
  [[nodiscard]] RELOCO_API result<void> start() noexcept;

  /** @brief Where to put what is received; tell `received`. */
  [[nodiscard]] RELOCO_API span<std::byte> receive_room() noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API void received(std::size_t count) noexcept;
  /** @brief What is to be sent; tell `sent`. */
  [[nodiscard]] span<const std::byte> output() const noexcept RELOCO_LIFETIMEBOUND {
    return room_.out.subspan(begin_out_, end_out_ - begin_out_);
  }
  /** @brief `output`, for a transfer that goes on by itself: `write` and the others may be called meanwhile, and leave
   * these bytes where they are until `sent`. */
  [[nodiscard]] span<const std::byte> begin_send() noexcept RELOCO_LIFETIMEBOUND {
    held_ = true;
    return room_.out.subspan(begin_out_, end_out_ - begin_out_);
  }
  RELOCO_API void sent(std::size_t count) noexcept;

  /**
   * @brief What has happened. After an error nothing goes on, but `output` tells the other side; it is one of
   * `bad_message` (that is no HTTP/2, or against its rules), `message_too_large` (for the rooms), and
   * `security_violation`.
   */
  [[nodiscard]] RELOCO_API result<event> next() noexcept RELOCO_LIFETIMEBOUND;
  /** @brief Whether the last `next` found no whole message. If not, it waits for `output` to be sent. */
  [[nodiscard]] bool needs_input() const noexcept { return needs_input_; }
  /** @brief The stream of an event `writable`, for when bytes were sent while something is being received. */
  [[nodiscard]] RELOCO_API optional<stream_id> take_writable() noexcept;

  /** @brief A client's request; with @p end it has no body. `busy` if as many are open as the other side allows, or
   * `output` has to be sent first: then an event `writable` of stream 0 comes; `invalid_state` once one of both goes
   * away. */
  [[nodiscard]] RELOCO_API result<stream_id> request(const request_head &head, bool end) noexcept;
  /** @brief A server's answer; with @p end it has no body. One with a status below 200 is followed by another. `busy`
   * if `output` has to be sent first, and `writable` tells when; and `not_found` if the client has given up. */
  [[nodiscard]] RELOCO_API result<void> respond(stream_id id, unsigned status, span<const http::header> headers,
                                                bool end) noexcept;
  /** @brief Sends a part of the body: how much of it. If it was all, and @p end, that was the last. */
  [[nodiscard]] RELOCO_API result<std::size_t> write(stream_id id, span<const std::byte> data, bool end) noexcept;
  /** @brief Ends the body with these headers. */
  [[nodiscard]] RELOCO_API result<void> finish(stream_id id, span<const http::header> trailers) noexcept;
  /** @brief Gives up a request. Nothing more comes of it. */
  RELOCO_API void reset(stream_id id, reason why = reason::cancel) noexcept;

  /** @brief Has the other side send no more than `settings::window` of a stream until `resume`. */
  RELOCO_API void pause(stream_id id) noexcept;
  RELOCO_API void resume(stream_id id) noexcept;

  /** @brief No new requests from now on; those that have begun go on. The connection can be closed once `open` is 0. */
  RELOCO_API void go_away() noexcept;
  /** @brief How many streams are open. */
  [[nodiscard]] RELOCO_API std::size_t open() const noexcept;

private:
  enum class frame : std::uint8_t {
    data = 0,
    headers = 1,
    priority = 2,
    reset = 3,
    settings = 4,
    push = 5,
    ping = 6,
    go_away = 7,
    window = 8,
    more_headers = 9,
  };
  static constexpr std::size_t head_size = 9;
  static constexpr std::size_t max_frame = 16384;
  static constexpr std::size_t reserve = 128; // for answers to what is received
  static constexpr std::int64_t max_window = 0x7FFFFFFF;

  [[nodiscard]] std::size_t free_out() const noexcept {
    return room_.out.size() - (held_ ? end_out_ : end_out_ - begin_out_);
  }
  [[nodiscard]] bool has_room() const noexcept { return free_out() >= head_size + 8 + 32; }
  /** @brief A part of `output` of that size, to be filled. */
  [[nodiscard]] RELOCO_API span<std::byte> grow_out(std::size_t size) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API void put(frame type, std::uint8_t flags, stream_id id, span<const std::byte> payload) noexcept;
  RELOCO_API void put_number(frame type, stream_id id, std::uint32_t v) noexcept;

  [[nodiscard]] RELOCO_API optional<detail::stream &> find(stream_id id) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A smaller piece of a body than that waits until there is more room. */
  [[nodiscard]] std::size_t worth_it() const noexcept { return std::min<std::size_t>(1024, room_.out.size() / 4U); }
  /** @brief Whether this one may have another stream now. */
  [[nodiscard]] bool may_open() const noexcept {
    const std::size_t now = open();
    return now < their_streams_ && now < room_.streams.size();
  }
  [[nodiscard]] RELOCO_API bool open_stream(stream_id id) noexcept;
  RELOCO_API void close_if_done(stream_id id) noexcept;

  [[nodiscard]] RELOCO_API error fail(reason why, error e) noexcept;
  /** @brief Sends what is due, as far as there is room: that this one goes away, resets, ends and windows. */
  RELOCO_API void settle() noexcept;
  [[nodiscard]] RELOCO_API bool find_event(event &e) noexcept;
  /** @brief Reads one thing of the input; an event `none` if there is no whole one, `skip_` if it was of no interest.
   */
  [[nodiscard]] RELOCO_API result<event> take() noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] RELOCO_API result<event> take_data() noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] RELOCO_API result<event> take_block() noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] RELOCO_API result<event>
  take_message(stream_id id, bool ends, http::header_list all RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] RELOCO_API result<event> malformed(stream_id id, bool is_known) noexcept;
  [[nodiscard]] RELOCO_API result<event> take_control(frame type, std::uint8_t flags, stream_id id,
                                                      span<const std::byte> payload) noexcept;
  [[nodiscard]] RELOCO_API result<void> take_settings(span<const std::byte> payload) noexcept;
  [[nodiscard]] RELOCO_API result<void> take_window(stream_id id, std::uint32_t more) noexcept;
  /** @brief Counts what nobody does often without bad intent. */
  [[nodiscard]] RELOCO_API result<void> offend() noexcept;

  [[nodiscard]] RELOCO_API result<void> write_block(stream_id id, span<const http::header> first,
                                                    span<const http::header> rest, bool end) noexcept;

  http2::side side_;
  http2::rooms room_;
  settings settings_;
  hpack::decoder decoder_;
  hpack::encoder encoder_;
  optional<error> failure_{};
  bool started_{false};
  bool held_{false};
  bool needs_input_{false};
  bool preface_{false}; // of the client: it has come
  bool settled_{false}; // the first settings have come
  bool skip_{false};
  std::size_t request_needs_{0}; // the same for a request
  bool leaving_{false};          // this one goes away
  bool leave_due_{false};        // and has to say so
  bool they_leave_{false};
  std::size_t begin_out_{0};
  std::size_t end_out_{0};
  // The input: a block of headers that has begun, then what was not looked at yet.
  std::size_t block_{0};
  std::size_t begin_in_{0};
  std::size_t end_in_{0};
  stream_id block_stream_{0}; // more of its headers has to come
  bool block_ends_{false};
  stream_id data_stream_{0};
  std::size_t data_left_{0}; // of the data frame that is being read
  std::size_t padding_left_{0};
  bool data_ends_{false};
  stream_id last_theirs_{0};
  stream_id next_ours_{1};
  std::uint32_t offences_{0};
  std::uint32_t their_window_{65535};
  std::uint32_t their_streams_{100}; // until it says how many it allows
  std::int64_t window_out_{65535};
  std::int64_t window_in_{65535};
  std::uint32_t used_{0};
  std::size_t turn_{0};
};

} // namespace http2

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "http2.ipp"
#endif

} // namespace reloco
