// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http3.hpp
 * @brief HTTP/3 on a UDP socket: the `http3::session` of `http3.hpp` on a `quic_endpoint` (`io/quic.hpp`), for a server
 * or a client, and `http3_client`, which waits for whole responses.
 *
 * @code
 * // A server: all requests of one client, which `co_await udp.accept()` has given.
 * quic::connection c(quic::side::server, tls, streams.rooms(), http3::for_server(12), seed);    // with ALPN "h3"
 * http3::session session(c, memory.rooms());
 * io::http3_connection h3(udp, session, *first);
 * while (auto e = co_await h3.next()) {
 *   if (e->kind == http3::event_kind::request) {
 *     ok = h3.respond(e->stream, 200, headers, false);
 *     n = h3.write(e->stream, text, true);                       // the rest at the event `writable`
 *   }
 * }
 *
 * // A client: any number of these at the same time.
 * io::http3_connection h3(udp, session, server_address);         // with a connection of side::client
 * io::http3_client client(h3);
 * auto answer = co_await client.fetch({"GET", "/status", "example.org"}, {}, room);
 * if (answer && answer->status == 200) use(room.first(answer->size));
 * @endcode
 *
 * In C++17 `start_next` and `start_fetch` do the same with handlers. One reads the events: whoever calls `next`, or an
 * `http3_client`.
 */

#include "../detail/assert.hpp"
#include "../detail/compat.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../http3.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../net/address.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "detail/http_channel.hpp"
#include "detail/http_requester.hpp"
#include "quic.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail {
template <typename Session> struct http3_over_quic {
  using source = Session;
  static constexpr auto leaves = static_cast<std::uint64_t>(http3::reason::none);
  [[nodiscard]] static auto &quic(Session &s RELOCO_LIFETIMEBOUND) noexcept { return s.quic(); }
};
} // namespace detail

/** @brief Runs an `http3::session` whose connection has not begun. Stays where it is made, and may be destroyed at any
 * time, also by its handler; then the other side is told that this one goes. */
template <typename Session, typename Reactor>
class RELOCO_POINTER http3_connection final : private detail::quic_driver<Reactor, detail::http3_over_quic<Session>> {
  using driver = detail::quic_driver<Reactor, detail::http3_over_quic<Session>>;

public:
  using reactor_type = Reactor;
  using handler_type = inplace_function<void(result<http3::event>), RELOCO_IO_HANDLER_CAPACITY>;
  using stream_id = http3::stream_id;
  using request_head = http3::request_head;
  using event = http3::event;
  using event_kind = http3::event_kind;

  /** @brief A client's connection to @p server, which begins at once. */
  http3_connection(const quic_endpoint<Reactor> &endpoint RELOCO_LIFETIMEBOUND, Session &session RELOCO_LIFETIMEBOUND,
                   const reloco::net::socket_address &server) noexcept
      : driver(endpoint, session, server) {}
  /** @brief A server's connection with the client that `quic_endpoint::accept` gave. */
  http3_connection(const quic_endpoint<Reactor> &endpoint RELOCO_LIFETIMEBOUND, Session &session RELOCO_LIFETIMEBOUND,
                   const quic_incoming &first) noexcept
      : driver(endpoint, session, first) {}
  http3_connection(const http3_connection &) = delete;
  http3_connection &operator=(const http3_connection &) = delete;
  ~http3_connection() = default;

  using driver::reactor;

  /**
   * @brief Waits for what happens next. The event is good until the next call. An error is the last thing that comes:
   * one of `http3::session::next`, `connection_reset` after the event `closed`, or one of the socket.
   */
  template <typename Handler> void start_next(Handler &&handler) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<http3::event>>,
                  "io: the handler must be callable noexcept with result<http3::event>");
    RELOCO_ASSERT(!handler_, "io: operation started while the previous one is still running");
    handler_ = std::forward<Handler>(handler);
    this->wake(); // handlers never run in here
  }
#if RELOCO_HAS_COROUTINES
  /** @brief The same with co_await, which gives the result. */
  [[nodiscard]] auto next() noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<http3::event>(*this,
                                            [](http3_connection &c, auto handler) noexcept { c.start_next(handler); });
  }
#endif

  // Those of http3::session. What there is to send goes out once the reactor runs again.

  [[nodiscard]] result<stream_id> request(const http3::request_head &head, bool end) noexcept {
    const auto done = this->protocol().request(head, end);
    this->wake();
    return done;
  }
  [[nodiscard]] result<void> respond(stream_id id, unsigned status, span<const http::header> headers,
                                     bool end) noexcept {
    const auto done = this->protocol().respond(id, status, headers, end);
    this->wake();
    return done;
  }
  [[nodiscard]] result<std::size_t> write(stream_id id, span<const std::byte> data, bool end) noexcept {
    const auto done = this->protocol().write(id, data, end);
    this->wake();
    return done;
  }
  [[nodiscard]] result<void> finish(stream_id id, span<const http::header> trailers) noexcept {
    const auto done = this->protocol().finish(id, trailers);
    this->wake();
    return done;
  }
  [[nodiscard]] result<stream_id> push(stream_id request, const http3::request_head &head) noexcept {
    const auto done = this->protocol().push(request, head);
    this->wake();
    return done;
  }
  void allow_pushes(std::size_t at_once) noexcept {
    this->protocol().allow_pushes(at_once);
    this->wake();
  }
  [[nodiscard]] result<void> refuse_push(std::uint64_t push) noexcept {
    const auto done = this->protocol().refuse_push(push);
    this->wake();
    return done;
  }
  [[nodiscard]] result<void> prioritize(stream_id id, http::priority p) noexcept {
    const auto done = this->protocol().prioritize(id, p);
    this->wake();
    return done;
  }
  void reset(stream_id id, http3::reason why = http3::reason::cancelled) noexcept {
    this->protocol().reset(id, why);
    this->wake();
  }
  void pause(stream_id id) noexcept { this->protocol().pause(id); }
  void resume(stream_id id) noexcept {
    this->protocol().resume(id);
    this->wake();
  }
  void go_away() noexcept {
    this->protocol().go_away();
    this->wake();
  }
  /** @brief Ends everything. The event `closed` comes; whoever destroys this at once is heard only if nothing is lost.
   */
  void close(http3::reason why = http3::reason::none) noexcept {
    this->protocol().quic().close(static_cast<std::uint64_t>(why), reactor().now());
    this->wake();
  }
  [[nodiscard]] std::size_t open() noexcept { return this->protocol().open(); }

  /** @brief Whether an event is about the stream that it names. */
  [[nodiscard]] static bool is_about_request(const event &e) noexcept {
    return e.kind != event_kind::none && e.kind != event_kind::may_request && e.kind != event_kind::going_away &&
           e.kind != event_kind::closed && e.kind != event_kind::promise && (!e.push || e.stream != 0);
  }
  /** @brief Whether nothing was done for a request that ended so. */
  [[nodiscard]] static bool is_refused(const event &e) noexcept { return e.why == http3::reason::rejected; }

  /** @brief Ends everything, and forgets the handler; for a coroutine that is destroyed while it waits. */
  void abandon() noexcept {
    handler_ = handler_type{};
    close();
  }

private:
  void look() noexcept final {
    if (!handler_) {
      return;
    }
    handler_type handler = std::exchange(handler_, handler_type{});
    if (this->failure() || closed_) {
      handler(reloco::unexpected(this->failure().value_or(error{error::connection_reset}))); // may destroy this
      return;
    }
    bool wrong = false;
    {
      const result<http3::event> e = this->protocol().next(reactor().now());
      if (e && e->kind != http3::event_kind::none) {
        closed_ = e->kind == http3::event_kind::closed;
        handler(e); // nothing of *this after this line
        return;
      }
      wrong = !e;
    }
    this->pump(); // what the session has to say by itself, and why it ends
    if (wrong) {
      handler(this->protocol().next(reactor().now())); // says so again; may destroy this
      return;
    }
    handler_ = std::move(handler);
  }

  handler_type handler_{};
  bool closed_{false};
};

template <typename Reactor, typename Session>
http3_connection(const quic_endpoint<Reactor> &, Session &, const reloco::net::socket_address &)
    -> http3_connection<Session, Reactor>;
template <typename Reactor, typename Session>
http3_connection(const quic_endpoint<Reactor> &, Session &, const quic_incoming &)
    -> http3_connection<Session, Reactor>;

using http3_response = fetched_response;

/** @brief One request at a time. Stays where it is made; destroyed, it hears nothing, and the request is given up. */
template <typename Connection> class RELOCO_POINTER http3_fetch : public detail::http_fetch<Connection> {
public:
  explicit http3_fetch(const typename Connection::reactor_type &r RELOCO_LIFETIMEBOUND) noexcept
      : detail::http_fetch<Connection>(r) {}
};

/** @brief Sends requests on an `http3_connection` and waits for the responses. Stays where it is made, and may be
 * destroyed at any time, also by its handlers: requests that wait hear nothing then. */
template <typename Connection> class RELOCO_POINTER http3_client : public detail::http_requester<Connection> {
public:
  using fetch_operation = http3_fetch<Connection>;
  /** @brief Each request may take @p limit; nothing: as long as it takes. */
  explicit http3_client(Connection &connection RELOCO_LIFETIMEBOUND,
                        optional<duration> limit = duration::from_secs(60)) noexcept
      : detail::http_requester<Connection>(connection, limit) {}
};

} // namespace reloco::io
