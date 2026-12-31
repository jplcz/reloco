// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ssh.hpp
 * @brief The SSH server of `ssh.hpp`, or the client of `ssh_client.hpp`, on a connection: a TCP one, or any stream
 * (`stream.hpp`).
 *
 * @code
 * reloco::task<void> session(reloco::net::tcp_connection peer, io::server_signals<reactor> end) {
 *   const io::socket_stream<reactor> stream(r, peer);
 *   reloco::ssh_server server(key, random, in_room, out_room);          // see ssh.hpp; 4 KiB each
 *   io::ssh_connection ssh(r, stream, server);
 *   while (auto e = co_await ssh.next()) {
 *     switch (e->kind) {
 *     case ssh_event_kind::login: if (is_admin(e->user, e->key)) ok = ssh.allow(); break;
 *     case ssh_event_kind::shell: ok = ssh.allow(); wrote = ssh.write(prompt); break;
 *     case ssh_event_kind::data: keys_typed(e->data); break;
 *     case ssh_event_kind::closed: ssh.disconnect(); break;
 *     case ssh_event_kind::disconnected: co_return;
 *     default: break;
 *     }
 *   }
 * }
 * @endcode
 *
 * With a client the events are those of `ssh_client.hpp`, and so is what may be done after each:
 *
 * @code
 *   reloco::ssh_client client(random, in_room, out_room);
 *   io::ssh_connection ssh(r, stream, client);
 *   while (auto e = co_await ssh.next()) {
 *     switch (e->kind) {
 *     case ssh_event_kind::host: if (is_known(e->key)) ok = ssh.allow(); break;
 *     case ssh_event_kind::login: if (tries++ == 0) ok = ssh.log_in("admin", key); break;
 *     case ssh_event_kind::ready: ok = ssh.run("uname -a"); break;
 *     ...
 * @endcode
 *
 * In C++17 `start_next` does the same with a handler, `void(result<ssh_event>) noexcept`, which calls it again.
 *
 * - There is never an event of the kind `none`. What the server has to say is sent by itself, also between events.
 * - `write` may be called at any time, for output that comes from elsewhere. It takes what fits: keep the rest until
 * the event `writable`.
 * - Without a login after `ssh_options::login` it is over: `timed_out`.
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
#include "../signature.hpp"
#include "../span.hpp"
#include "../ssh.hpp"
#include "../string_view.hpp"
#include "detail/http_channel.hpp"
#include "stream.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco::io {

struct ssh_options {
  optional<duration> login{duration::from_secs(60)}; ///< For the login to be done; nothing: as long as it takes.
};

/** @brief Runs a @p Server, an `ssh_server` or `ssh_client` that has not been started, on @p Stream. Stays where it is
 * made, and may be destroyed at any time, also by its handler. */
template <typename Stream, typename Server> class RELOCO_POINTER ssh_connection {
public:
  using reactor_type = typename Stream::reactor_type;
  using cancel_signal = typename reactor_type::cancel_signal;
  using handler_type = inplace_function<void(result<ssh_event>), RELOCO_IO_HANDLER_CAPACITY>;
  static_assert(!handlers_cross_threads<reactor_type>, "io: an ssh_connection belongs to the thread of its reactor");

  /** @brief @p stop ends it with `operation_canceled`. */
  ssh_connection(const reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
                 Server &server RELOCO_LIFETIMEBOUND, const ssh_options &options = {},
                 optional<const cancel_signal &> stop RELOCO_LIFETIMEBOUND = nullopt) noexcept
      : reactor_(r), stream_(s), server_(server), login_(options.login), outer_(stop), stop_(r), read_(r), write_(r),
        ready_(r) {
    // The handlers reach this through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<ssh_connection> self(this);
      ready_.on_run([self]() noexcept { self->go_on(); });
      timer_.on_expiry([self]() noexcept {
        if (!self->server_.logged_in()) {
          self->end(error::timed_out);
        }
      });
      slot_.on_cancel([self]() noexcept { self->end(error::operation_canceled); });
    }
  }
  ssh_connection(const ssh_connection &) = delete;
  ssh_connection &operator=(const ssh_connection &) = delete;
  ~ssh_connection() = default;

  /**
   * @brief Waits for what happens next. The event is good until the next call. An error is the last thing that comes:
   * one of `ssh_server::next`, one of the stream (`connection_reset` if the other side is gone without a word), or
   * `timed_out`. Close the connection after it, or after the event `disconnected`.
   */
  template <typename Handler> void start_next(Handler &&handler) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<ssh_event>>,
                  "io: the handler must be callable noexcept with result<ssh_event>");
    RELOCO_ASSERT(!handler_, "io: operation started while the previous one is still running");
    handler_ = std::forward<Handler>(handler);
    (void)ready_.post(); // handlers never run in here
  }
#if RELOCO_HAS_COROUTINES
  /** @brief The same with co_await, which gives the result. */
  [[nodiscard]] auto next() noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<ssh_event>(*this,
                                         [](ssh_connection &c, auto handler) noexcept { c.start_next(handler); });
  }
#endif

  // Those of ssh_server or ssh_client, which send what there is.

  [[nodiscard]] result<void> allow() noexcept {
    const auto done = server_.allow();
    send();
    return done;
  }
  [[nodiscard]] result<std::size_t> write(span<const std::byte> data) noexcept {
    const auto done = server_.write(data);
    send();
    return done;
  }
  [[nodiscard]] result<std::size_t> write_error(span<const std::byte> data) noexcept {
    const auto done = server_.write_error(data);
    send();
    return done;
  }
  [[nodiscard]] result<void> finish(std::uint32_t status) noexcept {
    const auto done = server_.finish(status);
    send();
    return done;
  }
  [[nodiscard]] result<void> log_in(string_view user, string_view password) noexcept {
    const auto done = server_.log_in(user, password);
    send();
    return done;
  }
  template <reloco::detail::pk_kind Kind>
  [[nodiscard]] result<void> log_in(string_view user, reloco::detail::signer<Kind> &key) noexcept {
    const auto done = server_.log_in(user, key);
    send();
    return done;
  }
  [[nodiscard]] result<void> terminal(string_view type, std::uint32_t columns, std::uint32_t rows) noexcept {
    const auto done = server_.terminal(type, columns, rows);
    send();
    return done;
  }
  [[nodiscard]] result<void> resize(std::uint32_t columns, std::uint32_t rows) noexcept {
    const auto done = server_.resize(columns, rows);
    send();
    return done;
  }
  [[nodiscard]] result<void> shell() noexcept {
    const auto done = server_.shell();
    send();
    return done;
  }
  [[nodiscard]] result<void> run(string_view command) noexcept {
    const auto done = server_.run(command);
    send();
    return done;
  }
  [[nodiscard]] result<void> subsystem(string_view name) noexcept {
    const auto done = server_.subsystem(name);
    send();
    return done;
  }
  [[nodiscard]] result<void> end_input() noexcept {
    const auto done = server_.end_input();
    send();
    return done;
  }
  /** @brief Ends everything. `next` gives `disconnected` once the other side was told. */
  void disconnect() noexcept {
    server_.disconnect();
    leaving_ = true;
    send();
  }
  [[nodiscard]] bool logged_in() const noexcept { return server_.logged_in(); }
  [[nodiscard]] const reactor_type &reactor() const noexcept RELOCO_LIFETIMEBOUND { return reactor_; }

  /** @brief Stops for good, and forgets the handler; for a coroutine that is destroyed while it waits. */
  void abandon() noexcept {
    handler_ = handler_type{};
    if (!failure_.has_value()) {
      failure_ = error::operation_canceled;
    }
    (void)stop_.emit();
  }

private:
  /** @brief Hands over what happened, or waits for it. Only runs from the reactor. */
  void go_on() noexcept {
    if (!handler_) {
      return;
    }
    if (!begun_) {
      begin();
    }
    if (failure_.has_value()) {
      deliver(reloco::unexpected(*failure_));
      return;
    }
    if (leaving_) {
      if (!writing_) { // the client was told
        deliver_next();
      }
      return;
    }
    if (reading_) { // its bytes may come at any time, so the server cannot look for messages now
      if (server_.take_writable()) {
        ssh_event e;
        e.kind = ssh_event_kind::writable;
        deliver(e);
      }
      return;
    }
    send();
    {
      handler_type handler = take_handler();
      const result<ssh_event> e = server_.next();
      if (e && e->kind != ssh_event_kind::none) {
        handler(e); // nothing of *this after this line
        return;
      }
      leaving_ = !e && e.error() != error::busy; // next() says so again once the client was told
      handler_ = std::move(handler);
    }
    send();
    if (leaving_) {
      if (!writing_) {
        deliver_next();
      }
    } else if (server_.needs_input()) {
      read(); // also while something is sent: the other side may do the same, and not read before
    } // or else sent() goes on, once there is room for the answers
  }
  RELOCO_NOINLINE void begin() noexcept {
    begun_ = true;
    if (outer_.has_value()) {
      if (outer_->emitted()) {
        end(error::operation_canceled);
        return;
      }
      slot_.connect(*outer_);
    }
    if (login_.has_value()) {
      timer_.start_after(reactor_, *login_);
    }
    if (const auto ok = server_.start(); !ok) {
      end(ok.error());
    }
  }

  RELOCO_NOINLINE void read() noexcept {
    const span<std::byte> room = server_.receive_room();
    if (room.empty()) {
      end(error::message_too_large);
      return;
    }
    reading_ = true;
    RELOCO_UNSAFE("as in the constructor; the server leaves its room alone until `received`") {
      const detail::pinned_self<ssh_connection> self(this);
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
      server_.received(*n);
      (void)ready_.post(); // the handler may destroy this, so nothing of the stream's may be running then
    }
  }
  /** @brief Sends what there is, unless that is being done. */
  RELOCO_NOINLINE void send() noexcept {
    if (writing_ || failure_.has_value() || server_.output().empty()) {
      return;
    }
    writing_ = true;
    RELOCO_UNSAFE("as in the constructor; the server leaves these bytes alone until `sent`") {
      const detail::pinned_self<ssh_connection> self(this);
      stream_.start_write(
          write_, server_.begin_send(), [self](result<std::size_t> n) noexcept { self->sent(n); }, stop_);
    }
  }
  void sent(result<std::size_t> n) noexcept {
    writing_ = false;
    if (!n) {
      end(n.error());
      return;
    }
    server_.sent(*n);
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
    (void)slot_.disconnect();
    (void)stop_.emit();
    if (handler_) {
      (void)ready_.post();
    }
  }
  [[nodiscard]] handler_type take_handler() noexcept { return std::exchange(handler_, handler_type{}); }
  RELOCO_NOINLINE void deliver(const result<ssh_event> &e) noexcept {
    handler_type handler = take_handler();
    handler(e); // nothing of *this after this line
  }
  RELOCO_NOINLINE void deliver_next() noexcept {
    handler_type handler = take_handler();
    handler(server_.next()); // nothing of *this after this line
  }

  const reactor_type &reactor_;
  const Stream &stream_;
  Server &server_;
  optional<duration> login_;
  optional<const cancel_signal &> outer_;
  handler_type handler_{};
  optional<error> failure_{};
  bool begun_{false};
  bool reading_{false};
  bool writing_{false};
  bool leaving_{false};
  cancel_signal stop_; // destroyed after what waits for it
  typename Stream::read_operation read_;
  typename Stream::write_operation write_;
  typename reactor_type::completion ready_;
  typename reactor_type::timer timer_{};
  typename reactor_type::cancel_slot slot_{};
};

} // namespace reloco::io
