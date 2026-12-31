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
#include "../optional_ref.hpp"
#include "../pin_list.hpp"
#include "../span.hpp"
#include "detail/http_channel.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#if RELOCO_HAS_COROUTINES
#include <coroutine>
#endif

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

/** @brief What came of a request; the body is in the room that was given for it. */
struct http2_response {
  unsigned status{0};
  std::size_t size{0};
};

template <typename Connection> class http2_client;

/** @brief One request at a time. Stays where it is made; destroyed, it hears nothing, and
 * the request is given up. */
template <typename Connection> class http2_fetch {
public:
  using reactor_type = typename Connection::reactor_type;
  using handler_type = inplace_function<void(result<http2_response>), RELOCO_IO_HANDLER_CAPACITY>;

  explicit http2_fetch(const reactor_type &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(r) {
    // The handler reaches this through a raw pointer, as its member holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and the timer dies with it, so its handler never runs on a dead one") {
      const detail::pinned_self<http2_fetch> self(this);
      timer_.on_expiry([self]() noexcept {
        self->give_up();
        self->finish(reloco::unexpected(error::timed_out));
      });
    }
  }
  http2_fetch(const http2_fetch &) = delete;
  http2_fetch &operator=(const http2_fetch &) = delete;
  ~http2_fetch() { give_up(); }

  [[nodiscard]] bool waits() const noexcept { return hook_.linked(); }

private:
  friend class http2_client<Connection>;

  /** @brief Tells the server so. While this is in the list the client lives, and so does its connection. */
  void give_up() noexcept {
    if (waits() && stream_ != 0 && connection_.has_value()) {
      connection_->reset(stream_);
    }
  }
  /** @brief Hands over what came of it, which may destroy this. */
  void finish(const result<http2_response> &r) noexcept {
    hook_.unlink();
    (void)timer_.cancel();
    handler_type handler = std::exchange(handler_, handler_type{});
    if (handler) {
      handler(r); // nothing of *this after this line
    }
  }

  const reactor_type &reactor_;
  optional<Connection &> connection_{};
  pin_list_hook hook_{};
  http2::stream_id stream_{0}; // 0: it was not sent yet
  http2::request_head head_{};
  span<const std::byte> body_{};
  std::size_t sent_{0};
  unsigned refused_{0};
  span<std::byte> room_{};
  http2_response got_{};
  handler_type handler_{};
  typename reactor_type::timer timer_{};
};

/** @brief Sends requests on an `http2_connection` and waits for the responses. Stays where it is made, and may be
 * destroyed at any time, also by its handlers: requests that wait hear nothing then. */
template <typename Connection> class RELOCO_POINTER http2_client {
public:
  using reactor_type = typename Connection::reactor_type;
  using fetch_operation = http2_fetch<Connection>;

  /** @brief Each request may take @p limit; nothing: as long as it takes. */
  explicit http2_client(Connection &connection RELOCO_LIFETIMEBOUND,
                        optional<duration> limit = duration::from_secs(60)) noexcept
      : connection_(connection), limit_(limit), ready_(connection.reactor()) {
    // The handlers reach this through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<http2_client> self(this);
      ready_.on_run([self]() noexcept { self->go_on(); });
    }
  }
  http2_client(const http2_client &) = delete;
  http2_client &operator=(const http2_client &) = delete;
  /** @brief The connection is of no use after that. */
  ~http2_client() {
    if (listening_) {
      connection_.abandon();
    }
  }

  /** @brief Why there are no responses any more, once that is so. */
  [[nodiscard]] optional<error> failure() const noexcept { return failure_; }

  /**
   * @brief Sends a request, with @p body if that is not empty, and gathers what comes in @p room. All of them have to
   * stay until then. Requests that have to wait for others are sent in their order.
   *
   * `message_too_large`: the room is too small; `try_again`: the server has done nothing, and it can be sent again;
   * `connection_reset`: it gave up. A status of 400 or more is no error.
   */
  template <typename Handler>
  void start_fetch(fetch_operation &op, const http2::request_head &head RELOCO_LIFETIME_CAPTURE_BY(op),
                   span<const std::byte> body RELOCO_LIFETIME_CAPTURE_BY(op),
                   span<std::byte> room RELOCO_LIFETIME_CAPTURE_BY(op), Handler &&handler) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<http2_response>>,
                  "io: the handler must be callable noexcept with result<http2_response>");
    RELOCO_ASSERT(!op.waits(), "io: operation started while the previous one is still running");
    op.connection_ = connection_;
    op.stream_ = 0;
    op.head_ = head;
    op.body_ = body;
    op.sent_ = 0;
    op.refused_ = 0;
    op.room_ = room;
    op.got_ = http2_response{};
    op.handler_ = std::forward<Handler>(handler);
    fetches_.push_back(op);
    if (limit_.has_value()) {
      op.timer_.start_after(op.reactor_, *limit_);
    }
    (void)ready_.post(); // handlers never run in here
  }
#if RELOCO_HAS_COROUTINES
  /** @brief The same with co_await, which gives the result. */
  [[nodiscard]] auto fetch(const http2::request_head &head RELOCO_LIFETIMEBOUND,
                           span<const std::byte> body RELOCO_LIFETIMEBOUND,
                           span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept {
    return awaiter(*this, head, body, room);
  }
#endif

private:
#if RELOCO_HAS_COROUTINES
  class [[nodiscard]] awaiter {
  public:
    awaiter(http2_client &client RELOCO_LIFETIMEBOUND, const http2::request_head &head RELOCO_LIFETIMEBOUND,
            span<const std::byte> body RELOCO_LIFETIMEBOUND, span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept
        : op_(client.connection_.reactor()) {
      RELOCO_UNSAFE("this does not move (it is made where it stays), and op_, which holds the handler, dies with it") {
        const detail::pinned_self<awaiter> self(this);
        client.start_fetch(op_, head, body, room, [self](result<http2_response> r) noexcept { self->finish(r); });
      }
    }
    awaiter(const awaiter &) = delete;
    awaiter &operator=(const awaiter &) = delete;
    ~awaiter() = default;

    [[nodiscard]] bool await_ready() const noexcept { return outcome_.has_value(); }
    void await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { waiting_ = h; }
    [[nodiscard]] result<http2_response> await_resume() const noexcept {
      return outcome_.has_value() ? *outcome_ : result<http2_response>(reloco::unexpected(error::invalid_state));
    }

  private:
    void finish(const result<http2_response> &r) noexcept {
      outcome_ = r;
      if (const auto h = std::exchange(waiting_, {})) {
        h.resume(); // nothing of *this after this line
      }
    }
    fetch_operation op_;
    optional<result<http2_response>> outcome_{};
    std::coroutine_handle<> waiting_{};
  };
#endif

  /** @brief Sends what waits, and listens. Only runs from the reactor. */
  void go_on() noexcept {
    if (failure_.has_value()) {
      if (const optional<fetch_operation &> op = fetches_.front()) {
        (void)ready_.post();
        op->finish(reloco::unexpected(*failure_));
      }
      return;
    }
    if (!send_waiting()) {
      return; // *this may be gone
    }
    if (!listening_ && fetches_.front()) {
      listening_ = true;
      RELOCO_UNSAFE("this does not move, and the destructor takes the handler back") {
        const detail::pinned_self<http2_client> self(this);
        connection_.start_next([self](const result<http2::event> &e) noexcept { self->heard(e); });
      }
    }
  }
  /** @brief False if one could not be sent, and was told so. */
  [[nodiscard]] RELOCO_NOINLINE bool send_waiting() noexcept {
    for (optional<fetch_operation &> op = fetches_.front(); op; op = fetches_.next(*op)) {
      if (op->stream_ != 0) {
        continue;
      }
      const auto id = connection_.request(op->head_, op->body_.empty());
      if (!id && id.error() == error::busy) {
        return true;
      }
      if (!id) {
        (void)ready_.post();
        op->finish(reloco::unexpected(id.error()));
        return false;
      }
      op->stream_ = *id;
      send_body(*op);
    }
    return true;
  }
  void send_body(fetch_operation &op) noexcept {
    if (op.sent_ != op.body_.size()) {
      const auto n = connection_.write(op.stream_, op.body_.subspan(op.sent_), true);
      op.sent_ += n ? *n : 0; // an error comes as an event
    }
  }
  void heard(const result<http2::event> &e) noexcept {
    listening_ = false;
    (void)ready_.post(); // for what comes next, unless a handler destroys this
    if (!e) {
      failure_ = e.error();
      return;
    }
    leaving_ = leaving_ || e->kind == http2::event_kind::going_away;
    optional<fetch_operation &> op = fetches_.front();
    while (op && (op->stream_ != e->stream || e->stream == 0)) {
      op = fetches_.next(*op);
    }
    if (op) {
      take(*op, *e);
    } else if (e->stream != 0 && !e->end) {
      connection_.reset(e->stream); // nobody waits for it any more
    }
  }
  RELOCO_NOINLINE void take(fetch_operation &op, const http2::event &e) noexcept {
    switch (e.kind) {
    case http2::event_kind::response:
      op.got_.status = e.status;
      break;
    case http2::event_kind::data:
      if (e.data.size() > op.room_.size() - op.got_.size) {
        connection_.reset(e.stream);
        op.finish(reloco::unexpected(error::message_too_large));
        return;
      }
      op.room_.subspan(op.got_.size).first(e.data.size()).copy_from(e.data);
      op.got_.size += e.data.size();
      break;
    case http2::event_kind::writable:
      send_body(op);
      break;
    case http2::event_kind::reset:
      if (e.why == http2::reason::refused && !leaving_ && ++op.refused_ < 5) {
        op.stream_ = 0; // the server has done nothing yet, mostly as there were too many, so this one waits again
        op.sent_ = 0;
        op.got_ = http2_response{};
        return;
      }
      op.finish(reloco::unexpected(e.why == http2::reason::refused ? error::try_again : error::connection_reset));
      return;
    default:
      break;
    }
    if (e.end) {
      const http2_response got = op.got_;
      op.finish(got); // nothing of *this after this line
    }
  }

  Connection &connection_;
  optional<duration> limit_;
  optional<error> failure_{};
  bool listening_{false};
  bool leaving_{false}; // the server is
  pin_list<fetch_operation, &fetch_operation::hook_> fetches_{};
  typename reactor_type::completion ready_;
};

} // namespace reloco::io
