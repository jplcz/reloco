// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sse.hpp
 * @brief Server-sent events (`sse.hpp`) on the connections of `http_client.hpp` and `http_server.hpp`.
 *
 * @code
 * // the server, in a handler
 * reloco::array<char, 1024> room;
 * co_await co_await c.begin_response(200, io::sse_headers.as_span());
 * for (;;) {
 *   auto event = co_await next_measurement();                           // a reloco::sse_event
 *   co_await co_await c.write(co_await reloco::write_sse_event(room.as_span(), event));
 * }                                                                     // or c.write(sse_comment.as_bytes())
 *
 * // the client
 * co_await co_await c.send("GET", host, "/events", accept);             // Accept: text/event-stream
 * co_await co_await c.receive();
 * if (!io::is_sse(c.response())) co_return error::bad_message;
 * reloco::sse_parser parser(room.as_span());
 * io::sse_reader events(r, c, parser);
 * while (auto e = co_await co_await events.next()) use(e->type, e->data);
 * @endcode
 *
 * In C++17, `start_response` and `start_write` of the server do the same, and `start_next` of the reader, with
 * handlers.
 *
 * - Two limits of `http_connection_options` have to fit: `progress` is how long there may be silence, longer than the
 *   time between two comments of the server, and `max_body` how much comes in all before the client must connect again.
 * - After the end, or an error of the connection, the client waits for `parser.retry()` and connects again, with
 *   `parser.last_id()` as the header `Last-Event-ID`: make another `sse_reader`
 *   with the same parser.
 */

#include "../array.hpp"
#include "../detail/assert.hpp"
#include "../detail/compat.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../http.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../sse.hpp"
#include "../string_view.hpp"
#include "detail/http_channel.hpp"
#include "detail/post_operation.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

/** @brief What the response of a server needs. */
inline constexpr array<http::header, 2> sse_headers{
    {{string_view("Content-Type"), sse_content_type}, {string_view("Cache-Control"), string_view("no-store")}}};

/** @brief Whether the server answers with events. If not, a client should not try again. */
[[nodiscard]] inline bool is_sse(const http::response_head &response) noexcept {
  const auto type = response.headers.find(string_view("content-type"));
  if (response.status != 200 || !type.has_value()) {
    return false;
  }
  const string_view name = type->substr(0, std::min(type->find(';'), type->size()));
  return name.trim_ascii_end().eq_ignore_ascii_case(sse_content_type);
}

/** @brief Reads the events of the response that @p Connection, an `http_client_connection`, has received. One
 * operation at a time, and none of the connection's own meanwhile. */
template <typename Connection> class RELOCO_POINTER sse_reader {
public:
  using reactor_type = typename Connection::reactor_type;
  using handler_type = inplace_function<void(result<optional<sse_event>>), RELOCO_IO_HANDLER_CAPACITY>;

  sse_reader(const reactor_type &r RELOCO_LIFETIMEBOUND, Connection &c RELOCO_LIFETIMEBOUND,
             sse_parser &parser RELOCO_LIFETIMEBOUND) noexcept
      : connection_(c), parser_(parser), ready_(r) {
    parser.restart();
  }
  sse_reader(const sse_reader &) = delete;
  sse_reader &operator=(const sse_reader &) = delete;
  /** @brief The handler does not run. If the reader was waiting, the connection cannot be used any more. */
  ~sse_reader() {
    if (reading_) {
      connection_.abandon();
    }
  }

  /**
   * @brief Waits for the next event, which is valid until the next call; nothing if the response has ended.
   * `message_too_large` for an event that has no room: the next call goes on after it. Any other error is one of the
   * connection.
   */
  template <typename Handler>
  void start_next(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<optional<sse_event>>>,
                  "io: the handler must be callable noexcept with result<optional<sse_event>>");
    RELOCO_ASSERT(!handler_, "io: operation started while the previous one is still running");
    handler_ = std::forward<Handler>(handler);
    if (left_.empty()) {
      read();
      return;
    }
    RELOCO_UNSAFE("a reader does not move, and ready_ dies with it, so its handler never runs on a dead one") {
      const detail::pinned_self<sse_reader> self(this);
      ready_.start({}, [self](result<void>) noexcept { self->go_on(); }); // handlers never run in here
    }
  }

#if RELOCO_HAS_COROUTINES
  /** @brief The same with co_await, which gives the result. */
  [[nodiscard]] auto next() noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<optional<sse_event>>(*this,
                                                   [](sse_reader &r, auto handler) noexcept { r.start_next(handler); });
  }
#endif

  /** @brief Stops the connection for good; for a coroutine that is destroyed while it waits. */
  void abandon() noexcept {
    connection_.abandon();
    reading_ = false;
    handler_ = handler_type{};
  }

private:
  void read() noexcept {
    reading_ = true;
    RELOCO_UNSAFE(
        "a reader does not move, and its destructor takes back the handler that the connection holds, so that "
        "never runs on a dead one") {
      const detail::pinned_self<sse_reader> self(this);
      connection_.start_read_body([self](const result<span<const std::byte>> &part) noexcept { self->got(part); });
    }
  }
  void got(const result<span<const std::byte>> &part) noexcept {
    reading_ = false;
    if (!part || part->empty()) {
      end(part ? optional<error>() : optional<error>(part.error()));
      return;
    }
    RELOCO_UNSAFE("the connection keeps these bytes until it is asked for the next, which happens when all are used") {
      left_ = *reloco::unsafe_unbound(std::addressof(*part));
    }
    go_on();
  }
  /** @brief An event of what is there, or more from the connection. */
  RELOCO_NOINLINE void go_on() noexcept {
    if (!handler_) {
      return; // abandoned
    }
    const result<optional<sse_event>> event = parser_.next(left_);
    if (event && !event->has_value()) {
      read();
      return;
    }
    handler_type handler = std::exchange(handler_, handler_type{});
    handler(event); // nothing of *this after this line
  }
  RELOCO_NOINLINE void end(optional<error> failure) noexcept {
    handler_type handler = std::exchange(handler_, handler_type{});
    if (failure.has_value()) {
      handler(reloco::unexpected(*failure));
    } else {
      handler(optional<sse_event>());
    }
  }

  Connection &connection_;
  sse_parser &parser_;
  span<const std::byte> left_{};
  handler_type handler_{};
  bool reading_{false};
  detail::post_operation<reactor_type> ready_;
};

} // namespace reloco::io

namespace reloco {
template <typename Connection>
struct RELOCO_UNSAFE("borrows of a connection, which is Send, and of a parser, that nothing else uses meanwhile; the "
                     "handler is Send (start_next requires it)")
    is_send<io::sse_reader<Connection>> : is_send<Connection> {};
} // namespace reloco
