// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file unix_sockets.hpp
 * @brief The Unix sockets of `posix/socket.hpp` on a reactor: connecting, descriptors sent along with bytes, and
 * datagrams (tokio's `net::UnixStream` and `UnixDatagram`). Accepting is in `sockets.hpp`, and what is read and written
 * goes through `async_fd.hpp` and `buffered.hpp`, as on any descriptor.
 *
 * @code
 * auto peer = co_await io::async_unix_connect(r, "/run/service.sock");          // result<posix::unix_stream>
 * auto sent = co_await io::async_write_with_fds(r, *peer, header, files);       // the bytes, and the descriptors
 * auto got = co_await io::async_read_with_fds(r, *peer, buf);                   // {size, fds, fds_lost}
 *
 * auto socket = io::unix_datagram_bind("/run/events.sock");
 * auto event = co_await io::async_receive_from(r, *socket, buf);                // {size, sender}
 * @endcode
 *
 * A path may also be `@name`, in Linux's abstract namespace (see `posix/socket.hpp`).
 *
 * In C++17 each has a form with a handler, run through an operation object. The sockets must not block; those made here
 * do not. Each operation takes an optional `cancel_signal` last.
 *
 * Empty except on POSIX systems.
 */

#include "sockets.hpp"

#if RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_POSIX

#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "../value_ptr.hpp"

#include <cstddef>
#include <memory>
#include <utility>

namespace reloco::io {

/** @brief `posix::unix_listener::bind`, not blocking. */
[[nodiscard]] inline result<reloco::posix::unix_listener> unix_listen(string_view path, int backlog = 128) noexcept {
  result<reloco::posix::unix_listener> s = reloco::posix::unix_listener::bind(path, backlog);
  if (s) {
    if (auto r = s->set_nonblocking(true); !r) {
      return reloco::unexpected(r.error());
    }
  }
  return s;
}
/** @brief `posix::unix_datagram::bind`, not blocking. */
[[nodiscard]] inline result<reloco::posix::unix_datagram> unix_datagram_bind(string_view path) noexcept {
  result<reloco::posix::unix_datagram> s = reloco::posix::unix_datagram::bind(path);
  if (s) {
    if (auto r = s->set_nonblocking(true); !r) {
      return reloco::unexpected(r.error());
    }
  }
  return s;
}

namespace detail::fd {

/** @brief Makes one connection. The socket is the operation's until it is connected. */
class unix_connect_op {
public:
  using value_type = reloco::posix::unix_stream;
  static constexpr io_events wanted = io_events::writable();
  static constexpr bool owns_fd = true;

  explicit unix_connect_op(string_view path) noexcept : to_(reloco::posix::unix_address::from_path(path)) {}
  /** @brief Only after an attempt that would block. */
  [[nodiscard]] int fd() const noexcept { return stream_.has_value() ? stream_->borrow().as_raw() : -1; }

  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    if (!to_) {
      return optional<result<value_type>>(reloco::unexpected(to_.error()));
    }
    if (!stream_.has_value()) {
      result<value_type> begun = value_type::start_connect(to_->path());
      if (!begun) {
        return optional<result<value_type>>(reloco::unexpected(begun.error()));
      }
      stream_.emplace(std::move(*begun));
      return nullopt; // writable at once if it is connected already
    }
    if (auto r = stream_->take_error(); !r) {
      return optional<result<value_type>>(reloco::unexpected(r.error()));
    }
    optional<value_type> done = std::exchange(stream_, nullopt);
    return optional<result<value_type>>(std::move(*done));
  }

private:
  result<reloco::posix::unix_address> to_;
  optional<value_type> stream_{};
};

/** @brief What the operations below share: one call on the caller's socket, again once it would not block. */
template <typename Socket> class RELOCO_POINTER socket_op {
public:
  [[nodiscard]] int fd() const noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") { return socket_->borrow().as_raw(); }
  }

protected:
  explicit socket_op(const Socket &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : socket_(std::addressof(s)) {}
  template <typename T> [[nodiscard]] static optional<result<T>> unless_it_would_block(result<T> r) noexcept {
    if (!r && r.error() == error::try_again) {
      return nullopt;
    }
    return optional<result<T>>(std::move(r));
  }
  value_ptr<const Socket> socket_;
};

class RELOCO_POINTER write_with_fds_op : public socket_op<reloco::posix::unix_stream> {
public:
  using value_type = std::size_t;
  static constexpr io_events wanted = io_events::writable();

  write_with_fds_op(const reloco::posix::unix_stream &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                    span<const std::byte> bytes RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                    span<const c_fd> fds RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : socket_op(s), bytes_(bytes), fds_(fds) {}
  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    for (;;) {
      result<value_type> n = std::size_t{0};
      RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
        // Without bytes nothing carries the descriptors, which write_with_fds refuses.
        n = done_ == 0 ? socket_->write_with_fds(bytes_, fds_) : socket_->write(bytes_.subspan(done_));
      }
      auto end = unless_it_would_block(n);
      if (!end.has_value() || !*end) {
        return end;
      }
      done_ += *n;
      if (done_ == bytes_.size()) {
        return optional<result<value_type>>(result<value_type>(done_));
      }
    }
  }

private:
  span<const std::byte> bytes_;
  span<const c_fd> fds_;
  std::size_t done_{0};
};

class RELOCO_POINTER read_with_fds_op : public socket_op<reloco::posix::unix_stream> {
public:
  using value_type = reloco::posix::unix_stream::message;
  static constexpr io_events wanted = io_events::readable();

  read_with_fds_op(const reloco::posix::unix_stream &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                   span<std::byte> buf RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : socket_op(s), buf_(buf) {}
  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
      return unless_it_would_block(socket_->read_with_fds(buf_));
    }
  }

private:
  span<std::byte> buf_;
};

class RELOCO_POINTER unix_receive_op : public socket_op<reloco::posix::unix_datagram> {
public:
  using value_type = reloco::posix::unix_datagram::datagram;
  static constexpr io_events wanted = io_events::readable();

  unix_receive_op(const reloco::posix::unix_datagram &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                  span<std::byte> buf RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : socket_op(s), buf_(buf) {}
  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
      return unless_it_would_block(socket_->receive_from(buf_));
    }
  }

private:
  span<std::byte> buf_;
};

class RELOCO_POINTER unix_send_op : public socket_op<reloco::posix::unix_datagram> {
public:
  using value_type = std::size_t;
  static constexpr io_events wanted = io_events::writable();

  unix_send_op(const reloco::posix::unix_datagram &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
               span<const std::byte> data RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : socket_op(s), data_(data) {}
  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
      return unless_it_would_block(socket_->send(data_));
    }
  }

private:
  span<const std::byte> data_;
};

/** @brief Never waits: a socket that is not connected is ready for writing also while the receiver is full, so waiting
 * would only keep the reactor busy. */
class RELOCO_POINTER unix_send_to_op : public socket_op<reloco::posix::unix_datagram> {
public:
  using value_type = std::size_t;
  static constexpr io_events wanted = io_events::writable();

  unix_send_to_op(const reloco::posix::unix_datagram &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                  span<const std::byte> data RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                  string_view path) noexcept
      : socket_op(s), data_(data), to_(reloco::posix::unix_address::from_path(path)) {}
  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    if (!to_) {
      return optional<result<value_type>>(reloco::unexpected(to_.error()));
    }
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
      return optional<result<value_type>>(socket_->send_to(data_, to_->path()));
    }
  }

private:
  span<const std::byte> data_;
  result<reloco::posix::unix_address> to_;
};

} // namespace detail::fd

/** @brief Runs `async_unix_connect`. */
template <typename Reactor> using unix_connect_operation = fd_operation<Reactor, detail::fd::unix_connect_op>;
/** @brief Runs `async_write_with_fds`. */
template <typename Reactor> using write_with_fds_operation = fd_operation<Reactor, detail::fd::write_with_fds_op>;
/** @brief Runs `async_read_with_fds`. */
template <typename Reactor> using read_with_fds_operation = fd_operation<Reactor, detail::fd::read_with_fds_op>;
/** @brief Runs `async_receive_from` on a `posix::unix_datagram`. */
template <typename Reactor> using unix_receive_operation = fd_operation<Reactor, detail::fd::unix_receive_op>;
/** @brief Runs `async_send` on a `posix::unix_datagram`. */
template <typename Reactor> using unix_send_operation = fd_operation<Reactor, detail::fd::unix_send_op>;
/** @brief Runs `async_send_to` on a `posix::unix_datagram`. */
template <typename Reactor> using unix_send_to_operation = fd_operation<Reactor, detail::fd::unix_send_to_op>;

// ---- the operations ---------------------------------------------------------------------------------------------
// The handler is `void(result<T>) noexcept`.

/** @brief Connects to the listener at @p path (copied): a `posix::unix_stream`. If the listener's queue is full, some
 * systems (Linux) give `try_again` instead of waiting. */
template <typename Reactor, typename Handler>
void async_unix_connect(
    unix_connect_operation<Reactor> &op, string_view path,
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::unix_connect_op(path), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Writes all of @p bytes, and gives the peer a copy of each of @p fds with the first of them: the size. The
 * errors are those of `unix_stream::write_all_with_fds`. */
template <typename Reactor, typename Handler>
void async_write_with_fds(
    write_with_fds_operation<Reactor> &op, const reloco::posix::unix_stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
    span<const std::byte> bytes RELOCO_LIFETIME_CAPTURE_BY(op), span<const c_fd> fds RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::write_with_fds_op(s, bytes, fds), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Reads what is available, and the descriptors that came with it: a `posix::unix_stream::message`, of size 0 at
 * the end. @p buf must not be empty. */
template <typename Reactor, typename Handler>
void async_read_with_fds(
    read_with_fds_operation<Reactor> &op, const reloco::posix::unix_stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
    span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::read_with_fds_op(s, buf), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Receives one datagram into @p buf: its size and sender. What does not fit is lost. */
template <typename Reactor, typename Handler>
void async_receive_from(
    unix_receive_operation<Reactor> &op, const reloco::posix::unix_datagram &s RELOCO_LIFETIME_CAPTURE_BY(op),
    span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::unix_receive_op(s, buf), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Sends @p data as one datagram to the connected socket, waiting while it is full: the size. The BSDs do not
 * wait, but fail with the error for `ENOBUFS`. */
template <typename Reactor, typename Handler>
void async_send(
    unix_send_operation<Reactor> &op, const reloco::posix::unix_datagram &s RELOCO_LIFETIME_CAPTURE_BY(op),
    span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::unix_send_op(s, data), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Sends @p data as one datagram to the socket at @p path (copied): the size. Does not wait for a full receiver,
 * as the system cannot tell when it has room again: that is `try_again`. To wait, connect the socket and use
 * `async_send`. */
template <typename Reactor, typename Handler>
void async_send_to(
    unix_send_to_operation<Reactor> &op, const reloco::posix::unix_datagram &s RELOCO_LIFETIME_CAPTURE_BY(op),
    span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op), string_view path,
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::unix_send_to_op(s, data, path), std::forward<Handler>(handler), cancel.as_ptr());
}

} // namespace reloco::io

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

// The same as awaitables: `co_await` yields the `result<T>` that the handler above gets.

/** @brief Connects to the listener at @p path: a `posix::unix_stream`. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::unix_connect_op>
async_unix_connect(const Reactor &r RELOCO_LIFETIMEBOUND, string_view path,
                   optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::unix_connect_op(path), cancel.as_ptr()};
}
/** @brief Writes all of @p bytes, and gives the peer a copy of each of @p fds with the first of them: the size. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::write_with_fds_op>
async_write_with_fds(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::posix::unix_stream &s RELOCO_LIFETIMEBOUND,
                     span<const std::byte> bytes RELOCO_LIFETIMEBOUND, span<const c_fd> fds RELOCO_LIFETIMEBOUND,
                     optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::write_with_fds_op(s, bytes, fds), cancel.as_ptr()};
}
/** @brief Reads what is available, and the descriptors that came with it: a `posix::unix_stream::message`. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::read_with_fds_op>
async_read_with_fds(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::posix::unix_stream &s RELOCO_LIFETIMEBOUND,
                    span<std::byte> buf RELOCO_LIFETIMEBOUND,
                    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::read_with_fds_op(s, buf), cancel.as_ptr()};
}
/** @brief Receives one datagram into @p buf: its size and sender. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::unix_receive_op>
async_receive_from(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::posix::unix_datagram &s RELOCO_LIFETIMEBOUND,
                   span<std::byte> buf RELOCO_LIFETIMEBOUND,
                   optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::unix_receive_op(s, buf), cancel.as_ptr()};
}
/** @brief Sends @p data as one datagram to the connected socket, waiting while it is full: the size. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::unix_send_op>
async_send(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::posix::unix_datagram &s RELOCO_LIFETIMEBOUND,
           span<const std::byte> data RELOCO_LIFETIMEBOUND,
           optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::unix_send_op(s, data), cancel.as_ptr()};
}
/** @brief Sends @p data as one datagram to the socket at @p path: the size, or `try_again` if that one is full. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::unix_send_to_op>
async_send_to(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::posix::unix_datagram &s RELOCO_LIFETIMEBOUND,
              span<const std::byte> data RELOCO_LIFETIMEBOUND, string_view path,
              optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::unix_send_to_op(s, data, path), cancel.as_ptr()};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_POSIX
