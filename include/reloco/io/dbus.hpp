// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file dbus.hpp
 * @brief A connection to a D-Bus (`dbus.hpp`): calls that wait for their answers, and everything else by a handler.
 *
 * @code
 * reloco::task<void> lamp(const reactor &r) {
 *   auto socket = co_await io::async_unix_connect(r, dbus::system_bus);
 *   if (!socket) co_return;
 *   const io::socket_stream<reactor, posix::unix_stream> stream(r, *socket);
 *   dbus::client client(in_room, out_room);                       // as large as the largest message; 8 KiB each
 *   io::dbus_connection bus(r, stream, client);
 *   bus.on_message([&](const dbus::message &m) noexcept {         // signals, and calls to this program
 *     if (m.is_signal("org.example.Lamp", "Changed")) { ... }
 *     else (void)bus.refuse(m);
 *   });
 *   if (!bus.start()) co_return;
 *   auto added = co_await bus.call(dbus::bus_call("AddMatch", "s"), "type='signal',interface='org.example.Lamp'");
 *   auto on = co_await bus.call(dbus::call("org.example.Lamp", "/lamp", "org.example.Lamp", "IsOn", "s"), "kitchen");
 *   bool is_on = false;
 *   if (on && on->read(is_on)) { ... }
 * }
 * @endcode
 *
 * In C++17 `start_call` does the same with an operation and a handler, `void(result<dbus::message>) noexcept`.
 *
 * - An answer, and what `on_message` gets, is good until the handler returns; in a coroutine until it waits again.
 * - An answer may be an error of the other program: its `type` is `message_type::error` then, and `read` gives its
 * text. What `call` itself gives as an error is `timed_out`, or the end of the connection.
 * - Any number of calls may wait at the same time. To take one back destroy its operation, or its coroutine.
 * - `on_end` hears why it is over, after all calls did: `connection_reset` if the bus is gone.
 * - All of it belongs to the thread of the reactor, so this does not work with a `multi_threaded` one.
 */

#include "../dbus.hpp"
#include "../detail/assert.hpp"
#include "../detail/compat.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../pin_list.hpp"
#include "../span.hpp"
#include "detail/http_channel.hpp"
#include "stream.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#if RELOCO_HAS_COROUTINES
#include <coroutine>
#endif

namespace reloco::io {

struct dbus_options {
  optional<duration> call{duration::from_secs(25)}; ///< For an answer to come; nothing: as long as it takes.
};

template <typename Stream> class dbus_connection;

/** @brief A call that waits for its answer. Stays where it is made; destroying it takes it back. */
template <typename Stream> class dbus_call {
public:
  using reactor_type = typename Stream::reactor_type;
  using handler_type = inplace_function<void(const result<dbus::message> &), RELOCO_IO_HANDLER_CAPACITY>;

  explicit dbus_call(const reactor_type &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(r) {
    // The handler reaches this through a raw pointer, as its member holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and the timer dies with it, so its handler never runs on a dead one") {
      const detail::pinned_self<dbus_call> self(this);
      timer_.on_expiry([self]() noexcept { self->finish(reloco::unexpected(error::timed_out)); });
    }
  }
  dbus_call(const dbus_call &) = delete;
  dbus_call &operator=(const dbus_call &) = delete;
  ~dbus_call() = default;

  [[nodiscard]] bool waits() const noexcept { return hook_.linked(); }

private:
  friend class dbus_connection<Stream>;

  /** @brief Hands over what came of it, which may destroy this. */
  void finish(const result<dbus::message> &m) noexcept {
    hook_.unlink();
    (void)timer_.cancel();
    handler_type handler = std::exchange(handler_, handler_type{});
    if (handler) {
      handler(m); // nothing of *this after this line
    }
  }

  const reactor_type &reactor_;
  pin_list_hook hook_{};
  std::uint32_t serial_{0};
  handler_type handler_{};
  typename reactor_type::timer timer_{};
};

/** @brief Runs a `dbus::client` that has not been started on @p Stream. Stays where it is made, and may be destroyed at
 * any time, also by its handlers: calls that wait hear nothing then. */
template <typename Stream> class RELOCO_POINTER dbus_connection {
public:
  using reactor_type = typename Stream::reactor_type;
  using cancel_signal = typename reactor_type::cancel_signal;
  using call_type = dbus_call<Stream>;
  using message_handler = inplace_function<void(const dbus::message &), RELOCO_IO_HANDLER_CAPACITY>;
  using end_handler = inplace_function<void(error), RELOCO_IO_HANDLER_CAPACITY>;
  static_assert(!handlers_cross_threads<reactor_type>, "io: a dbus_connection belongs to the thread of its reactor");

  dbus_connection(const reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
                  dbus::client &client RELOCO_LIFETIMEBOUND, const dbus_options &options = {}) noexcept
      : reactor_(r), stream_(s), client_(client), limit_(options.call), stop_(r), read_(r), write_(r), ready_(r) {
    // The handlers reach this through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<dbus_connection> self(this);
      ready_.on_run([self]() noexcept { self->go_on(); });
    }
  }
  dbus_connection(const dbus_connection &) = delete;
  dbus_connection &operator=(const dbus_connection &) = delete;
  ~dbus_connection() = default;

  /** @brief Hears signals, and calls of others, which it has to answer. Without it calls are refused. */
  template <typename Handler> void on_message(Handler &&handler) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, const dbus::message &>,
                  "io: the handler must be callable noexcept with a dbus::message");
    on_message_ = std::forward<Handler>(handler);
  }
  /** @brief Hears why the connection is over. */
  template <typename Handler> void on_end(Handler &&handler) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, error>,
                  "io: the handler must be callable noexcept with error");
    on_end_ = std::forward<Handler>(handler);
  }

  /** @brief Logs in. Calls may be made right after it. */
  [[nodiscard]] result<void> start() noexcept {
    const auto ok = client_.start();
    send();
    (void)ready_.post();
    return ok;
  }

  /** @brief Sends what needs no answer: a signal, or the answer to a call. See `dbus::client::send`. */
  template <typename... T> [[nodiscard]] result<std::uint32_t> send(const dbus::head &h, const T &...values) noexcept {
    return write(h, [&](dbus::message_writer &w) noexcept { w.add(values...); });
  }
  /** @brief The same with lists and the like: `fill(dbus::message_writer &)` adds the values. */
  template <typename Fill> [[nodiscard]] result<std::uint32_t> write(const dbus::head &h, Fill &&fill) noexcept {
    if (failure_.has_value()) {
      return reloco::unexpected(*failure_);
    }
    const auto n = client_.write(h, std::forward<Fill>(fill));
    send();
    return n;
  }
  [[nodiscard]] result<void> refuse(const dbus::message &m) noexcept {
    const auto done = client_.refuse(m);
    send();
    return done;
  }

  /** @brief Calls a method; @p op is on the same reactor. @p handler gets the answer, unless this gives an error. */
  template <typename Handler, typename... T>
  [[nodiscard]] result<void> start_call(call_type &op, Handler &&handler, const dbus::head &h,
                                        const T &...values) noexcept {
    return start_call_with(op, std::forward<Handler>(handler), h,
                           [&](dbus::message_writer &w) noexcept { w.add(values...); });
  }
  /** @brief The same with lists and the like: `fill(dbus::message_writer &)` adds the values. */
  template <typename Handler, typename Fill>
  [[nodiscard]] result<void> start_call_with(call_type &op, Handler &&handler, const dbus::head &h,
                                             Fill &&fill) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, const result<dbus::message> &>,
                  "io: the handler must be callable noexcept with result<dbus::message>");
    RELOCO_ASSERT(!op.waits(), "io: operation started while the previous one is still running");
    const auto n = write(h, std::forward<Fill>(fill));
    if (!n) {
      return reloco::unexpected(n.error());
    }
    op.serial_ = *n;
    op.handler_ = std::forward<Handler>(handler);
    calls_.push_back(op);
    if (limit_.has_value()) {
      op.timer_.start_after(op.reactor_, *limit_);
    }
    return {};
  }

#if RELOCO_HAS_COROUTINES
  /** @brief Calls a method, now; `co_await` gives the answer. */
  template <typename... T> [[nodiscard]] auto call(const dbus::head &h, const T &...values) noexcept {
    return awaiter(*this, h, [&](dbus::message_writer &w) noexcept { w.add(values...); });
  }
  /** @brief The same with lists and the like: `fill(dbus::message_writer &)` adds the values. */
  template <typename Fill> [[nodiscard]] auto call_with(const dbus::head &h, Fill &&fill) noexcept {
    return awaiter(*this, h, std::forward<Fill>(fill));
  }
#endif

  /** @brief What the bus calls this connection, ":1.42"; empty before it has said so. */
  [[nodiscard]] string_view name() const noexcept RELOCO_LIFETIMEBOUND { return client_.name(); }
  /** @brief Ends it: calls that wait, and `on_end`, hear `operation_canceled`. */
  void close() noexcept { end(error::operation_canceled); }

private:
#if RELOCO_HAS_COROUTINES
  class [[nodiscard]] awaiter {
  public:
    template <typename Fill>
    awaiter(dbus_connection &bus RELOCO_LIFETIMEBOUND, const dbus::head &h, Fill &&fill) noexcept : op_(bus.reactor_) {
      RELOCO_UNSAFE("this does not move (it is made where it stays), and op_, which holds the handler, dies with it") {
        const detail::pinned_self<awaiter> self(this);
        const auto ok = bus.start_call_with(
            op_, [self](const result<dbus::message> &m) noexcept { self->finish(m); }, h, std::forward<Fill>(fill));
        if (!ok) {
          outcome_ = reloco::unexpected(ok.error());
        }
      }
    }
    awaiter(const awaiter &) = delete;
    awaiter &operator=(const awaiter &) = delete;
    ~awaiter() = default;

    [[nodiscard]] bool await_ready() const noexcept { return outcome_.has_value(); }
    void await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { waiting_ = h; }
    [[nodiscard]] result<dbus::message> await_resume() noexcept {
      optional<result<dbus::message>> outcome = std::exchange(outcome_, nullopt);
      return std::move(*outcome);
    }

  private:
    void finish(const result<dbus::message> &m) noexcept {
      outcome_ = m;
      if (const auto h = std::exchange(waiting_, {})) {
        h.resume(); // nothing of *this after this line
      }
    }
    call_type op_;
    optional<result<dbus::message>> outcome_{};
    std::coroutine_handle<> waiting_{};
  };
#endif

  /** @brief Hands over one message, or waits for more. Only runs from the reactor. */
  void go_on() noexcept {
    if (failure_.has_value()) {
      say_goodbye(*failure_);
      return;
    }
    if (reading_) { // its bytes may come at any time, so the client cannot look for messages now
      return;
    }
    const auto m = client_.next();
    send();
    if (!m) {
      end(m.error());
    } else if (!m->has_value()) {
      read();
    } else {
      (void)ready_.post(); // for the next one, unless a handler destroys this
      deliver(**m);
    }
  }
  RELOCO_NOINLINE void deliver(const dbus::message &m) noexcept {
    if (m.is_reply()) {
      optional<call_type &> op = calls_.front();
      while (op && op->serial_ != m.reply_serial) {
        op = calls_.next(*op);
      }
      if (op) { // or else it was taken back
        op->finish(m);
      }
    } else if (on_message_) {
      on_message_(m);
    } else {
      (void)refuse(m);
    }
  }
  RELOCO_NOINLINE void say_goodbye(error why) noexcept {
    if (const optional<call_type &> op = calls_.front()) {
      (void)ready_.post();
      op->finish(reloco::unexpected(why));
    } else if (end_handler handler = std::exchange(on_end_, end_handler{})) {
      handler(why); // nothing of *this after this line
    }
  }

  RELOCO_NOINLINE void read() noexcept {
    const span<std::byte> room = client_.receive_room();
    reading_ = true;
    RELOCO_UNSAFE("as in the constructor; the client leaves its room alone until `received`") {
      const detail::pinned_self<dbus_connection> self(this);
      stream_.start_read(read_, room, [self](result<std::size_t> n) noexcept { self->got(n); }, stop_);
    }
  }
  void got(result<std::size_t> n) noexcept {
    reading_ = false;
    if (!n || *n == 0) {
      end(n ? error::connection_reset : n.error());
      return;
    }
    client_.received(*n);
    (void)ready_.post(); // a handler may destroy this, so nothing of the stream's may be running then
  }
  /** @brief Sends what there is, unless that is being done. */
  RELOCO_NOINLINE void send() noexcept {
    if (writing_ || failure_.has_value() || client_.output().empty()) {
      return;
    }
    writing_ = true;
    RELOCO_UNSAFE("as in the constructor; the client leaves these bytes alone until `sent`") {
      const detail::pinned_self<dbus_connection> self(this);
      stream_.start_write(
          write_, client_.begin_send(), [self](result<std::size_t> n) noexcept { self->sent(n); }, stop_);
    }
  }
  void sent(result<std::size_t> n) noexcept {
    writing_ = false;
    if (!n) {
      end(n.error());
      return;
    }
    client_.sent(*n);
    send();
  }
  /** @brief Nothing is received after this. */
  void end(error why) noexcept {
    if (failure_.has_value()) {
      return;
    }
    failure_ = why;
    (void)stop_.emit();
    (void)ready_.post();
  }

  const reactor_type &reactor_;
  const Stream &stream_;
  dbus::client &client_;
  optional<duration> limit_;
  message_handler on_message_{};
  end_handler on_end_{};
  optional<error> failure_{};
  bool reading_{false};
  bool writing_{false};
  pin_list<call_type, &call_type::hook_> calls_{};
  cancel_signal stop_; // destroyed after what waits for it
  typename Stream::read_operation read_;
  typename Stream::write_operation write_;
  typename reactor_type::completion ready_;
};

} // namespace reloco::io
