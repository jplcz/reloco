// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sockets.hpp
 * @brief The sockets of `net/socket.hpp` on a reactor: accepting and making connections, UDP datagrams, and name
 * lookup (tokio's `net`). On POSIX, and on Windows with `iocp_platform`.
 *
 * @code
 * auto listener = co_await io::tcp_listen(reloco::net::socket_address(reloco::net::ipv4_address::any(), 8080));
 * auto peer = co_await io::async_accept(r, listener);            // result<net::tcp_connection>
 * auto n = co_await io::async_read_some(r, peer->stream, buf);   // the operations of async_fd.hpp and buffered.hpp
 *
 * auto addresses = co_await io::resolve(r, pool, std::move(host), 443);  // on a thread of a blocking_pool
 * auto server = co_await io::connect_any(r, std::move(*addresses));      // result<net::tcp_stream>
 * @endcode
 *
 * In C++17 each has a form with a handler, run through an operation object; `connect_any` is `tcp_connector`.
 *
 * Sockets made or accepted here do not block. One made with `net::tcp_listener::bind` or `net::udp_socket::bind`
 * needs `set_nonblocking(true)` first, or an operation would block the whole reactor; `tcp_listen` and `udp_bind` do
 * that. A socket must outlive the operations on it.
 *
 * Empty unless `RELOCO_IO_HAS_SOCKETS`.
 */

#include "../net/socket.hpp"
#include "fd_ops.hpp"

#if RELOCO_IO_HAS_FD_OPS && RELOCO_HAS_SOCKETS
#define RELOCO_IO_HAS_SOCKETS 1

#include "../array.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string.hpp"
#include "../value_ptr.hpp"
#include "../vector.hpp"
#include "blocking_pool.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

/** @brief `net::tcp_listener::bind`, not blocking. */
[[nodiscard]] inline result<reloco::net::tcp_listener> tcp_listen(const reloco::net::socket_address &address,
                                                                  int backlog = 128) noexcept {
  result<reloco::net::tcp_listener> s = reloco::net::tcp_listener::bind(address, backlog);
  if (s) {
    if (auto r = s->set_nonblocking(true); !r) {
      return reloco::unexpected(r.error());
    }
  }
  return s;
}
/** @brief `net::udp_socket::bind`, not blocking. */
[[nodiscard]] inline result<reloco::net::udp_socket> udp_bind(const reloco::net::socket_address &address) noexcept {
  result<reloco::net::udp_socket> s = reloco::net::udp_socket::bind(address);
  if (s) {
    if (auto r = s->set_nonblocking(true); !r) {
      return reloco::unexpected(r.error());
    }
  }
  return s;
}

namespace detail::fd {

[[nodiscard]] inline result<void> unblock(const reloco::net::tcp_connection &c) noexcept {
  return c.stream.set_nonblocking(true);
}
#if RELOCO_IO_HAS_POSIX
[[nodiscard]] inline result<void> unblock(const reloco::posix::unix_stream &s) noexcept {
  return s.set_nonblocking(true);
}
#endif

#if RELOCO_IO_HAS_POSIX

/** @brief Accepts a connection of @p Listener, a `tcp_listener` or `unix_listener`. */
template <typename Listener> class RELOCO_POINTER accept_socket_op {
public:
  using value_type = typename decltype(std::declval<const Listener &>().accept())::value_type;
  static constexpr io_events wanted = io_events::readable();

  explicit accept_socket_op(const Listener &on RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : on_(std::addressof(on)) {}
  [[nodiscard]] int fd() const noexcept {
    RELOCO_UNSAFE("on_ is the caller's listener, borrowed for the operation") { return on_->borrow().as_raw(); }
  }

  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    for (;;) {
      RELOCO_UNSAFE("on_ is the caller's listener, borrowed for the operation") {
        result<value_type> got = on_->accept();
        if (!got && got.error() == error::try_again) {
          return nullopt;
        }
        if (!got && got.error() == error::connection_aborted) {
          continue; // reset while it was queued: wait for the next one
        }
        if (got) {
          if (auto r = unblock(*got); !r) {
            return optional<result<value_type>>(reloco::unexpected(r.error()));
          }
        }
        return optional<result<value_type>>(std::move(got));
      }
    }
  }

private:
  value_ptr<const Listener> on_;
};

/** @brief Makes one connection. The socket is the operation's until it is connected. */
class tcp_connect_op {
public:
  using value_type = reloco::net::tcp_stream;
  static constexpr io_events wanted = io_events::writable();
  static constexpr bool owns_fd = true;

  explicit tcp_connect_op(const reloco::net::socket_address &to) noexcept : to_(to) {}
  /** @brief Only after an attempt that would block. */
  [[nodiscard]] int fd() const noexcept { return stream_.has_value() ? stream_->borrow().as_raw() : -1; }

  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    if (!stream_.has_value()) {
      result<value_type> begun = value_type::start_connect(to_);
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
  reloco::net::socket_address to_;
  optional<value_type> stream_{};
};

class RELOCO_POINTER receive_from_op {
public:
  using value_type = reloco::net::udp_socket::datagram;
  static constexpr io_events wanted = io_events::readable();

  receive_from_op(const reloco::net::udp_socket &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                  span<std::byte> buf RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : socket_(std::addressof(s)), buf_(buf) {}
  [[nodiscard]] int fd() const noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") { return socket_->borrow().as_raw(); }
  }
  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
      result<value_type> got = socket_->receive_from(buf_);
      if (!got && got.error() == error::try_again) {
        return nullopt;
      }
      return got;
    }
  }

private:
  value_ptr<const reloco::net::udp_socket> socket_;
  span<std::byte> buf_;
};

/** @brief Waits for the first datagram, and takes those that are there already with it. */
class RELOCO_POINTER receive_many_op {
public:
  using value_type = std::size_t;
  static constexpr io_events wanted = io_events::readable();

  receive_many_op(const reloco::net::udp_socket &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                  span<reloco::net::incoming_datagram> into RELOCO_LIFETIMEBOUND
                      RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : socket_(std::addressof(s)), into_(into) {}
  [[nodiscard]] int fd() const noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") { return socket_->borrow().as_raw(); }
  }
  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
      result<value_type> got = socket_->receive_many(into_);
      if (!got && got.error() == error::try_again) {
        return nullopt;
      }
      return got;
    }
  }

private:
  value_ptr<const reloco::net::udp_socket> socket_;
  span<reloco::net::incoming_datagram> into_;
};

class RELOCO_POINTER send_to_op {
public:
  using value_type = std::size_t;
  static constexpr io_events wanted = io_events::writable();

  send_to_op(const reloco::net::udp_socket &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
             span<const std::byte> data RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
             const reloco::net::socket_address &to) noexcept
      : socket_(std::addressof(s)), data_(data), to_(to) {}
  [[nodiscard]] int fd() const noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") { return socket_->borrow().as_raw(); }
  }
  [[nodiscard]] optional<result<std::size_t>> attempt() noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
      result<std::size_t> sent = socket_->send_to(data_, to_);
      if (!sent && sent.error() == error::try_again) {
        return nullopt;
      }
      return sent;
    }
  }

private:
  value_ptr<const reloco::net::udp_socket> socket_;
  span<const std::byte> data_;
  reloco::net::socket_address to_;
};

#else

/** @brief Hands @p call the address as the type requests take. */
template <typename Call>
[[nodiscard]] iocp_request with_sockaddr(const reloco::net::socket_address &address, Call call) noexcept {
  return reloco::net::detail::raw_address(address).pass(
      [&](const struct sockaddr *to, socklen_t) noexcept -> iocp_request {
        RELOCO_UNSAFE("raw_address holds the type its family names") {
          return address.is_ipv4() ? call(*reinterpret_cast<const sockaddr_in *>(to))
                                   : call(*reinterpret_cast<const sockaddr_in6 *>(to));
        }
      });
}

/** @brief Accepts a connection of a `tcp_listener`. */
template <typename Listener> class RELOCO_POINTER accept_socket_op {
public:
  using value_type = reloco::net::tcp_connection;

  explicit accept_socket_op(const Listener &on RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : on_(std::addressof(on)) {}

  [[nodiscard]] optional<result<value_type>> advance(const optional<result<std::size_t>> &last) noexcept {
    if (!last.has_value()) {
      return nullopt;
    }
    if (!*last) {
      const error e = last->error();
      if (e == error::connection_aborted || e == error::connection_reset) {
        return nullopt; // reset while it was queued: wait for the next one
      }
      return optional<result<value_type>>(reloco::unexpected(e));
    }
    RELOCO_UNSAFE("the outcome of an accept request is a new TCP socket, owned once here") {
      reloco::net::tcp_stream stream(reloco::windows::owned_socket::from_raw(static_cast<SOCKET>(**last)));
      const auto peer = stream.peer_address();
      if (!peer) {
        return optional<result<value_type>>(reloco::unexpected(peer.error()));
      }
      value_type got{std::move(stream), *peer};
      if (auto r = unblock(got); !r) {
        return optional<result<value_type>>(reloco::unexpected(r.error()));
      }
      return optional<result<value_type>>(result<value_type>(std::move(got)));
    }
  }
  [[nodiscard]] iocp_request next() noexcept {
    RELOCO_UNSAFE("on_ is the caller's listener, borrowed for the operation") {
      return iocp_request::accept(on_->borrow().as_raw());
    }
  }

private:
  value_ptr<const Listener> on_;
};

/** @brief Makes one connection. The socket is the operation's until it is connected. */
class tcp_connect_op {
public:
  using value_type = reloco::net::tcp_stream;

  explicit tcp_connect_op(const reloco::net::socket_address &to) noexcept : to_(to) {}

  [[nodiscard]] optional<result<value_type>> advance(const optional<result<std::size_t>> &last) noexcept {
    if (last.has_value()) {
      if (!*last) {
        return optional<result<value_type>>(reloco::unexpected(last->error()));
      }
      optional<value_type> done = std::exchange(stream_, nullopt);
      return optional<result<value_type>>(std::move(*done));
    }
    if (!stream_.has_value()) {
      auto s = reloco::windows::detail::make_socket(to_.is_ipv4() ? AF_INET : AF_INET6, SOCK_STREAM);
      if (!s) {
        return optional<result<value_type>>(reloco::unexpected(s.error()));
      }
      RELOCO_UNSAFE("made above as a TCP socket") { stream_.emplace(std::move(*s)); }
      if (auto r = stream_->set_nonblocking(true); !r) {
        return optional<result<value_type>>(reloco::unexpected(r.error()));
      }
    }
    return nullopt;
  }
  [[nodiscard]] iocp_request next() noexcept {
    return with_sockaddr(
        to_, [this](const auto &to) noexcept { return iocp_request::connect(stream_->borrow().as_raw(), to); });
  }

private:
  reloco::net::socket_address to_;
  optional<value_type> stream_{};
};

class RELOCO_POINTER receive_from_op {
public:
  using value_type = reloco::net::udp_socket::datagram;

  receive_from_op(const reloco::net::udp_socket &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                  span<std::byte> buf RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : socket_(std::addressof(s)), buf_(buf) {}

  [[nodiscard]] optional<result<value_type>> advance(const optional<result<std::size_t>> &last) noexcept {
    if (!last.has_value()) {
      return nullopt;
    }
    if (!*last) {
      return optional<result<value_type>>(reloco::unexpected(last->error()));
    }
    RELOCO_UNSAFE("Windows filled in length bytes of the address") {
      const auto from =
          reloco::net::detail::raw_address(reinterpret_cast<const sockaddr *>(&sender_.address), sender_.length)
              .to_socket_address();
      if (!from) {
        return optional<result<value_type>>(reloco::unexpected(from.error()));
      }
      return optional<result<value_type>>(value_type{**last, *from});
    }
  }
  [[nodiscard]] iocp_request next() noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
      return iocp_request::receive_from(socket_->borrow().as_raw(), buf_, sender_);
    }
  }

private:
  value_ptr<const reloco::net::udp_socket> socket_;
  span<std::byte> buf_;
  iocp_sender sender_{};
};

/** @brief Waits for the first datagram, and takes those that are there already with it. */
class RELOCO_POINTER receive_many_op {
public:
  using value_type = std::size_t;

  receive_many_op(const reloco::net::udp_socket &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                  span<reloco::net::incoming_datagram> into RELOCO_LIFETIMEBOUND
                      RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : socket_(std::addressof(s)), into_(into), first_(s, into.empty() ? span<std::byte>() : into[0].buffer) {}

  [[nodiscard]] optional<result<value_type>> advance(const optional<result<std::size_t>> &last) noexcept {
    if (into_.empty()) {
      return optional<result<value_type>>(std::size_t{0});
    }
    const auto got = first_.advance(last);
    if (!got.has_value()) {
      return nullopt;
    }
    if (!*got) {
      return optional<result<value_type>>(reloco::unexpected(got->error()));
    }
    into_[0].size = (*got)->size;
    into_[0].sender = (*got)->sender;
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
      return optional<result<value_type>>(1 + socket_->receive_waiting(into_.subspan(1)));
    }
  }
  [[nodiscard]] iocp_request next() noexcept { return first_.next(); }

private:
  value_ptr<const reloco::net::udp_socket> socket_;
  span<reloco::net::incoming_datagram> into_;
  receive_from_op first_;
};

class RELOCO_POINTER send_to_op {
public:
  using value_type = std::size_t;

  send_to_op(const reloco::net::udp_socket &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
             span<const std::byte> data RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
             const reloco::net::socket_address &to) noexcept
      : socket_(std::addressof(s)), data_(data), to_(to) {}

  [[nodiscard]] optional<result<value_type>> advance(const optional<result<std::size_t>> &last) const noexcept {
    return last;
  }
  [[nodiscard]] iocp_request next() noexcept {
    return with_sockaddr(to_, [this](const auto &to) noexcept {
      RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
        return iocp_request::send_to(socket_->borrow().as_raw(), data_, to);
      }
    });
  }

private:
  value_ptr<const reloco::net::udp_socket> socket_;
  span<const std::byte> data_;
  reloco::net::socket_address to_;
};

#endif // RELOCO_IO_HAS_POSIX

} // namespace detail::fd

/** @brief Runs `async_accept` on a `net::tcp_listener`. */
template <typename Reactor>
using tcp_accept_operation = fd_operation<Reactor, detail::fd::accept_socket_op<reloco::net::tcp_listener>>;
#if RELOCO_IO_HAS_POSIX
/** @brief Runs `async_accept` on a `posix::unix_listener`. */
template <typename Reactor>
using unix_accept_operation = fd_operation<Reactor, detail::fd::accept_socket_op<reloco::posix::unix_listener>>;
#endif
/** @brief Runs `async_tcp_connect`. */
template <typename Reactor> using tcp_connect_operation = fd_operation<Reactor, detail::fd::tcp_connect_op>;
/** @brief Runs `async_receive_from`. */
template <typename Reactor> using receive_from_operation = fd_operation<Reactor, detail::fd::receive_from_op>;
/** @brief Runs `async_receive_many`. */
template <typename Reactor> using receive_many_operation = fd_operation<Reactor, detail::fd::receive_many_op>;
/** @brief Runs `async_send_to`. */
template <typename Reactor> using send_to_operation = fd_operation<Reactor, detail::fd::send_to_op>;

// ---- the operations ---------------------------------------------------------------------------------------------
// The handler is `void(result<T>) noexcept`. Each takes an optional cancel_signal after the handler.

/** @brief Accepts a connection: a `net::tcp_connection`, the stream and where it came from. */
template <typename Reactor, typename Handler>
void async_accept(
    tcp_accept_operation<Reactor> &op, const reloco::net::tcp_listener &on RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::accept_socket_op<reloco::net::tcp_listener>(on), std::forward<Handler>(handler),
           cancel.as_ptr());
}

#if RELOCO_IO_HAS_POSIX
/** @brief Accepts a connection of this machine: a `posix::unix_stream`. */
template <typename Reactor, typename Handler>
void async_accept(
    unix_accept_operation<Reactor> &op, const reloco::posix::unix_listener &on RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::accept_socket_op<reloco::posix::unix_listener>(on), std::forward<Handler>(handler),
           cancel.as_ptr());
}

#endif
/** @brief Connects to one address: a `net::tcp_stream`. For all addresses of a name, see `tcp_connector`. */
template <typename Reactor, typename Handler>
void async_tcp_connect(
    tcp_connect_operation<Reactor> &op, const reloco::net::socket_address &to,
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::tcp_connect_op(to), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Receives one datagram into @p buf: its size and sender. What does not fit is lost. */
template <typename Reactor, typename Handler>
void async_receive_from(
    receive_from_operation<Reactor> &op, const reloco::net::udp_socket &s RELOCO_LIFETIME_CAPTURE_BY(op),
    span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::receive_from_op(s, buf), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Receives at least one datagram and up to `into.size()` that are waiting, each into its own buffer: their
 * number (see `udp_socket::receive_many`). */
template <typename Reactor, typename Handler>
void async_receive_many(
    receive_many_operation<Reactor> &op, const reloco::net::udp_socket &s RELOCO_LIFETIME_CAPTURE_BY(op),
    span<reloco::net::incoming_datagram> into RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::receive_many_op(s, into), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Sends @p data as one datagram: its size. */
template <typename Reactor, typename Handler>
void async_send_to(
    send_to_operation<Reactor> &op, const reloco::net::udp_socket &s RELOCO_LIFETIME_CAPTURE_BY(op),
    span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op), const reloco::net::socket_address &to,
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::send_to_op(s, data, to), std::forward<Handler>(handler), cancel.as_ptr());
}

namespace detail {
/** @brief A lookup that owns the name. */
struct resolve_work {
  string host{};
  std::uint16_t port{0};
  result<vector<reloco::net::socket_address>> operator()() noexcept { return reloco::net::resolve(host, port); }
};
} // namespace detail

/**
 * @brief Looks up a name on a thread of a `blocking_pool`, as the system's resolver blocks. One lookup at a time.
 * Destroying it waits for a lookup that has begun, which can take the resolver's time limit.
 */
template <typename Reactor> class resolve_operation {
public:
  using addresses = vector<reloco::net::socket_address>;
  using cancel_signal = typename Reactor::cancel_signal;

  resolve_operation(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND) noexcept
      : op_(r, pool) {}
  resolve_operation(const resolve_operation &) = delete;
  resolve_operation &operator=(const resolve_operation &) = delete;
  ~resolve_operation() = default;

  /** @brief Looks up @p host (see `net::resolve`); @p handler gets a `result<vector<socket_address>>`, best first, on
   * the reactor. Not while `busy()`. Ends with `operation_canceled` if @p cancel is emitted before the lookup begins.
   */
  template <typename Handler>
  void start(string host RELOCO_LIFETIME_CAPTURE_BY_THIS, std::uint16_t port,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    begin(std::move(host), port, std::forward<Handler>(handler), cancel.as_ptr());
  }
  /** @brief Takes the lookup back if it has not begun. @return Whether it had not. */
  bool cancel() noexcept { return op_.cancel(); }
  [[nodiscard]] bool busy() const noexcept { return op_.busy(); }

private:
  template <typename Handler>
  void begin(string &&host, std::uint16_t port, Handler &&handler, value_ptr<const cancel_signal> cancel) noexcept {
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    work_.host = std::move(host);
    work_.port = port;
    RELOCO_UNSAFE(
        "work_ does not move, and op_, destroyed first, takes the work back or waits for it; cancel is null or "
        "the signal start() captured") {
      const detail::awaited_work<detail::resolve_work> on_pool{std::addressof(work_)};
      if (cancel) {
        op_.start(on_pool, std::forward<Handler>(handler), *cancel);
      } else {
        op_.start(on_pool, std::forward<Handler>(handler));
      }
    }
  }

  detail::resolve_work work_{};
  blocking_op<Reactor, addresses> op_; // destroyed first
};

/**
 * @brief Connects to whichever of a server's addresses answers first ("happy eyeballs", RFC 8305), so that one that is
 * broken, such as IPv6 on a network that only pretends to have it, does not hold up the others.
 *
 * It tries the addresses in their order, but alternating between IPv6 and IPv4. The next one starts when the last one
 * has failed, or has not answered for a quarter of a second, with at most four at a time. The first connection wins and
 * the others are closed. If none succeeds the handler gets the error of the last address, whichever failed last.
 */
template <typename Reactor> class tcp_connector {
public:
  using stream = reloco::net::tcp_stream;
  using addresses = vector<reloco::net::socket_address>;
  using handler_type = inplace_function<void(result<stream>), RELOCO_IO_HANDLER_CAPACITY>;
  using cancel_signal = typename Reactor::cancel_signal;
  static constexpr std::size_t max_attempts = 4;

  explicit tcp_connector(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), strand_(r), attempts_{{{r, strand_}, {r, strand_}, {r, strand_}, {r, strand_}}},
        step_(r, strand_), done_(r) {
    // The handlers reach this connector through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("a connector does not move, and what holds its handlers dies with it, so they never run on a dead "
                  "one") {
      const detail::pinned_self<tcp_connector> self(this);
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept {
        self->due_ = true;
        self->step();
      });
      step_.on_run([self]() noexcept { self->step(); });
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->cancel(); });
    }
  }
  tcp_connector(const tcp_connector &) = delete;
  tcp_connector &operator=(const tcp_connector &) = delete;
  /** @brief Closes what is being connected. The handler does not run. */
  ~tcp_connector() = default;

  /** @brief Connects to one of @p to; @p handler gets the `result<tcp_stream>` on the reactor. `invalid_argument` if
   * there are none. Not while `busy()`. Ends with `operation_canceled` when @p cancel is emitted. */
  template <typename Handler>
  void start(addresses to RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    begin(std::move(to), std::forward<Handler>(handler), cancel.as_ptr());
  }

  /** @brief Ends it with `operation_canceled`, unless there is a connection already. Any thread. */
  void cancel() noexcept {
    if (busy()) {
      cancel_requested_.store(true, std::memory_order_release);
      (void)step_.post();
    }
  }
  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  template <typename Handler>
  void begin(addresses &&to, Handler &&handler, value_ptr<const cancel_signal> cancel) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<stream>>,
                  "io: the handler must be callable noexcept with result<tcp_stream>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    to_ = std::move(to);
    alternate(to_);
    handler_ = std::forward<Handler>(handler);
    cancel_requested_.store(false, std::memory_order_relaxed);
    busy_.store(true, std::memory_order_release);
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null (checked above) and is the signal start() captured, which outlives this; the "
                    "slot disconnects when it ends or dies") {
        slot_.connect(*cancel);
      }
    }
    begun_.store(true, std::memory_order_release); // hands the fields above to the strand
    (void)step_.post();
  }

  /** @brief Reorders @p to so that IPv6 and IPv4 take turns, each in its order. */
  static void alternate(addresses &to) noexcept {
    for (std::size_t i = 1; i < to.size(); ++i) {
      std::size_t other = i;
      while (other < to.size() && to[other].is_ipv6() == to[i - 1].is_ipv6()) {
        ++other;
      }
      if (other == to.size()) {
        return;
      }
      const reloco::net::socket_address next = to[other];
      for (; other > i; --other) {
        to[other] = to[other - 1];
      }
      to[i] = next;
    }
  }

  // Everything from here to deliver() runs on the strand, one at a time.

  void step() noexcept {
    if (begun_.exchange(false, std::memory_order_acq_rel)) {
      active_ = true;
      over_ = false;
      due_ = true;
      next_ = 0;
      failed_ = 0;
      last_ = error::invalid_argument;
    }
    if (!active_) {
      return; // a cancellation that came too late
    }
    if (!over_ && cancel_requested_.load(std::memory_order_acquire)) {
      last_ = error::operation_canceled;
      give_up();
    }
    if (!over_ && next_ < to_.size() && (due_ || running_ == 0) && running_ < max_attempts) {
      const reloco::net::socket_address to = to_[next_];
      ++next_;
      attempt(to);
    }
    if (running_ == 0) {
      active_ = false;
      (void)timer_.cancel();
      (void)done_.post(); // nothing of *this after this line
    }
  }

  void attempt(const reloco::net::socket_address &to) noexcept {
    ++running_;
    due_ = false;
    RELOCO_UNSAFE("as in the constructor; reactor_ is the constructor's reactor, which outlives this") {
      const detail::pinned_self<tcp_connector> self(this);
      if (next_ < to_.size()) {
        timer_.start_after(*reactor_, duration::from_millis(250));
      }
      for (auto &a : attempts_) {
        if (!a.busy()) { // fewer than max_attempts were running
          a.start(
              detail::fd::tcp_connect_op(to),
              [self, nth = next_](result<stream> s) noexcept { self->attempted(std::move(s), nth); }, nullptr);
          return;
        }
      }
    }
  }

  /** @param nth its place among the addresses, from 1. */
  void attempted(result<stream> &&s, std::size_t nth) noexcept {
    --running_;
    if (s) {
      if (!won_.has_value()) { // a second one that came at the same moment is closed here
        won_.emplace(std::move(*s));
        give_up();
      }
    } else if (!over_) {
      if (nth > failed_) { // an earlier address may take longer to fail
        failed_ = nth;
        last_ = s.error();
      }
      due_ = true; // do not wait for the timer
    }
    step();
  }

  /** @brief Starts nothing more, and ends what is running. */
  void give_up() noexcept {
    over_ = true;
    (void)timer_.cancel();
    for (auto &a : attempts_) {
      a.cancel();
    }
  }

  /** @brief Not on the strand, so that the handler may destroy this. Nothing of *this is touched after it is called. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    optional<stream> won = std::exchange(won_, nullopt);
    handler_type handler = std::exchange(handler_, handler_type{});
    const error last = last_;
    to_.clear();
    busy_.store(false, std::memory_order_release);
    if (won.has_value()) {
      handler(result<stream>(std::move(*won)));
    } else {
      handler(result<stream>(reloco::unexpected(last)));
    }
  }

  value_ptr<const Reactor> reactor_;
  handler_type handler_{};
  addresses to_{};
  std::size_t next_{0};
  std::size_t running_{0};
  std::size_t failed_{0}; // the last address that failed, from 1: last_ is its error
  optional<stream> won_{};
  error last_{};
  bool active_{false};
  bool over_{false};
  bool due_{false};
  std::atomic<bool> begun_{false};
  std::atomic<bool> cancel_requested_{false};
  std::atomic<bool> busy_{false};
  typename Reactor::strand strand_; // destroyed after everything that runs on it
  array<tcp_connect_operation<Reactor>, max_attempts> attempts_;
  typename Reactor::timer timer_{};
  typename Reactor::completion step_;
  typename Reactor::completion done_;
  typename Reactor::cancel_slot slot_{};
  typename Reactor::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

namespace detail {
/** @brief The operation that looks up names with a @p Source: `resolve_operation`, or that of `dns.hpp`. */
template <typename Reactor, typename Source> struct lookup_with;
template <typename Reactor> struct lookup_with<Reactor, blocking_pool> {
  using type = resolve_operation<Reactor>;
};
} // namespace detail

/**
 * @brief Connects to a server by name: looks it up and connects to whichever of its addresses answers first
 * (`tcp_connector`). One connection at a time.
 *
 * With a `blocking_pool`, a thread of it asks the system's resolver (`resolve_operation`). A lookup that has begun
 * cannot be interrupted: a cancellation, or the destructor, waits until the resolver gives up. With a
 * `net::dns::resolver_config`, the reactor asks the servers itself (`dns_lookup` of `dns.hpp`, to be included), which
 * needs no thread and ends at once.
 */
template <typename Reactor, typename Source = blocking_pool> class host_connector {
public:
  using stream = reloco::net::tcp_stream;
  using handler_type = inplace_function<void(result<stream>), RELOCO_IO_HANDLER_CAPACITY>;
  using cancel_signal = typename Reactor::cancel_signal;

  host_connector(const Reactor &r RELOCO_LIFETIMEBOUND, const Source &names RELOCO_LIFETIMEBOUND) noexcept
      : stop_(r), done_(r), connector_(r), lookup_(r, names) {
    // The handlers reach this connector through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("a connector does not move, and what holds its handlers dies with it, so they never run on a dead "
                  "one") {
      const detail::pinned_self<host_connector> self(this);
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { (void)self->stop_.emit(); });
    }
  }
  host_connector(const host_connector &) = delete;
  host_connector &operator=(const host_connector &) = delete;
  ~host_connector() = default;

  /** @brief Connects to @p port of @p host, a name or an IP address; @p handler gets the `result<tcp_stream>` on the
   * reactor: `not_found` if there is no such name. Not while `busy()`. Ends with `operation_canceled` when @p cancel is
   * emitted. */
  template <typename Handler>
  void start(string host RELOCO_LIFETIME_CAPTURE_BY_THIS, std::uint16_t port,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    begin(std::move(host), port, std::forward<Handler>(handler), cancel.as_ptr());
  }
  /** @brief Ends it with `operation_canceled`, unless there is a connection already. Any thread. */
  void cancel() const noexcept {
    if (busy()) {
      (void)stop_.emit();
    }
  }
  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  template <typename Handler>
  void begin(string &&host, std::uint16_t port, Handler &&handler, value_ptr<const cancel_signal> cancel) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<stream>>,
                  "io: the handler must be callable noexcept with result<tcp_stream>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    handler_ = std::forward<Handler>(handler);
    stop_.reset();
    busy_.store(true, std::memory_order_release);
    RELOCO_UNSAFE("as in the constructor; cancel is null or the signal start() captured, which outlives this, and the "
                  "slot disconnects when it ends or dies") {
      if (cancel) {
        slot_.connect(*cancel);
      }
      const detail::pinned_self<host_connector> self(this);
      lookup_.start(
          std::move(host), port,
          [self](result<vector<reloco::net::socket_address>> to) noexcept { self->found(std::move(to)); }, stop_);
    }
  }

  void found(result<vector<reloco::net::socket_address>> &&to) noexcept {
    if (!to) {
      end(reloco::unexpected(to.error()));
      return;
    }
    RELOCO_UNSAFE("as in the constructor") {
      const detail::pinned_self<host_connector> self(this);
      connector_.start(std::move(*to), [self](result<stream> s) noexcept { self->end(std::move(s)); }, stop_);
    }
  }

  void end(result<stream> &&s) noexcept {
    outcome_.emplace(std::move(s));
    (void)done_.post(); // nothing of *this after this line
  }

  /** @brief Not in a handler of a member, so that the caller's may destroy this. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    optional<result<stream>> outcome = std::exchange(outcome_, nullopt);
    handler_type handler = std::exchange(handler_, handler_type{});
    busy_.store(false, std::memory_order_release);
    handler(std::move(*outcome));
  }

  handler_type handler_{};
  optional<result<stream>> outcome_{};
  std::atomic<bool> busy_{false};
  cancel_signal stop_; // destroyed after everything that waits for it
  typename Reactor::completion done_;
  typename Reactor::cancel_slot slot_{};
  tcp_connector<Reactor> connector_;
  typename detail::lookup_with<Reactor, Source>::type lookup_;
};

} // namespace reloco::io

namespace reloco {

template <typename Platform>
struct RELOCO_UNSAFE("a blocking_op, which is Send, and the name it looks up, which only its work reads while it runs")
    is_send<io::resolve_operation<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::resolve_operation<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "under a multi-threaded reactor the connector's callbacks run one at a time, on its strand, which "
    "begun_ and done_ order with its owner; the handler is Send (start requires it), and the reactor is "
    "Sync and outlives it")
    is_send<io::tcp_connector<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::tcp_connector<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform, typename Source>
struct RELOCO_UNSAFE(
    "a lookup and a tcp_connector, both Send, that run one after the other, each step begun by the last "
    "one's handler; the handler is Send (start requires it)")
    is_send<io::host_connector<io::basic_reactor<Platform, io::multi_threaded>, Source>> : std::true_type {};
template <typename Platform, typename Source>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic, and emits a signal")
    is_sync<io::host_connector<io::basic_reactor<Platform, io::multi_threaded>, Source>> : std::true_type {};

} // namespace reloco

#include "async_fd.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

// The same as awaitables: `co_await` yields the `result<T>` that the handler above gets.

/** @brief Accepts a connection: a `net::tcp_connection`, the stream and where it came from. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::accept_socket_op<reloco::net::tcp_listener>>
async_accept(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::net::tcp_listener &on RELOCO_LIFETIMEBOUND,
             optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::accept_socket_op<reloco::net::tcp_listener>(on), cancel.as_ptr()};
}

#if RELOCO_IO_HAS_POSIX
/** @brief Accepts a connection of this machine: a `posix::unix_stream`. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::accept_socket_op<reloco::posix::unix_listener>>
async_accept(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::posix::unix_listener &on RELOCO_LIFETIMEBOUND,
             optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::accept_socket_op<reloco::posix::unix_listener>(on), cancel.as_ptr()};
}

#endif
/** @brief Connects to one address: a `net::tcp_stream`. For all addresses of a name, see `tcp_connector`. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::tcp_connect_op>
async_tcp_connect(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::net::socket_address &to,
                  optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::tcp_connect_op(to), cancel.as_ptr()};
}

/** @brief Receives one datagram into @p buf: its size and sender. What does not fit is lost. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::receive_from_op>
async_receive_from(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::net::udp_socket &s RELOCO_LIFETIMEBOUND,
                   span<std::byte> buf RELOCO_LIFETIMEBOUND,
                   optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::receive_from_op(s, buf), cancel.as_ptr()};
}

/** @brief Receives at least one datagram and up to `into.size()` that are waiting, each into its own buffer: their
 * number (see `udp_socket::receive_many`). */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::receive_many_op>
async_receive_many(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::net::udp_socket &s RELOCO_LIFETIMEBOUND,
                   span<reloco::net::incoming_datagram> into RELOCO_LIFETIMEBOUND,
                   optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::receive_many_op(s, into), cancel.as_ptr()};
}

/** @brief Sends @p data as one datagram: its size. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::send_to_op>
async_send_to(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::net::udp_socket &s RELOCO_LIFETIMEBOUND,
              span<const std::byte> data RELOCO_LIFETIMEBOUND, const reloco::net::socket_address &to,
              optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::send_to_op(s, data, to), cancel.as_ptr()};
}

/** @brief `co_await`: looks up @p host on a thread of @p pool (see `net::resolve`). Yields a
 * `vector<socket_address>`, best first. Ends with `operation_canceled` if @p cancel is emitted before the lookup
 * begins. */
template <typename Reactor>
blocking_awaiter<Reactor, detail::resolve_work>
resolve(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND, string host,
        std::uint16_t port,
        optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return blocking_awaiter<Reactor, detail::resolve_work>(r, pool, detail::resolve_work{std::move(host), port},
                                                         cancel.as_ptr());
}

/** @brief Awaitable of `connect_any`: one run of a `tcp_connector`. */
template <typename Reactor> class [[nodiscard]] RELOCO_OWNER connect_any_awaiter {
public:
  using stream = reloco::net::tcp_stream;

  connect_any_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, vector<reloco::net::socket_address> to,
                      value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : to_(std::move(to)), cancel_(cancel), connector_(r) {}
  connect_any_awaiter(const connect_any_awaiter &) = delete;
  connect_any_awaiter &operator=(const connect_any_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    // The handler reaches this awaiter through a raw pointer, as connector_ holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this awaiter does not move while suspended (its coroutine frame holds it), and connector_, destroyed "
        "first, drops the handler, so it never runs on a dead awaiter; cancel_ outlives it") {
      const detail::pinned_self<connect_any_awaiter> self(this);
      auto handler = [self](result<stream> s) noexcept { self->finish(std::move(s)); };
      if (cancel_) {
        connector_.start(std::move(to_), handler, *cancel_);
      } else {
        connector_.start(std::move(to_), handler);
      }
    }
    return sync_.finish_setup(); // nothing of *this after this line
  }

  [[nodiscard]] result<stream> await_resume() noexcept {
    optional<result<stream>> outcome = std::exchange(outcome_, nullopt);
    return std::move(*outcome);
  }

private:
  void finish(result<stream> &&s) noexcept {
    outcome_.emplace(std::move(s));
    sync_.complete(); // may resume, and so destroy, *this
  }

  vector<reloco::net::socket_address> to_;
  value_ptr<const typename Reactor::cancel_signal> cancel_;
  optional<result<stream>> outcome_{};
  detail::wait_sync sync_{};
  tcp_connector<Reactor> connector_; // destroyed first
};

/** @brief `co_await`: connects to whichever of @p to answers first (see `tcp_connector`). Yields a `tcp_stream`. Ends
 * with `operation_canceled` when @p cancel is emitted. */
template <typename Reactor>
connect_any_awaiter<Reactor>
connect_any(const Reactor &r RELOCO_LIFETIMEBOUND, vector<reloco::net::socket_address> to,
            optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return connect_any_awaiter<Reactor>(r, std::move(to), cancel.as_ptr());
}

/** @brief Awaitable of `connect_host`, and of `resolve` with DNS: one run of an @p Operation, a `host_connector` or a
 * `dns_lookup`, which yields a @p Value. */
template <typename Reactor, typename Operation, typename Source, typename Value>
class [[nodiscard]] RELOCO_OWNER host_awaiter {
public:
  host_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, const Source &names RELOCO_LIFETIMEBOUND, string host,
               std::uint16_t port,
               value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : host_(std::move(host)), port_(port), cancel_(cancel), operation_(r, names) {}
  host_awaiter(const host_awaiter &) = delete;
  host_awaiter &operator=(const host_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    // The handler reaches this awaiter through a raw pointer, as operation_ holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this awaiter does not move while suspended (its coroutine frame holds it), and operation_, destroyed "
        "first, drops the handler, so it never runs on a dead awaiter; cancel_ outlives it") {
      const detail::pinned_self<host_awaiter> self(this);
      auto handler = [self](result<Value> s) noexcept { self->finish(std::move(s)); };
      if (cancel_) {
        operation_.start(std::move(host_), port_, handler, *cancel_);
      } else {
        operation_.start(std::move(host_), port_, handler);
      }
    }
    return sync_.finish_setup(); // nothing of *this after this line
  }

  [[nodiscard]] result<Value> await_resume() noexcept {
    optional<result<Value>> outcome = std::exchange(outcome_, nullopt);
    return std::move(*outcome);
  }

private:
  void finish(result<Value> &&s) noexcept {
    outcome_.emplace(std::move(s));
    sync_.complete(); // may resume, and so destroy, *this
  }

  string host_;
  std::uint16_t port_;
  value_ptr<const typename Reactor::cancel_signal> cancel_;
  optional<result<Value>> outcome_{};
  detail::wait_sync sync_{};
  Operation operation_; // destroyed first
};

/** @brief `co_await`: connects to @p port of @p host, a name or an IP address. @p names, a `blocking_pool` or a
 * `net::dns::resolver_config`, says how it is looked up (see `host_connector`). Yields a `tcp_stream`. Ends with
 * `operation_canceled` when @p cancel is emitted. */
template <typename Reactor, typename Source>
host_awaiter<Reactor, host_connector<Reactor, Source>, Source, reloco::net::tcp_stream>
connect_host(const Reactor &r RELOCO_LIFETIMEBOUND, const Source &names RELOCO_LIFETIMEBOUND, string host,
             std::uint16_t port,
             optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, names, std::move(host), port, cancel.as_ptr()};
}

} // namespace reloco::io

namespace reloco {

template <typename Platform>
struct RELOCO_UNSAFE("a tcp_connector, which is Send, whose handler runs once and is ordered with the setup by "
                     "wait_sync's countdown; the coroutine it resumes was checked Send where it suspended "
                     "(await_suspend requires it, rule T4)")
    is_send<io::connect_any_awaiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform, typename Operation, typename Source, typename Value>
struct RELOCO_UNSAFE("the operation has to be Send; otherwise as connect_any_awaiter")
    is_send<io::host_awaiter<io::basic_reactor<Platform, io::multi_threaded>, Operation, Source, Value>>
    : is_send<Operation> {};

} // namespace reloco

#endif // RELOCO_HAS_COROUTINES

#else
#define RELOCO_IO_HAS_SOCKETS 0
#endif
