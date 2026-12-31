// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http2.hpp
 * @brief HTTP/2 on a connection: the `http2::session` of `http2.hpp`, for a server or a client, and `http2_client`,
 * which waits for whole responses.
 *
 * @code
 * // A server: all requests of one connection.
 * http2::storage<32> memory;                                    // rather not on the stack
 * http2::session session(http2::side::server, memory.rooms());
 * io::http2_connection h2(r, stream, session);
 * while (auto e = co_await h2.next()) {
 *   if (e->kind == http2::event_kind::request) {
 *     ok = h2.respond(e->stream, 200, {{{"content-type", "text/plain"}}}, false);
 *     n = h2.write(e->stream, text, true);                      // the rest at the event `writable`
 *   }
 * }
 *
 * // A client: any number of these at the same time.
 * io::http2_client client(h2);                                  // with a session of side::client
 * auto answer = co_await client.fetch({"GET", "/status", "example.org"}, {}, room);
 * if (answer && answer->status == 200) use(room.first(answer->size));
 * @endcode
 *
 * In C++17 `start_next` and `start_fetch` do the same with handlers.
 *
 * - With TLS, offer "h2" by ALPN, and look at `application_protocol()` of the stream before this.
 * - One reads the events: whoever calls `next`, or an `http2_client`.
 */

#include "../detail/assert.hpp"
#include "../detail/compat.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../http2.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "detail/http_channel.hpp"
#include "detail/http_requester.hpp"

#include <cstddef>
#include <type_traits>
#include <utility>

namespace reloco::io {

struct http2_options {
  /** @brief If nothing is received for so long the connection ends; nothing: never. */
  optional<duration> silence{duration::from_secs(120)};
};

/** @brief Runs an `http2::session` that has not been started on @p Stream. Stays where it is made, and may be destroyed
 * at any time, also by its handler, after which the stream has to go, too. */
template <typename Stream> class RELOCO_POINTER http2_connection {
public:
  using reactor_type = typename Stream::reactor_type;
  using handler_type = inplace_function<void(result<http2::event>), RELOCO_IO_HANDLER_CAPACITY>;
  using stream_id = http2::stream_id;
  using request_head = http2::request_head;
  using event = http2::event;
  using event_kind = http2::event_kind;
  static_assert(!handlers_cross_threads<reactor_type>, "io: an http2_connection belongs to the thread of its reactor");

  http2_connection(const reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &stream RELOCO_LIFETIMEBOUND,
                   http2::session &session RELOCO_LIFETIMEBOUND, const http2_options &options = {}) noexcept
      : reactor_(r), stream_(stream), session_(session), silence_(options.silence), stop_(r), read_(r), write_(r),
        ready_(r) {
    // The handlers reach this through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<http2_connection> self(this);
      ready_.on_run([self]() noexcept { self->go_on(); });
      timer_.on_expiry([self]() noexcept { self->end(error::timed_out); });
    }
  }
  http2_connection(const http2_connection &) = delete;
  http2_connection &operator=(const http2_connection &) = delete;
  ~http2_connection() = default;

  /**
   * @brief Waits for what happens next. The event is good until the next call. An error is the last thing that comes:
   * one of `http2::session::next`, one of the stream (`connection_reset` once the other side is gone), or `timed_out`.
   */
  template <typename Handler> void start_next(Handler &&handler) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<http2::event>>,
                  "io: the handler must be callable noexcept with result<http2::event>");
    RELOCO_ASSERT(!handler_, "io: operation started while the previous one is still running");
    handler_ = std::forward<Handler>(handler);
    (void)ready_.post(); // handlers never run in here
  }
#if RELOCO_HAS_COROUTINES
  /** @brief The same with co_await, which gives the result. */
  [[nodiscard]] auto next() noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<http2::event>(*this,
                                            [](http2_connection &c, auto handler) noexcept { c.start_next(handler); });
  }
#endif

  // Those of http2::session, which send what there is.

  [[nodiscard]] result<http2::stream_id> request(const http2::request_head &head, bool end) noexcept {
    begin();
    const auto done = session_.request(head, end);
    send();
    return done;
  }
  [[nodiscard]] result<void> respond(http2::stream_id id, unsigned status, span<const http::header> headers,
                                     bool end) noexcept {
    const auto done = session_.respond(id, status, headers, end);
    send();
    return done;
  }
  [[nodiscard]] result<std::size_t> write(http2::stream_id id, span<const std::byte> data, bool end) noexcept {
    const auto done = session_.write(id, data, end);
    send();
    return done;
  }
  [[nodiscard]] result<void> finish(http2::stream_id id, span<const http::header> trailers) noexcept {
    const auto done = session_.finish(id, trailers);
    send();
    return done;
  }
  void reset(http2::stream_id id, http2::reason why = http2::reason::cancel) noexcept {
    session_.reset(id, why);
    send();
  }
  void pause(http2::stream_id id) noexcept { session_.pause(id); }
  void resume(http2::stream_id id) noexcept {
    session_.resume(id);
    send();
  }
  void go_away() noexcept {
    begin();
    session_.go_away();
    send();
  }
  [[nodiscard]] std::size_t open() const noexcept { return session_.open(); }
  [[nodiscard]] const reactor_type &reactor() const noexcept RELOCO_LIFETIMEBOUND { return reactor_; }

  [[nodiscard]] static bool is_about_request(const event &e) noexcept { return e.stream != 0; }
  /** @brief Whether nothing was done for a request that ended so. */
  [[nodiscard]] static bool is_refused(const event &e) noexcept { return e.why == http2::reason::refused; }

  /** @brief Stops for good, and forgets the handler; for a coroutine that is destroyed while it waits. */
  void abandon() noexcept {
    handler_ = handler_type{};
    end(error::operation_canceled);
  }

private:
  /** @brief Hands over what happened, or waits for it. Only runs from the reactor. */
  void go_on() noexcept {
    if (!handler_) {
      return;
    }
    begin();
    if (failure_.has_value()) {
      deliver(reloco::unexpected(*failure_));
      return;
    }
    if (leaving_) {
      if (!writing_) { // the other side was told
        deliver_next();
      }
      return;
    }
    if (reading_) { // its bytes may come at any time, so the session cannot look for frames now
      if (const auto id = session_.take_writable(); id.has_value()) {
        http2::event e;
        e.kind = http2::event_kind::writable;
        e.stream = *id;
        deliver(e);
      }
      return;
    }
    {
      handler_type handler = take_handler();
      const result<http2::event> e = session_.next();
      if (e && e->kind != http2::event_kind::none) {
        handler(e); // nothing of *this after this line
        return;
      }
      leaving_ = !e; // next() says so again once the other side was told
      handler_ = std::move(handler);
    }
    send();
    if (leaving_) {
      if (!writing_) {
        deliver_next();
      }
    } else if (session_.needs_input()) {
      read(); // also while something is sent: the other side may do the same, and not read before
    } // or else sent() goes on, once there is room for the answers
  }
  RELOCO_NOINLINE void begin() noexcept {
    if (begun_) {
      return;
    }
    begun_ = true;
    if (const auto ok = session_.start(); !ok) {
      end(ok.error());
      return;
    }
    listen_for();
    send();
  }
  void listen_for() noexcept {
    if (silence_.has_value()) {
      timer_.start_after(reactor_, *silence_);
    }
  }

  RELOCO_NOINLINE void read() noexcept {
    const span<std::byte> room = session_.receive_room();
    reading_ = true;
    RELOCO_UNSAFE("as in the constructor; the session leaves its room alone until `received`") {
      const detail::pinned_self<http2_connection> self(this);
      stream_.start_read(read_, room, [self](result<std::size_t> n) noexcept { self->got(n); }, stop_);
    }
  }
  void got(result<std::size_t> n) noexcept {
    reading_ = false;
    if (!n) {
      end(n.error());
    } else if (*n == 0) {
      end(error::connection_reset);
    } else {
      session_.received(*n);
      listen_for();
      (void)ready_.post(); // the handler may destroy this, so nothing of the stream's may be running then
    }
  }
  /** @brief Sends what there is, unless that is being done. */
  RELOCO_NOINLINE void send() noexcept {
    if (writing_ || failure_.has_value() || session_.output().empty()) {
      return;
    }
    writing_ = true;
    RELOCO_UNSAFE("as in the constructor; the session leaves these bytes alone until `sent`") {
      const detail::pinned_self<http2_connection> self(this);
      stream_.start_write(
          write_, session_.begin_send(), [self](result<std::size_t> n) noexcept { self->sent(n); }, stop_);
    }
  }
  void sent(result<std::size_t> n) noexcept {
    writing_ = false;
    if (!n) {
      end(n.error());
      return;
    }
    session_.sent(*n);
    send();
    (void)ready_.post();
  }

  /** @brief Nothing happens after this. */
  void end(error why) noexcept {
    if (failure_.has_value()) {
      return;
    }
    failure_ = why;
    (void)timer_.cancel();
    (void)stop_.emit();
    if (handler_) {
      (void)ready_.post();
    }
  }
  [[nodiscard]] handler_type take_handler() noexcept { return std::exchange(handler_, handler_type{}); }
  RELOCO_NOINLINE void deliver(const result<http2::event> &e) noexcept {
    handler_type handler = take_handler();
    handler(e); // nothing of *this after this line
  }
  RELOCO_NOINLINE void deliver_next() noexcept {
    handler_type handler = take_handler();
    handler(session_.next()); // nothing of *this after this line
  }

  const reactor_type &reactor_;
  const Stream &stream_;
  http2::session &session_;
  optional<duration> silence_;
  handler_type handler_{};
  optional<error> failure_{};
  bool begun_{false};
  bool reading_{false};
  bool writing_{false};
  bool leaving_{false};
  typename reactor_type::cancel_signal stop_; // destroyed after what waits for it
  typename Stream::read_operation read_;
  typename Stream::write_operation write_;
  typename reactor_type::completion ready_;
  typename reactor_type::timer timer_{};
};

template <typename Reactor, typename Stream>
http2_connection(const Reactor &, const Stream &, http2::session &) -> http2_connection<Stream>;

using http2_response = fetched_response;

/** @brief One request at a time. Stays where it is made; destroyed, it hears nothing, and the request is given up. */
template <typename Connection> class RELOCO_POINTER http2_fetch : public detail::http_fetch<Connection> {
public:
  explicit http2_fetch(const typename Connection::reactor_type &r RELOCO_LIFETIMEBOUND) noexcept
      : detail::http_fetch<Connection>(r) {}
};

/** @brief Sends requests on an `http2_connection` and waits for the responses. Stays where it is made, and may be
 * destroyed at any time, also by its handlers: requests that wait hear nothing then. */
template <typename Connection> class RELOCO_POINTER http2_client : public detail::http_requester<Connection> {
public:
  using fetch_operation = http2_fetch<Connection>;
  /** @brief Each request may take @p limit; nothing: as long as it takes. */
  explicit http2_client(Connection &connection RELOCO_LIFETIMEBOUND,
                        optional<duration> limit = duration::from_secs(60)) noexcept
      : detail::http_requester<Connection>(connection, limit) {}
};

} // namespace reloco::io
