// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file smtp.hpp
 * @brief Sends mail (`reloco/smtp.hpp`, `reloco/mail.hpp`) on a reactor, over any stream (`stream.hpp`).
 *
 * @code
 * reloco::smtp::client c(memory, "device.example.org", reloco::smtp::privacy::encrypted);
 * io::smtp_connection mail(r, tls, c);                                   // port 465: a tls_stream from the start
 * if (auto e = co_await mail.greet(); !e) co_return e;
 * if (auto e = co_await mail.login({user, password}); !e) co_return e;
 * auto sent = co_await mail.send({"device@example.org", receivers}, *message);     // as often as you like
 * (void)co_await mail.quit();
 * @endcode
 *
 * On port 587 a connection begins without encryption, and changes to it:
 *
 * @code
 * reloco::smtp::client c(memory, "device.example.org");
 * {
 *   io::smtp_connection open(r, tcp, c);
 *   if (auto e = co_await open.greet(); !e) co_return e;
 *   if (auto e = co_await open.start_tls(); !e) co_return e;             // unsupported_operation: do not go on
 * }
 * auto tls = io::tls_stream<...>::try_create(r, std::move(tcp), std::move(session));
 * io::smtp_connection mail(r, *tls, c);
 * if (auto e = co_await mail.encrypted(); !e) co_return e;               // then login, send and quit as above
 * @endcode
 *
 * - In C++17 `start_greet`, `start_send` and the others do the same with a handler, `void(result<void>) noexcept`. One
 *   at a time.
 * - A large message goes in pieces: `begin`, then `write` as often as needed, then `end`.
 * - What an action is given has to stay until it is done.
 * - The errors are those of `smtp::client` and of the stream, and `timed_out` if the server does not answer in time.
 * - All of it belongs to the thread of the reactor, so this does not work with a `multi_threaded` one.
 */

#include "../detail/assert.hpp"
#include "../detail/compat.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../send_sync.hpp"
#include "../smtp.hpp"
#include "../span.hpp"
#include "detail/http_channel.hpp"
#include "stream.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco::io {

struct smtp_options {
  /** @brief For the server to answer, or to take what we send. Servers may look for viruses and the like before they
   * confirm a message, so the standard wants 10 minutes. */
  duration patience{duration::from_secs(600)};
};

/** @brief Runs an `smtp::client` on @p Stream. Stays where it is made, and may be destroyed at any time, also by its
 * handler; if something was being done, close the connection then. */
template <typename Stream> class RELOCO_POINTER smtp_connection {
public:
  using reactor_type = typename Stream::reactor_type;
  using cancel_signal = typename reactor_type::cancel_signal;
  using handler_type = inplace_function<void(result<void>), RELOCO_IO_HANDLER_CAPACITY>;
  static_assert(!handlers_cross_threads<reactor_type>, "io: an smtp_connection belongs to the thread of its reactor");

  /** @brief @p stop ends it with `operation_canceled`. */
  smtp_connection(const reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
                  smtp::client &c RELOCO_LIFETIMEBOUND, const smtp_options &options = {},
                  optional<const cancel_signal &> stop RELOCO_LIFETIMEBOUND = nullopt) noexcept
      : reactor_(r), stream_(s), client_(c), patience_(options.patience), outer_(stop), stop_(r), read_(r), write_(r),
        ready_(r) {
    // The handlers reach this through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<smtp_connection> self(this);
      ready_.on_run([self]() noexcept { self->go_on(); });
      timer_.on_expiry([self]() noexcept { self->fail(error::timed_out); });
      slot_.on_cancel([self]() noexcept { self->fail(error::operation_canceled); });
    }
  }
  smtp_connection(const smtp_connection &) = delete;
  smtp_connection &operator=(const smtp_connection &) = delete;
  ~smtp_connection() = default;

  template <typename Handler> void start_greet(Handler &&handler) noexcept {
    const result<void> told = client_.greet();
    start(told, std::forward<Handler>(handler));
  }
  template <typename Handler> void start_tls_command(Handler &&handler) noexcept {
    const result<void> told = client_.start_tls();
    start(told, std::forward<Handler>(handler));
  }
  template <typename Handler> void start_encrypted(Handler &&handler) noexcept {
    const result<void> told = client_.encrypted();
    start(told, std::forward<Handler>(handler));
  }
  template <typename Handler>
  void start_login(smtp::credentials who RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler &&handler) noexcept {
    const result<void> told = client_.login(who);
    start(told, std::forward<Handler>(handler));
  }
  template <typename Handler>
  void start_begin(smtp::envelope e RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler &&handler) noexcept {
    const result<void> told = client_.begin(e);
    start(told, std::forward<Handler>(handler));
  }
  template <typename Handler>
  void start_write(span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler &&handler) noexcept {
    const result<void> told = client_.write(data);
    start(told, std::forward<Handler>(handler));
  }
  template <typename Handler> void start_end(Handler &&handler) noexcept {
    const result<void> told = client_.end();
    start(told, std::forward<Handler>(handler));
  }
  /** @brief A whole message: `begin`, `write` and `end`. */
  template <typename Handler>
  void start_send(smtp::envelope e RELOCO_LIFETIME_CAPTURE_BY_THIS,
                  span<const std::byte> message RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler &&handler) noexcept {
    e.size = message.size();
    message_ = message;
    sending_ = sending::begin;
    const result<void> told = client_.begin(e);
    start(told, std::forward<Handler>(handler));
  }
  template <typename Handler> void start_quit(Handler &&handler) noexcept {
    const result<void> told = client_.quit();
    start(told, std::forward<Handler>(handler));
  }

#if RELOCO_HAS_COROUTINES
  // The same with co_await, which gives a result<void>.

  [[nodiscard]] auto greet() noexcept RELOCO_LIFETIMEBOUND {
    return await([](smtp_connection &c, auto h) noexcept { c.start_greet(h); });
  }
  [[nodiscard]] auto start_tls() noexcept RELOCO_LIFETIMEBOUND {
    return await([](smtp_connection &c, auto h) noexcept { c.start_tls_command(h); });
  }
  [[nodiscard]] auto encrypted() noexcept RELOCO_LIFETIMEBOUND {
    return await([](smtp_connection &c, auto h) noexcept { c.start_encrypted(h); });
  }
  [[nodiscard]] auto login(smtp::credentials who RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND {
    return await([who](smtp_connection &c, auto h) noexcept { c.start_login(who, h); });
  }
  [[nodiscard]] auto begin(smtp::envelope e RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND {
    return await([e](smtp_connection &c, auto h) noexcept { c.start_begin(e, h); });
  }
  [[nodiscard]] auto write(span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND {
    return await([data](smtp_connection &c, auto h) noexcept { c.start_write(data, h); });
  }
  [[nodiscard]] auto end() noexcept RELOCO_LIFETIMEBOUND {
    return await([](smtp_connection &c, auto h) noexcept { c.start_end(h); });
  }
  [[nodiscard]] auto send(smtp::envelope e RELOCO_LIFETIMEBOUND,
                          span<const std::byte> message RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND {
    return await([e, message](smtp_connection &c, auto h) noexcept { c.start_send(e, message, h); });
  }
  [[nodiscard]] auto quit() noexcept RELOCO_LIFETIMEBOUND {
    return await([](smtp_connection &c, auto h) noexcept { c.start_quit(h); });
  }
#endif

  /** @brief Stops for good, and forgets the handler; for a coroutine that is destroyed while it waits. */
  void abandon() noexcept {
    handler_ = handler_type{};
    fail(error::operation_canceled);
  }

private:
  enum class sending : std::uint8_t { nothing, begin, write, end };

#if RELOCO_HAS_COROUTINES
  template <typename Start> [[nodiscard]] auto await(Start s RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(*this, std::move(s));
  }
#endif

  template <typename Handler> void start(result<void> told, Handler &&handler) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<void>>,
                  "io: the handler must be callable noexcept with result<void>");
    RELOCO_ASSERT(!handler_, "io: operation started while the previous one is still running");
    handler_ = std::forward<Handler>(handler);
    told_ = told;
    (void)ready_.post(); // handlers never run in here
  }

  /** @brief Does what the client says next. Only runs from the reactor. */
  RELOCO_NOINLINE void go_on() noexcept {
    if (!handler_ || busy_) {
      return;
    }
    connect();
    if (failure_.has_value()) {
      deliver(reloco::unexpected(*failure_));
      return;
    }
    if (!told_) {
      deliver(told_);
      return;
    }
    for (;;) {
      const result<smtp::step> s = client_.next();
      if (!s) {
        deliver(reloco::unexpected(s.error()));
        return;
      }
      if (*s != smtp::step::done) {
        *s == smtp::step::send ? write() : read();
        return;
      }
      const result<void> more = go_on_sending();
      if (!more || sending_ == sending::nothing) {
        deliver(more);
        return;
      }
    }
  }
  /** @brief What comes after a part of `send`. */
  [[nodiscard]] result<void> go_on_sending() noexcept {
    switch (sending_) {
    case sending::begin:
      sending_ = sending::write;
      return client_.write(message_);
    case sending::write:
      sending_ = sending::end;
      return client_.end();
    case sending::nothing:
    case sending::end:
      break;
    }
    sending_ = sending::nothing;
    return {};
  }
  void connect() noexcept {
    if (outer_.has_value()) {
      if (outer_->emitted()) {
        fail(error::operation_canceled);
      } else if (!connected_) {
        connected_ = true;
        slot_.connect(*outer_);
      }
    }
  }

  RELOCO_NOINLINE void read() noexcept {
    busy_ = true;
    timer_.start_after(reactor_, patience_);
    RELOCO_UNSAFE("as in the constructor; the client leaves its room alone until `received`") {
      const detail::pinned_self<smtp_connection> self(this);
      stream_.start_read(
          read_, client_.receive_room(), [self](result<std::size_t> n) noexcept { self->moved(n, false); }, stop_);
    }
  }
  RELOCO_NOINLINE void write() noexcept {
    busy_ = true;
    timer_.start_after(reactor_, patience_);
    RELOCO_UNSAFE("as in the constructor; the client leaves these bytes alone until `sent`") {
      const detail::pinned_self<smtp_connection> self(this);
      stream_.start_write(
          write_, client_.output(), [self](result<std::size_t> n) noexcept { self->moved(n, true); }, stop_);
    }
  }
  void moved(result<std::size_t> n, bool out) noexcept {
    busy_ = false;
    (void)timer_.cancel();
    if (!n) {
      fail(n.error());
    } else if (out) {
      client_.sent(*n);
    } else {
      client_.received(*n);
    }
    (void)ready_.post(); // the handler may destroy this, so nothing of the stream's may be running then
  }

  /** @brief Nothing happens after this. */
  void fail(error why) noexcept {
    if (!failure_.has_value()) {
      failure_ = why;
      (void)timer_.cancel();
      (void)stop_.emit();
    }
  }
  RELOCO_NOINLINE void deliver(result<void> outcome) noexcept {
    sending_ = sending::nothing;
    handler_type handler = std::exchange(handler_, handler_type{});
    handler(outcome); // nothing of *this after this line
  }

  const reactor_type &reactor_;
  const Stream &stream_;
  smtp::client &client_;
  duration patience_;
  optional<const cancel_signal &> outer_;
  handler_type handler_{};
  result<void> told_{};
  span<const std::byte> message_{};
  optional<error> failure_{};
  sending sending_{sending::nothing};
  bool busy_{false};
  bool connected_{false};
  cancel_signal stop_; // destroyed after what waits for it
  typename Stream::read_operation read_;
  typename Stream::write_operation write_;
  typename reactor_type::completion ready_;
  typename reactor_type::timer timer_{};
  typename reactor_type::cancel_slot slot_{};
};

} // namespace reloco::io
