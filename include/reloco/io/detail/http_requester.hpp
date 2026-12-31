// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http_requester.hpp
 * @brief What `http2_client` and `http3_client` share: requests that are sent on one connection as soon as it takes
 * them, and wait for whole responses. The connection has the types `stream_id`, `request_head`, `event` and
 * `event_kind`, and says what `is_about_request` and what `is_refused`.
 */

#include "../../detail/assert.hpp"
#include "../../detail/compat.hpp"
#include "../../duration.hpp"
#include "../../error.hpp"
#include "../../expected.hpp"
#include "../../inplace_function.hpp"
#include "../../lifetime.hpp"
#include "../../optional.hpp"
#include "../../optional_ref.hpp"
#include "../../pin_list.hpp"
#include "../../span.hpp"
#include "http_channel.hpp"

#include <cstddef>
#include <type_traits>
#include <utility>

#if RELOCO_HAS_COROUTINES
#include <coroutine>
#endif

namespace reloco::io {

/** @brief What came of a request; the body is in the room that was given for it. */
struct fetched_response {
  unsigned status{0};
  std::size_t size{0};
};

namespace detail {

template <typename Connection> class http_requester;

/** @brief One request at a time. Stays where it is made; destroyed, it hears nothing, and
 * the request is given up. */
template <typename Connection> class http_fetch {
public:
  using reactor_type = typename Connection::reactor_type;
  using handler_type = inplace_function<void(result<fetched_response>), RELOCO_IO_HANDLER_CAPACITY>;

  explicit http_fetch(const reactor_type &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(r) {
    // The handler reaches this through a raw pointer, as its member holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and the timer dies with it, so its handler never runs on a dead one") {
      const pinned_self<http_fetch> self(this);
      timer_.on_expiry([self]() noexcept {
        self->give_up();
        self->finish(reloco::unexpected(error::timed_out));
      });
    }
  }
  http_fetch(const http_fetch &) = delete;
  http_fetch &operator=(const http_fetch &) = delete;
  ~http_fetch() { give_up(); }

  [[nodiscard]] bool waits() const noexcept { return hook_.linked(); }

private:
  friend class http_requester<Connection>;

  /** @brief Tells the server so. While this is in the list the client lives, and so does its connection. */
  void give_up() noexcept {
    if (waits() && stream_ && connection_) {
      connection_->reset(*stream_);
    }
  }
  /** @brief Hands over what came of it, which may destroy this. */
  void finish(const result<fetched_response> &r) noexcept {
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
  optional<typename Connection::stream_id> stream_{}; // once it was sent
  typename Connection::request_head head_{};
  span<const std::byte> body_{};
  std::size_t sent_{0};
  unsigned refused_{0};
  span<std::byte> room_{};
  fetched_response got_{};
  handler_type handler_{};
  typename reactor_type::timer timer_{};
};

/** @brief Sends requests on an HTTP connection that takes many at once, and waits for the responses. Stays where it is
 * made, and may be destroyed at any time, also by its handlers: requests that wait hear nothing then. */
template <typename Connection> class RELOCO_POINTER http_requester {
public:
  using reactor_type = typename Connection::reactor_type;
  using fetch_operation = http_fetch<Connection>;

  /** @brief Each request may take @p limit; nothing: as long as it takes. */
  explicit http_requester(Connection &connection RELOCO_LIFETIMEBOUND,
                          optional<duration> limit = duration::from_secs(60)) noexcept
      : connection_(connection), limit_(limit), ready_(connection.reactor()) {
    // The handlers reach this through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const pinned_self<http_requester> self(this);
      ready_.on_run([self]() noexcept { self->go_on(); });
    }
  }
  http_requester(const http_requester &) = delete;
  http_requester &operator=(const http_requester &) = delete;
  /** @brief The connection is of no use after that. */
  ~http_requester() {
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
  void start_fetch(fetch_operation &op, const typename Connection::request_head &head RELOCO_LIFETIME_CAPTURE_BY(op),
                   span<const std::byte> body RELOCO_LIFETIME_CAPTURE_BY(op),
                   span<std::byte> room RELOCO_LIFETIME_CAPTURE_BY(op), Handler &&handler) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<fetched_response>>,
                  "io: the handler must be callable noexcept with result<fetched_response>");
    RELOCO_ASSERT(!op.waits(), "io: operation started while the previous one is still running");
    op.connection_ = connection_;
    op.stream_ = nullopt;
    op.head_ = head;
    op.body_ = body;
    op.sent_ = 0;
    op.refused_ = 0;
    op.room_ = room;
    op.got_ = fetched_response{};
    op.handler_ = std::forward<Handler>(handler);
    fetches_.push_back(op);
    if (limit_.has_value()) {
      op.timer_.start_after(op.reactor_, *limit_);
    }
    (void)ready_.post(); // handlers never run in here
  }
#if RELOCO_HAS_COROUTINES
  /** @brief The same with co_await, which gives the result. */
  [[nodiscard]] auto fetch(const typename Connection::request_head &head RELOCO_LIFETIMEBOUND,
                           span<const std::byte> body RELOCO_LIFETIMEBOUND,
                           span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept {
    return awaiter(*this, head, body, room);
  }
#endif

private:
#if RELOCO_HAS_COROUTINES
  class [[nodiscard]] awaiter {
  public:
    awaiter(http_requester &client RELOCO_LIFETIMEBOUND,
            const typename Connection::request_head &head RELOCO_LIFETIMEBOUND,
            span<const std::byte> body RELOCO_LIFETIMEBOUND, span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept
        : op_(client.connection_.reactor()) {
      RELOCO_UNSAFE("this does not move (it is made where it stays), and op_, which holds the handler, dies with it") {
        const pinned_self<awaiter> self(this);
        client.start_fetch(op_, head, body, room, [self](result<fetched_response> r) noexcept { self->finish(r); });
      }
    }
    awaiter(const awaiter &) = delete;
    awaiter &operator=(const awaiter &) = delete;
    ~awaiter() = default;

    [[nodiscard]] bool await_ready() const noexcept { return outcome_.has_value(); }
    void await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { waiting_ = h; }
    [[nodiscard]] result<fetched_response> await_resume() const noexcept {
      return outcome_.has_value() ? *outcome_ : result<fetched_response>(reloco::unexpected(error::invalid_state));
    }

  private:
    void finish(const result<fetched_response> &r) noexcept {
      outcome_ = r;
      if (const auto h = std::exchange(waiting_, {})) {
        h.resume(); // nothing of *this after this line
      }
    }
    fetch_operation op_;
    optional<result<fetched_response>> outcome_{};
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
        const pinned_self<http_requester> self(this);
        connection_.start_next([self](const result<typename Connection::event> &e) noexcept { self->heard(e); });
      }
    }
  }
  /** @brief False if one could not be sent, and was told so. */
  [[nodiscard]] RELOCO_NOINLINE bool send_waiting() noexcept {
    for (optional<fetch_operation &> op = fetches_.front(); op; op = fetches_.next(*op)) {
      if (op->stream_) {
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
    if (op.stream_ && op.sent_ != op.body_.size()) {
      const auto n = connection_.write(*op.stream_, op.body_.subspan(op.sent_), true);
      op.sent_ += n ? *n : 0; // an error comes as an event
    }
  }
  using kind = typename Connection::event_kind;

  void heard(const result<typename Connection::event> &e) noexcept {
    listening_ = false;
    (void)ready_.post(); // for what comes next, unless a handler destroys this
    if (!e) {
      failure_ = e.error();
      return;
    }
    leaving_ = leaving_ || e->kind == kind::going_away;
    if (!Connection::is_about_request(*e)) {
      return;
    }
    optional<fetch_operation &> op = fetches_.front();
    while (op && !(op->stream_ && *op->stream_ == e->stream)) {
      op = fetches_.next(*op);
    }
    if (op) {
      take(*op, *e);
    } else if (!e->end) {
      connection_.reset(e->stream); // nobody waits for it any more
    }
  }
  RELOCO_NOINLINE void take(fetch_operation &op, const typename Connection::event &e) noexcept {
    switch (e.kind) {
    case kind::response:
      op.got_.status = e.status;
      break;
    case kind::data:
      if (e.data.size() > op.room_.size() - op.got_.size) {
        connection_.reset(e.stream);
        op.finish(reloco::unexpected(error::message_too_large));
        return;
      }
      op.room_.subspan(op.got_.size).first(e.data.size()).copy_from(e.data);
      op.got_.size += e.data.size();
      break;
    case kind::writable:
      send_body(op);
      break;
    case kind::reset:
      if (Connection::is_refused(e) && !leaving_ && ++op.refused_ < 5) {
        op.stream_ = nullopt; // the server has done nothing yet, mostly as there were too many, so this one waits again
        op.sent_ = 0;
        op.got_ = fetched_response{};
        return;
      }
      op.finish(reloco::unexpected(Connection::is_refused(e) ? error::try_again : error::connection_reset));
      return;
    default:
      break;
    }
    if (e.end) {
      const fetched_response got = op.got_;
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

} // namespace detail
} // namespace reloco::io
