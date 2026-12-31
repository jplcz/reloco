// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http_server.hpp
 * @brief An HTTP/1.1 server: `http_server_connection` answers the requests of one connection, `serve_http` accepts
 * connections and runs them, and `http_router` picks a handler by method and path.
 *
 * @code
 * using connection = io::http_connection_of<io::reactor>;
 *
 * reloco::task<void> get_user(connection &c, const http::path_params &params) {
 *   const reloco::string_view id = *params.find("id");
 *   co_await co_await c.respond(200, {{{"Content-Type", "text/plain"}}}, id.as_bytes());
 * }
 *
 * io::http_router<connection> routes;
 * RELOCO_CO_TRY(routes.add("GET", "/users/:id", get_user));
 * auto ended = co_await io::serve_http(r, listener, io::http_server_options{}, routes, shutdown);
 * @endcode
 *
 * It keeps connections alive, limits heads, bodies, waiting times and the number of connections, answers malformed
 * requests itself, and lets requests that have begun finish when `shutdown` is emitted. There is no TLS here:
 * `run_http_session` serves any stream (`stream.hpp`), so an encrypted one works, too.
 *
 * In C++17 the `start_` functions of `http_server_connection` do the same with handlers, `void(result<T>) noexcept`.
 */

#include "detail/http_channel.hpp"

#include "../civil_time.hpp"
#include "../http_router.hpp"
#include "../int_ops.hpp"
#include "server.hpp"

#include <initializer_list>

namespace reloco::io {

/** @brief The limits of an HTTP server. */
struct http_server_options {
  std::size_t max_head{8192};                           ///< Of a request, in bytes; answered with 431 beyond.
  std::size_t max_response_head{4096};                  ///< `respond` fails with `capacity_exceeded` beyond.
  std::uint64_t max_body{std::uint64_t{1024} * 1024};   ///< Of a request; 413. See also `set_max_body`.
  optional<duration> idle{duration::from_secs(60)};     ///< For the next request's head to be complete.
  optional<duration> progress{duration::from_secs(30)}; ///< For each piece of a body, and each write.
#if RELOCO_IO_HAS_SOCKETS
  server_options connections{}; ///< Of `serve_http`.
#endif
};

/** @brief The status that says what @p e means to a client: 500 for what is the server's own business. */
[[nodiscard]] constexpr unsigned http_status_of(error e) noexcept {
  switch (e) {
  case error::bad_message:
  case error::invalid_argument:
  case error::out_of_bounds:
    return 400;
  case error::permission_denied:
    return 403;
  case error::not_found:
    return 404;
  case error::timed_out:
    return 408;
  case error::message_too_large:
    return 413;
  case error::unsupported_operation:
    return 501;
  case error::protocol_not_supported:
    return 505;
  default:
    return 500;
  }
}

/**
 * @brief The server's side of an HTTP connection on @p Stream: one request after another.
 *
 * `next` reads the head of a request, `read_body` or `read_all` its body, and `respond` answers it; what a handler
 * leaves out, `next` makes up for: it skips the rest of the body, and sends an error if there was no response. One
 * operation at a time. The request is valid until `next` is called again.
 */
template <typename Stream, std::size_t MaxHeaders = 64>
class RELOCO_OWNER http_server_connection : public detail::http_message_io<Stream, MaxHeaders> {
  using base = detail::http_message_io<Stream, MaxHeaders>;
  using typename base::sending;
  using bool_handler = inplace_function<void(result<bool>), RELOCO_IO_HANDLER_CAPACITY>;

public:
  using typename base::cancel_signal;
  using typename base::reactor_type;

  /** @brief @p closing ends it between two requests, and @p stop at once; both may be left out. */
  explicit http_server_connection(const http_server_options &options,
                                  optional<const cancel_signal &> closing RELOCO_LIFETIMEBOUND = nullopt,
                                  optional<const cancel_signal &> stop RELOCO_LIFETIMEBOUND = nullopt) noexcept
      : base(stop.as_ptr()), closing_(closing.as_ptr()), idle_limit_(options.idle), body_limit_(options.max_body),
        max_head_(options.max_head), max_out_(options.max_response_head) {
    this->progress_limit_ = options.progress;
  }

  /** @brief Allocates its buffers, with room for the longest heads. */
  [[nodiscard]] result<void> open(const reactor_type &r RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                  const Stream &s RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                  allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS = default_allocator()) noexcept {
    return this->open_io(r, s, max_head_, max_out_, alloc);
  }

  /** @brief The request being answered. */
  [[nodiscard]] const http::request_head &request() const noexcept RELOCO_LIFETIMEBOUND { return request_; }
  /** @brief A response was begun for it. */
  [[nodiscard]] bool responded() const noexcept { return responded_; }
  /** @brief Closes the connection after this request, and says so if the response is not begun yet. */
  void close_after() noexcept { keep_ = false; }
  /** @brief If there is no response when `next` is called, sends one with the status `http_status_of(e)`. */
  void fail(error e) noexcept { this->failure_ = e; }

  /**
   * @brief Finishes the last request, and waits for the next one: true with a new `request()`, false once the
   * connection has ended. An error for a request that made no sense, which it has answered, or a broken connection.
   */
  template <typename Handler>
  void start_next(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    on_next_ = std::forward<Handler>(handler);
    go_on();
  }

  /**
   * @brief Answers with @p status, @p headers and @p body, which are borrowed until the handler runs. `Content-Length`,
   * `Date` and what keeps the connection alive or closes it are added; `invalid_argument` if @p headers has a
   * `Content-Length` or `Transfer-Encoding`. The answer to HEAD goes without the body.
   */
  template <typename Handler>
  void start_respond(unsigned status, span<const http::header> headers,
                     span<const std::byte> body RELOCO_LIFETIME_CAPTURE_BY_THIS,
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    this->on_void_ = std::forward<Handler>(handler);
    respond_whole(status, headers, body);
  }

  /** @brief Begins a response whose body follows with `start_write` and `start_finish`: of @p length bytes, or as many
   * as come. */
  template <typename Handler>
  void start_response(unsigned status, span<const http::header> headers, optional<std::uint64_t> length,
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    this->on_void_ = std::forward<Handler>(handler);
    const auto way = base::way_to_send(length, request_.version);
    const result<std::size_t> size = write_head(status, headers, way, length.value_or(0));
    if (!size) {
      this->fail_void(size.error());
      return;
    }
    this->sending_ = way;
    this->left_ = length.value_or(0);
    this->send(*size, {});
  }

#if RELOCO_HAS_COROUTINES
  // The same with co_await, which gives the result<T>. (`write`, `finish` and the reading ones, too.)

  [[nodiscard]] auto next() noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<bool>(*this,
                                    [](http_server_connection &c, auto handler) noexcept { c.start_next(handler); });
  }
  /** @brief Yields a `span<const std::byte>`. */
  [[nodiscard]] auto read_body() noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<span<const std::byte>>(
        *this, [](http_server_connection &c, auto handler) noexcept { c.start_read_body(handler); });
  }
  [[nodiscard]] auto read_all(vector<std::byte> &into RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(
        *this, [&into](http_server_connection &c, auto handler) noexcept { c.start_read_all(into, handler); });
  }
  [[nodiscard]] auto respond(unsigned status, span<const http::header> headers RELOCO_LIFETIMEBOUND = {},
                             span<const std::byte> body RELOCO_LIFETIMEBOUND = {}) noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(*this, [=](http_server_connection &c, auto handler) noexcept {
      c.start_respond(status, headers, body, handler);
    });
  }
  /** @brief A response with one header, `Content-Type`. */
  [[nodiscard]] auto respond(unsigned status, string_view content_type RELOCO_LIFETIMEBOUND,
                             string_view body RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(*this, [=](http_server_connection &c, auto handler) noexcept {
      const array<http::header, 1> type{{{string_view("Content-Type"), content_type}}};
      c.start_respond(status, type.as_span(), body.as_bytes(), handler); // copies the headers before it returns
    });
  }
  [[nodiscard]] auto begin_response(unsigned status, span<const http::header> headers RELOCO_LIFETIMEBOUND = {},
                                    optional<std::uint64_t> length = nullopt) noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(*this, [=](http_server_connection &c, auto handler) noexcept {
      c.start_response(status, headers, length, handler);
    });
  }
  [[nodiscard]] auto write(span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(
        *this, [data](http_server_connection &c, auto handler) noexcept { c.start_write(data, handler); });
  }
  [[nodiscard]] auto finish() noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(*this,
                                    [](http_server_connection &c, auto handler) noexcept { c.start_finish(handler); });
  }
#endif

private:
  using self_type = detail::pinned_self<http_server_connection>;
  using progress = result<detail::http_progress>;
  static constexpr std::uint64_t most_skipped = std::uint64_t{256} * 1024;

  [[nodiscard]] bool closing() const noexcept {
    RELOCO_UNSAFE("closing_ is null or the constructor's signal, which outlives this") {
      return closing_ && closing_->emitted();
    }
  }

  // ---- between two requests: go_on() decides what is next, and each step comes back to it ----

  void go_on() noexcept {
    if (ended_) {
      end();
    } else if (in_request_ && !responded_ && !this->write_failed_) {
      keep_ = keep_ && !this->broken_;
      then_go_on();
      respond_whole(http_status_of(this->failure_.value_or(error::io_error)), {}, {});
    } else if (this->write_failed_ || this->sending_ != sending::nothing || switched_) {
      end(); // a response that is cut off must look like one; after a switch, the stream is the caller's
    } else if (keep_ && !this->broken_ && !this->decoder_.ended() && !this->owes_continue_ && skipped_ < most_skipped) {
      skip_part();
    } else if (!keep_ || this->broken_ || !this->decoder_.ended() || closing()) {
      close();
    } else {
      in_request_ = false;
      RELOCO_UNSAFE("a connection does not move, and channel_ dies with it, so its handler never runs on a dead one") {
        const self_type self(this);
        this->channel_->read_head(idle_limit_, closing_ ? closing_ : this->cancel_,
                                  [self](const progress &p) noexcept { self->got_head(p); });
      }
    }
  }

  /** @brief Has `go_on` called when what is being sent is. */
  void then_go_on() noexcept {
    RELOCO_UNSAFE("as in go_on()") {
      const self_type self(this);
      this->on_void_ = [self](const result<void> &) noexcept { self->go_on(); };
    }
  }

  /** @brief Reads what the handler has left of the body. */
  void skip_part() noexcept {
    RELOCO_UNSAFE("as in go_on()") {
      const self_type self(this);
      this->channel_->read_body(this->decoder_, this->progress_limit_, this->cancel_,
                                [self](const progress &p) noexcept {
                                  self->skipped_ += p && p->has_value() ? (*p)->size() : 0U;
                                  self->broken_ = self->broken_ || !p;
                                  self->go_on();
                                });
    }
  }

  void got_head(const progress &p) noexcept {
    if (!p) {
      // Shutting down, or idle for too long, ends it quietly.
      if (p.error() == error::operation_canceled || (p.error() == error::timed_out && this->in_->buffered().empty())) {
        close();
      } else {
        refuse(p.error());
      }
      return;
    }
    if (!p->has_value()) {
      end();
      return;
    }
    begin_request();
    if (const result<void> r = take_head(**p); !r) {
      refuse(r.error());
      return;
    }
    bool_handler handler = std::exchange(on_next_, bool_handler{});
    handler(true); // nothing of *this after this line
  }

  void begin_request() noexcept {
    in_request_ = true;
    responded_ = false;
    skipped_ = 0;
    request_ = http::request_head();
    this->max_body_ = body_limit_;
    this->failure_ = nullopt;
    this->owes_chunk_end_ = false;
    this->owes_continue_ = false;
    this->mute_ = false;
  }

  [[nodiscard]] result<void> take_head(span<const std::byte> bytes) noexcept {
    const auto head = this->keep_head(bytes);
    if (!head) {
      return reloco::unexpected(head.error());
    }
    RELOCO_UNSAFE("request_ and storage_ view head_, which the next head replaces together with them") {
      const auto request = http::parse_request(*head, this->storage_.as_span());
      if (!request) {
        return reloco::unexpected(request.error());
      }
      request_ = *request;
    }
    const auto framing = http::framing_of(request_);
    if (!framing) {
      return reloco::unexpected(framing.error());
    }
    this->expect_body(*framing);
    keep_ = http::keeps_alive(request_.version, request_.headers);
    this->owes_continue_ = http::expects_continue(request_) && !this->decoder_.ended();
    this->mute_ = request_.method == string_view("HEAD");
    return {};
  }

  /** @brief Answers what is not a request, and ends the connection with @p e. */
  void refuse(error e) noexcept {
    outcome_ = reloco::unexpected(e);
    const bool heard = e == error::bad_message || e == error::unsupported_operation || e == error::timed_out ||
                       e == error::protocol_not_supported || e == error::capacity_exceeded;
    if (!heard) {
      end(); // the stream has failed
      return;
    }
    begin_request();
    keep_ = false;
    this->broken_ = true; // what follows is not a request either
    then_go_on();
    respond_whole(e == error::capacity_exceeded ? 431U : http_status_of(e), {}, {});
  }

  /** @brief Tells the client that nothing more comes. If it may still be sending, reads that for a while: closing at
   * once could take back the last response. */
  void close() noexcept {
    ended_ = true;
    RELOCO_UNSAFE("as in go_on()") {
      const self_type self(this);
      this->channel_->finish(this->broken_ || !this->decoder_.ended(), duration::from_secs(2), this->cancel_,
                             [self](const progress &) noexcept { self->tell_end(); });
    }
  }

  void end() noexcept {
    ended_ = true;
    RELOCO_UNSAFE("as in go_on()") {
      const self_type self(this);
      this->channel_->report(detail::http_progress(), [self](const progress &) noexcept { self->tell_end(); });
    }
  }
  /** @brief Nothing of *this is touched after the handler is called. */
  void tell_end() noexcept {
    in_request_ = false;
    bool_handler handler = std::exchange(on_next_, bool_handler{});
    const result<bool> outcome = std::exchange(outcome_, result<bool>(false));
    handler(outcome);
  }

  // ---- responses ----

  void respond_whole(unsigned status, span<const http::header> headers,
                     span<const std::byte> body RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    const result<std::size_t> size = write_head(status, headers, sending::sized, body.size());
    if (!size) {
      this->fail_void(size.error());
      return;
    }
    this->send(*size, this->mute_ ? span<const std::byte>() : body);
  }

  /** @brief Puts the head of a response into `out_`: its size. Nothing is changed if it fails. */
  [[nodiscard]] result<std::size_t> write_head(unsigned status, span<const http::header> headers, sending way,
                                               std::uint64_t length) noexcept {
    const http::header_list given(headers);
    if (!in_request_ || responded_) {
      return reloco::unexpected(error::invalid_state);
    }
    if (given.count(string_view("content-length")) != 0 || given.count(string_view("transfer-encoding")) != 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    const bool no_body = status < 200 || status == 204 || status == 304;
    if (no_body && (length != 0 || way != sending::sized)) {
      return reloco::unexpected(error::invalid_argument);
    }
    const bool keep = keep_ && way != sending::until_closed && !closing() &&
                      !given.has_token(string_view("connection"), string_view("close"));
    http::head_writer w(span<std::byte>(this->out_));
    w.response(status);
#if __STDC_HOSTED__ && !defined(RELOCO_KERNEL) && defined(TIME_UTC)
    if (given.count(string_view("date")) == 0) {
      if (const auto now = civil_time::now()) {
        const auto text = now->to_http_date();
        w.header(string_view("Date"), text.view());
      }
    }
#endif
    for (const http::header &h : headers) {
      w.header(h.name, h.value);
    }
    if (way == sending::chunked) {
      w.header(string_view("Transfer-Encoding"), string_view("chunked"));
    } else if (way == sending::sized && !no_body) {
      w.header(string_view("Content-Length"), length);
    }
    if (given.count(string_view("connection")) == 0) {
      if (!keep) {
        w.header(string_view("Connection"), string_view("close"));
      } else if (request_.version == http::version::http_1_0) {
        w.header(string_view("Connection"), string_view("keep-alive"));
      }
    }
    const auto head = w.finish();
    if (!head) {
      return reloco::unexpected(head.error());
    }
    keep_ = keep;
    responded_ = status >= 200 || status == 101; // others only announce the response
    switched_ = status == 101;
    return head->size();
  }

  RELOCO_UNSAFE("views into head_, as storage_")
  http::request_head request_{};
  bool_handler on_next_{};
  result<bool> outcome_{false};
  typename base::cancel_ptr closing_;
  optional<duration> idle_limit_;
  std::uint64_t body_limit_;
  std::uint64_t skipped_{0};
  std::size_t max_head_;
  std::size_t max_out_;
  bool in_request_{false};
  bool responded_{false};
  bool keep_{true};
  bool switched_{false};
  bool ended_{false};
};

} // namespace reloco::io

namespace reloco {
template <typename Stream, std::size_t MaxHeaders>
struct RELOCO_UNSAFE("its channel is Send, its own fields are touched by one operation at a time, which the channel "
                     "orders, the views among them are of its own heap memory, and its signals are Sync")
    is_send<io::http_server_connection<Stream, MaxHeaders>> : is_send<io::detail::http_channel<Stream>> {};
} // namespace reloco

#if RELOCO_IO_HAS_SOCKETS
namespace reloco::io {
/** @brief What `serve_http` gives its handler on @p Reactor. */
template <typename Reactor, typename Socket = reloco::net::tcp_stream>
using http_connection_of = http_server_connection<socket_stream<Reactor, Socket>>;
} // namespace reloco::io
#endif

#if RELOCO_HAS_COROUTINES && RELOCO_IO_HAS_SOCKETS

namespace reloco::io {

/**
 * @brief A handler that calls the first of its routes for a request's method and path (`match_path`), or answers with
 * 404, or with 405 if only the method is wrong. A GET route also answers HEAD.
 */
template <typename Connection> class RELOCO_OWNER http_router {
public:
  using task_type = reloco::task<void, !handlers_cross_threads<typename Connection::reactor_type>>;
  explicit http_router(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept : routes_(alloc) {}

  /** @brief Adds a route. @p handler is a coroutine `task(Connection &, const http::path_params &)`; @p method and
   * @p pattern are borrowed, usually literals. */
  template <typename Handler>
  [[nodiscard]] result<void> add(string_view method RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                 string_view pattern RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler &&handler) noexcept {
    return routes_.try_push_back(route{method, pattern,
                                       [serve_route = std::decay_t<Handler>(std::forward<Handler>(handler))](
                                           Connection &c, const http::path_params &params, optional<task_type> &out) {
                                         out.emplace(serve_route(c, params));
                                       }});
  }

  task_type operator()(Connection &c) const {
    http::path_params params;
    allowed_methods allowed;
    const std::size_t at = find(c.request(), params, allowed);
    if (at != routes_.size()) {
      co_await co_await call(at, c, params);
    } else if (allowed.size == 0) {
      co_await co_await c.respond(404);
    } else {
      const array<http::header, 1> allow{{{string_view("Allow"), allowed.view()}}};
      co_await co_await c.respond(405, allow.as_span());
    }
  }

private:
  /** @brief Calls a handler. Not one that returns the task: only a coroutine may do that. */
  using maker =
      inplace_function<void(Connection &, const http::path_params &, optional<task_type> &), 4 * sizeof(void *)>;
  struct route {
    string_view method;
    string_view pattern;
    RELOCO_UNSAFE("only called, on several threads at once under a multi-threaded reactor: add() requires a Send "
                  "handler, whose shared state is its own to guard")
    mutable maker make;
  };
  struct allowed_methods {
    array<char, 128> text{};
    std::size_t size{0};
    void add(string_view part) noexcept {
      std::copy(part.begin(), part.end(), text.as_span().subspan(size).begin());
      size += part.size();
    }
    [[nodiscard]] string_view view() const noexcept RELOCO_LIFETIMEBOUND {
      return string_view(span<const char>(text.as_span()).first(size));
    }
  };

  /** @brief The index of the route for @p request, or how many there are: then @p allowed has the methods of those that
   * have its path. */
  [[nodiscard]] std::size_t find(const http::request_head &request, http::path_params &params,
                                 allowed_methods &allowed) const noexcept {
    const string_view path = http::path_of(request.target);
    for (std::size_t i = 0; i < routes_.size(); ++i) {
      const route &r = routes_[i];
      if (!http::match_path(r.pattern, path, params)) {
        continue;
      }
      if (r.method == request.method || (r.method == string_view("GET") && request.method == string_view("HEAD"))) {
        return i;
      }
      if (saturating_sum(allowed.size, r.method.size(), 2U) <= allowed.text.size()) {
        allowed.add(string_view(allowed.size == 0 ? "" : ", "));
        allowed.add(r.method);
      }
    }
    return routes_.size();
  }
  RELOCO_CORO_WRAPPER task_type call(std::size_t at, Connection &c, const http::path_params &params) const {
    optional<task_type> made;
    routes_[at].make(c, params, made);
    return std::move(*made);
  }

  vector<route> routes_;
};

/**
 * @brief Runs one connection on any stream until it ends: calls `handler(connection)` for each request, whose task's
 * error, if it ends with one before it has responded, chooses the status (`http_status_of`).
 */
template <typename Stream, typename Handler>
reloco::task<void, !handlers_cross_threads<typename Stream::reactor_type>>
run_http_session(const typename Stream::reactor_type &r, const Stream &stream, const http_server_options &options,
                 const Handler &handler, server_signals<typename Stream::reactor_type> signals,
                 allocator_ref alloc = default_allocator()) {
  http_server_connection<Stream> c(options, signals.closing(), signals.stop());
  if (auto opened = c.open(r, stream, alloc); !opened) {
    co_await result<void>(reloco::unexpected(opened.error()));
  }
  for (;;) {
    const result<bool> more = co_await c.next();
    if (!more) {
      co_await result<void>(reloco::unexpected(more.error()));
    }
    if (!*more) {
      co_return;
    }
    if (const result<void> done = co_await handler(c); !done) {
      c.fail(done.error());
    }
  }
}

namespace detail {
template <typename Reactor, typename Peer, typename Handler>
reloco::task<void, !handlers_cross_threads<Reactor>>
serve_http_connection(const Reactor &r, Peer peer, const http_server_options &options, const Handler &handler,
                      server_signals<Reactor> signals, allocator_ref alloc) {
  if constexpr (std::is_same_v<Peer, reloco::net::tcp_connection>) {
    (void)peer.stream.set_nodelay(true); // responses are written whole
    const socket_stream<Reactor, reloco::net::tcp_stream> stream(peer.stream);
    co_await co_await run_http_session(r, stream, options, handler, signals, alloc);
  } else {
    const socket_stream<Reactor, Peer> stream(peer);
    co_await co_await run_http_session(r, stream, options, handler, signals, alloc);
  }
}
} // namespace detail

/**
 * @brief Serves HTTP to the connections of @p on, a `tcp_listener` or `unix_listener`, until @p shutdown is emitted:
 * `serve` with `run_http_session`. @p handler is an `http_router`, or a coroutine `task(http_connection_of<Reactor>
 * &)`; it is called for several connections at once. On a shutdown, requests that have begun may finish within
 * `options.connections.grace`. The buffers of the connections are from @p alloc.
 */
template <typename Reactor, typename Listener, typename Handler>
reloco::task<void> serve_http(const Reactor &r, const Listener &on, http_server_options options, const Handler &handler,
                              const typename Reactor::cancel_signal &shutdown,
                              allocator_ref alloc = default_allocator()) {
  co_await co_await serve(
      r, on, options.connections,
      [&r, &options, &handler, alloc](auto peer, server_signals<Reactor> signals)
          -> reloco::task<void, !handlers_cross_threads<Reactor>> { // serve() keeps this lambda as long as its tasks
        co_await co_await detail::serve_http_connection(r, std::move(peer), options, handler, signals, alloc);
      },
      shutdown);
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES && RELOCO_IO_HAS_SOCKETS
