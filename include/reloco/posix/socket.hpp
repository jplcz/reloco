// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file socket.hpp
 * @brief Blocking sockets, after Rust's `std::net` and `std::os::unix::net`: `tcp_listener`, `tcp_stream`,
 * `udp_socket`, `unix_listener`, `unix_stream`, `unix_datagram`, and the addresses they use. Empty unless
 * `RELOCO_HAS_POSIX_OS`.
 *
 * @code
 * using namespace reloco::posix;
 * auto listener = tcp_listener::bind(socket_address(ipv4_address::loopback(), 0));
 * auto client = tcp_stream::connect(*listener->local_address());
 * auto accepted = listener->accept(); // {stream, peer}
 * auto ok = client->write_all(bytes);
 * @endcode
 *
 * The path of a Unix socket is a file, except that `@name` is a name in Linux's abstract namespace: there is no file,
 * and the name is free again once the socket is closed. Elsewhere `@name` is `error::unsupported_operation`. A file
 * whose name begins with `@` is `./@name`.
 *
 * Descriptors are close-on-exec, and writing to a closed peer fails with `error::broken_pipe` instead of raising
 * `SIGPIPE`. For io/fd_ops.hpp, call `set_nonblocking(true)` and pass `borrow().as_raw()`.
 */

#include "syscall.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../array.hpp"
#include "../duration.hpp"
#include "../inline_vector.hpp"
#include "../net/address.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "../vector.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <utility>

#include "../net/detail/raw_address.hpp"
#include "../net/detail/udp_extras.hpp"

namespace reloco::posix {

using net::ipv4_address;
using net::ipv6_address;
using net::shutdown_mode;
using net::socket_address;

namespace detail {

using net::detail::raw_address;

#if defined(MSG_NOSIGNAL)
inline constexpr int send_flags = MSG_NOSIGNAL;
#else
inline constexpr int send_flags = 0; // prepare() sets SO_NOSIGPIPE
#endif

template <typename Value>
[[nodiscard]] result<void> set_option(c_fd fd, int level, int option, const Value &value) noexcept {
  RELOCO_UNSAFE("setsockopt reads sizeof(value) bytes of value") {
    return check(::setsockopt(fd.as_raw(), level, option, &value, sizeof(value)));
  }
}

/** @brief What a new socket needs on systems whose creating call takes no flags. */
[[nodiscard]] inline result<owned_c_fd> prepare(result<owned_c_fd> fd) noexcept {
#if !defined(SOCK_CLOEXEC)
  if (fd) {
    if (const result<void> r = set_close_on_exec(fd->borrow()); !r) {
      return reloco::unexpected(r.error());
    }
  }
#endif
#if !defined(MSG_NOSIGNAL) && defined(SO_NOSIGPIPE)
  if (fd) {
    if (const result<void> r = set_option(fd->borrow(), SOL_SOCKET, SO_NOSIGPIPE, 1); !r) {
      return reloco::unexpected(r.error());
    }
  }
#endif
  return fd;
}

[[nodiscard]] RELOCO_NOINLINE inline result<owned_c_fd> make_socket(int family, int type) noexcept {
  RELOCO_FAULT_FAIL(fault::socket_create, error::too_many_open_files);
#if defined(SOCK_CLOEXEC)
  type |= SOCK_CLOEXEC;
#endif
  RELOCO_UNSAFE("socket returns a new descriptor") { return prepare(adopt(::socket(family, type, 0))); }
}

[[nodiscard]] RELOCO_NOINLINE inline result<void> bind_to(c_fd fd, const raw_address &address) noexcept {
  RELOCO_FAULT_FAIL(fault::socket_bind, error::address_in_use);
  return check(address.pass([&](const struct sockaddr *to, socklen_t length) noexcept {
    RELOCO_UNSAFE("to is an address of length bytes") { return ::bind(fd.as_raw(), to, length); }
  }));
}

[[nodiscard]] inline result<void> connect_to(c_fd fd, const raw_address &address) noexcept {
  RELOCO_FAULT_FAIL(fault::socket_connect, error::connection_refused);
  const int r = address.pass([&](const struct sockaddr *to, socklen_t length) noexcept {
    RELOCO_UNSAFE("to is an address of length bytes") { return ::connect(fd.as_raw(), to, length); }
  });
  if (r == 0 || errno != EINTR) {
    return check(r);
  }
  // The connection goes on in the background, and connecting again would fail: wait for the outcome instead.
  struct pollfd ready = {};
  ready.fd = fd.as_raw();
  ready.events = POLLOUT;
  const int polled = retry([&]() noexcept {
    RELOCO_UNSAFE("poll reads and writes the one pollfd") { return ::poll(&ready, 1, -1); }
  });
  if (polled < 0) {
    return check(polled);
  }
  int failure = 0;
  socklen_t length = sizeof(failure);
  RELOCO_UNSAFE("getsockopt writes the int it is given the size of") {
    if (::getsockopt(fd.as_raw(), SOL_SOCKET, SO_ERROR, &failure, &length) != 0) {
      return reloco::unexpected(from_errno(errno));
    }
  }
  if (failure != 0) {
    return reloco::unexpected(from_errno(failure));
  }
  return {};
}

/** @brief Begins to connect without waiting; `take_error` tells the outcome once @p fd is ready for writing. */
[[nodiscard]] inline result<void> start_connect_to(c_fd fd, const raw_address &address) noexcept {
  RELOCO_FAULT_FAIL(fault::socket_connect, error::connection_refused);
  const int r = address.pass([&](const struct sockaddr *to, socklen_t length) noexcept {
    RELOCO_UNSAFE("to is an address of length bytes") { return ::connect(fd.as_raw(), to, length); }
  });
  if (r != 0 && errno != EINPROGRESS && errno != EINTR) { // interrupted, it goes on in the background
    return reloco::unexpected(from_errno(errno));
  }
  return {};
}

/** @brief Two Unix sockets of @p type connected to each other. */
[[nodiscard]] inline result<std::pair<owned_c_fd, owned_c_fd>> make_socket_pair(int type) noexcept {
  RELOCO_FAULT_FAIL(fault::socket_create, error::too_many_open_files);
#if defined(SOCK_CLOEXEC)
  type |= SOCK_CLOEXEC;
#endif
  array<int, 2> fds{};
  RELOCO_UNSAFE("socketpair fills fds with two new descriptors, each owned once here") {
    if (::socketpair(AF_UNIX, type, 0, fds.data()) != 0) {
      return reloco::unexpected(from_errno(errno));
    }
    owned_c_fd first = owned_c_fd::from_raw(fds[0]);
    owned_c_fd second = owned_c_fd::from_raw(fds[1]);
    result<owned_c_fd> a = prepare(std::move(first));
    result<owned_c_fd> b = prepare(std::move(second));
    if (!a) {
      return reloco::unexpected(a.error());
    }
    if (!b) {
      return reloco::unexpected(b.error());
    }
    return std::pair<owned_c_fd, owned_c_fd>(std::move(*a), std::move(*b));
  }
}

[[nodiscard]] inline result<owned_c_fd> accept_from(c_fd fd, raw_address &peer) noexcept {
  RELOCO_FAULT_FAIL(fault::socket_accept, error::too_many_open_files);
  const int accepted = retry([&]() noexcept {
    return peer.receive([&](struct sockaddr *from, socklen_t *length) noexcept {
      RELOCO_UNSAFE("from has room for *length bytes") {
#if defined(SOCK_CLOEXEC)
        return ::accept4(fd.as_raw(), from, length, SOCK_CLOEXEC);
#else
        return ::accept(fd.as_raw(), from, length);
#endif
      }
    });
  });
  RELOCO_UNSAFE("accept returns a new descriptor") { return prepare(adopt(accepted)); }
}

[[nodiscard]] RELOCO_NOINLINE inline result<socket_address> local_address_of(c_fd fd) noexcept {
  raw_address address;
  const int r = address.receive([&](struct sockaddr *to, socklen_t *length) noexcept {
    RELOCO_UNSAFE("to has room for *length bytes") { return ::getsockname(fd.as_raw(), to, length); }
  });
  if (r != 0) {
    return reloco::unexpected(from_errno(errno));
  }
  return address.to_socket_address();
}

[[nodiscard]] inline result<socket_address> peer_address_of(c_fd fd) noexcept {
  raw_address address;
  const int r = address.receive([&](struct sockaddr *to, socklen_t *length) noexcept {
    RELOCO_UNSAFE("to has room for *length bytes") { return ::getpeername(fd.as_raw(), to, length); }
  });
  if (r != 0) {
    return reloco::unexpected(from_errno(errno));
  }
  return address.to_socket_address();
}

/** @brief The error for a `getaddrinfo` result other than 0. */
[[nodiscard]] inline error from_resolver_error(int e) noexcept {
  switch (e) {
  case EAI_NONAME:
#if defined(EAI_NODATA) && EAI_NODATA != EAI_NONAME
  case EAI_NODATA:
#endif
    return error::not_found;
  case EAI_AGAIN:
    return error::try_again;
  case EAI_MEMORY:
    return error::allocation_failed;
  case EAI_SYSTEM:
    return from_errno(errno);
  default:
    return error::io_error;
  }
}

[[nodiscard]] inline result<std::size_t> byte_count(ssize_t n) noexcept {
  if (n < 0) {
    return reloco::unexpected(from_errno(errno));
  }
  return static_cast<std::size_t>(n);
}

/** @brief What every socket type has: its descriptor and options. */
class socket_base {
public:
  /** @brief The socket's descriptor, for calls not covered here. */
  [[nodiscard]] c_fd borrow() const noexcept RELOCO_LIFETIMEBOUND { return fd_.borrow(); }
  /** @brief Gives up the descriptor. */
  [[nodiscard]] owned_c_fd into_fd() && noexcept { return std::move(fd_); }

  /** @brief With true, calls that would wait fail with `error::try_again` instead. */
  result<void> set_nonblocking(bool nonblocking) const noexcept {
    const int fd = fd_.borrow().as_raw();
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0) {
      return check(flags);
    }
    return check(::fcntl(fd, F_SETFL, nonblocking ? flags | O_NONBLOCK : flags & ~O_NONBLOCK));
  }

  /** @brief The error the socket holds, such as why a connection begun with `start_connect` failed; clears it. */
  result<void> take_error() const noexcept {
    int failure = 0;
    socklen_t length = sizeof(failure);
    RELOCO_UNSAFE("getsockopt writes the int it is given the size of") {
      if (::getsockopt(fd_.borrow().as_raw(), SOL_SOCKET, SO_ERROR, &failure, &length) != 0) {
        return reloco::unexpected(from_errno(errno));
      }
    }
    if (failure != 0) {
      return reloco::unexpected(from_errno(failure));
    }
    return {};
  }

  /** @brief How long receiving waits before failing with `error::try_again`; nothing means forever, 0 is an error. */
  result<void> set_read_timeout(const optional<duration> &timeout) const noexcept {
    return set_timeout(SO_RCVTIMEO, timeout);
  }
  /** @brief As `set_read_timeout`, for sending. */
  result<void> set_write_timeout(const optional<duration> &timeout) const noexcept {
    return set_timeout(SO_SNDTIMEO, timeout);
  }

protected:
  explicit socket_base(owned_c_fd &&fd) noexcept : fd_(std::move(fd)) {}
  socket_base(socket_base &&) noexcept = default;
  socket_base &operator=(socket_base &&) noexcept = default;
  ~socket_base() = default;

private:
  result<void> set_timeout(int option, const optional<duration> &timeout) const noexcept {
    struct timeval value = {}; // zero waits forever
    if (timeout) {
      if (timeout->is_zero()) {
        return reloco::unexpected(error::invalid_argument);
      }
      constexpr auto most = std::numeric_limits<std::int32_t>::max(); // seconds: 68 years, and fits any time_t
      const std::uint64_t seconds = timeout->as_secs();
      value.tv_sec = seconds > static_cast<std::uint64_t>(most) ? most : static_cast<std::int32_t>(seconds);
      value.tv_usec = static_cast<std::int32_t>(timeout->subsec_micros());
      if (value.tv_sec == 0 && value.tv_usec == 0) {
        value.tv_usec = 1; // rounding down must not turn a short wait into an endless one
      }
    }
    return set_option(borrow(), SOL_SOCKET, option, value);
  }

  owned_c_fd fd_;
};

/** @brief What connected byte streams share. Reading and writing are `const`: threads may do both at once. */
class stream_socket : public socket_base {
public:
  /** @brief Reads up to `out.size()` bytes; 0 once the peer has finished writing. */
  result<std::size_t> read(span<std::byte> out) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_read, error::connection_reset);
    return byte_count(retry([&]() noexcept {
      RELOCO_UNSAFE("recv writes at most out.size() bytes of out") {
        return ::recv(borrow().as_raw(), out.data(), out.size(), 0);
      }
    }));
  }

  /** @brief Fills @p out; `error::out_of_range` if the peer finishes first. */
  result<void> read_exact(span<std::byte> out) const noexcept {
    while (!out.empty()) {
      const result<std::size_t> n = read(out);
      if (!n) {
        return reloco::unexpected(n.error());
      }
      if (*n == 0) {
        return reloco::unexpected(error::out_of_range);
      }
      out = out.subspan(*n);
    }
    return {};
  }

  /** @brief Writes up to `bytes.size()` bytes; returns how many. */
  result<std::size_t> write(span<const std::byte> bytes) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_write, error::connection_reset);
    return byte_count(retry([&]() noexcept {
      RELOCO_UNSAFE("send reads at most bytes.size() bytes of bytes") {
        return ::send(borrow().as_raw(), bytes.data(), bytes.size(), send_flags);
      }
    }));
  }

  /** @brief Writes all of @p bytes. */
  result<void> write_all(span<const std::byte> bytes) const noexcept {
    while (!bytes.empty()) {
      const result<std::size_t> n = write(bytes);
      if (!n) {
        return reloco::unexpected(n.error());
      }
      if (*n == 0) {
        return reloco::unexpected(error::io_error);
      }
      bytes = bytes.subspan(*n);
    }
    return {};
  }

  /** @brief Closes one or both directions; after `write`, the peer reads the end of the stream. */
  result<void> shutdown(shutdown_mode mode) const noexcept {
    const int how = mode == shutdown_mode::read ? SHUT_RD : mode == shutdown_mode::write ? SHUT_WR : SHUT_RDWR;
    return check(::shutdown(borrow().as_raw(), how));
  }

protected:
  using socket_base::socket_base;
  stream_socket(stream_socket &&) noexcept = default;
  stream_socket &operator=(stream_socket &&) noexcept = default;
  ~stream_socket() = default;
};

} // namespace detail

/**
 * @brief Looks up the addresses of @p host, a name or an address, best first; each gets @p port.
 *
 * It asks the system's resolver, which may take many seconds. `error::not_found` if the name has no address,
 * `error::try_again` if a name server did not answer. They are in memory of the allocator of @p host.
 */
[[nodiscard]] inline result<vector<socket_address>> resolve(const string &host, std::uint16_t port) noexcept {
  if (!detail::is_c_text(host.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
  RELOCO_FAULT_FAIL(fault::name_resolve, error::try_again);
  struct addrinfo hints = {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM; // or every address comes once for each type
  vector<socket_address> found(host.get_allocator());
  RELOCO_UNSAFE("host is NUL-terminated; getaddrinfo gives a list whose entries hold an address of ai_addrlen bytes, "
                "freed once here and not used afterwards") {
    struct addrinfo *list = nullptr;
    const int e = ::getaddrinfo(host.unsafe_c_str(), nullptr, &hints, &list);
    if (e != 0) {
      return reloco::unexpected(detail::from_resolver_error(e));
    }
    result<void> added;
    for (const struct addrinfo *at = list; at != nullptr && added; at = at->ai_next) {
      const result<socket_address> address = detail::raw_address(at->ai_addr, at->ai_addrlen).to_socket_address();
      if (!address) {
        continue; // of a family other than IP
      }
      const socket_address with_port = address->is_ipv4() ? socket_address(*address->ipv4(), port)
                                                          : socket_address(*address->ipv6(), port, address->scope());
      if (const auto r = found.try_push_back(with_port); !r) {
        added = reloco::unexpected(r.error());
      }
    }
    ::freeaddrinfo(list);
    if (!added) {
      return reloco::unexpected(added.error());
    }
  }
  if (found.empty()) {
    return reloco::unexpected(error::not_found);
  }
  return found;
}

/** @brief A TCP connection. The destructor closes it. */
class tcp_stream : public detail::stream_socket {
public:
  /** @brief Connects to @p address. */
  [[nodiscard]] static result<tcp_stream> connect(const socket_address &address) noexcept {
    const detail::raw_address raw(address);
    result<owned_c_fd> fd = detail::make_socket(raw.family(), SOCK_STREAM);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    if (const result<void> r = detail::connect_to(fd->borrow(), raw); !r) {
      return reloco::unexpected(r.error());
    }
    return tcp_stream(std::move(*fd));
  }

  /**
   * @brief Begins to connect to @p address without waiting, on a non-blocking socket. The connection is made, or has
   * failed, once the socket is ready for writing; `take_error` then says which.
   */
  [[nodiscard]] static result<tcp_stream> start_connect(const socket_address &address) noexcept {
    const detail::raw_address raw(address);
    result<owned_c_fd> fd = detail::make_socket(raw.family(), SOCK_STREAM);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    tcp_stream stream(std::move(*fd));
    if (const result<void> r = stream.set_nonblocking(true); !r) {
      return reloco::unexpected(r.error());
    }
    if (const result<void> r = detail::start_connect_to(stream.borrow(), raw); !r) {
      return reloco::unexpected(r.error());
    }
    return stream;
  }

  [[nodiscard]] result<socket_address> local_address() const noexcept { return detail::local_address_of(borrow()); }
  /** @brief Looks up @p host (see `resolve`) and connects to the first address that answers; else the last error. */
  [[nodiscard]] static result<tcp_stream> connect(const string &host, std::uint16_t port) noexcept {
    const result<vector<socket_address>> addresses = resolve(host, port);
    if (!addresses) {
      return reloco::unexpected(addresses.error());
    }
    error last = error::not_found;
    for (const socket_address &address : *addresses) {
      result<tcp_stream> stream = connect(address);
      if (stream) {
        return stream;
      }
      last = stream.error();
    }
    return reloco::unexpected(last);
  }

  [[nodiscard]] result<socket_address> peer_address() const noexcept { return detail::peer_address_of(borrow()); }

  /** @brief With true, small writes are sent at once instead of being collected (`TCP_NODELAY`). */
  result<void> set_nodelay(bool nodelay) const noexcept {
    return detail::set_option(borrow(), IPPROTO_TCP, TCP_NODELAY, nodelay ? 1 : 0);
  }

private:
  friend class tcp_listener;
  explicit tcp_stream(owned_c_fd &&fd) noexcept : stream_socket(std::move(fd)) {}
};

/** @brief A connection a `tcp_listener` accepted, and where it came from. */
struct tcp_connection {
  tcp_stream stream;
  socket_address peer;
};

/** @brief A socket waiting for TCP connections. */
class tcp_listener : public detail::socket_base {
public:
  /**
   * @brief Listens on @p address; port 0 picks a free one, which `local_address` tells. As in Rust, the port can be
   * reused right after an earlier listener ended (`SO_REUSEADDR`).
   */
  [[nodiscard]] static result<tcp_listener> bind(const socket_address &address, int backlog = 128) noexcept {
    const detail::raw_address raw(address);
    result<owned_c_fd> fd = detail::make_socket(raw.family(), SOCK_STREAM);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    if (const result<void> r = detail::set_option(fd->borrow(), SOL_SOCKET, SO_REUSEADDR, 1); !r) {
      return reloco::unexpected(r.error());
    }
    if (const result<void> r = detail::bind_to(fd->borrow(), raw); !r) {
      return reloco::unexpected(r.error());
    }
    if (const result<void> r = detail::check(::listen(fd->borrow().as_raw(), backlog)); !r) {
      return reloco::unexpected(r.error());
    }
    return tcp_listener(std::move(*fd));
  }

  /** @brief Waits for a connection. */
  [[nodiscard]] result<tcp_connection> accept() const noexcept {
    detail::raw_address raw;
    result<owned_c_fd> fd = detail::accept_from(borrow(), raw);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    const result<socket_address> peer = raw.to_socket_address();
    if (!peer) {
      return reloco::unexpected(peer.error());
    }
    return tcp_connection{tcp_stream(std::move(*fd)), *peer};
  }

  [[nodiscard]] result<socket_address> local_address() const noexcept { return detail::local_address_of(borrow()); }

private:
  explicit tcp_listener(owned_c_fd &&fd) noexcept : socket_base(std::move(fd)) {}
};

/** @brief A UDP socket. Multicast and broadcast options are in `net/detail/udp_extras.hpp`. */
class udp_socket : public detail::socket_base, public net::detail::udp_options<udp_socket> {
public:
  /** @brief What `receive_from` got. */
  struct datagram {
    std::size_t size;
    socket_address sender;
  };

  /** @brief A socket receiving at @p address; port 0 picks a free one. */
  [[nodiscard]] static result<udp_socket> bind(const socket_address &address) noexcept {
    return bind_to(address, false);
  }
  /** @brief The same, sharing the port with other sockets that ask for it in this way: each gets what is sent to a
   * multicast group, but only one what is sent to the port otherwise. */
  [[nodiscard]] static result<udp_socket> bind_shared(const socket_address &address) noexcept {
    return bind_to(address, true);
  }

  /** @brief Sends @p bytes as one datagram; `error::message_too_large` if they do not fit. */
  RELOCO_NOINLINE result<std::size_t> send_to(span<const std::byte> bytes, const socket_address &to) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_write, error::connection_reset);
    const detail::raw_address raw(to);
    return detail::byte_count(detail::retry([&]() noexcept {
      return raw.pass([&](const struct sockaddr *address, socklen_t length) noexcept {
        RELOCO_UNSAFE("sendto reads bytes.size() bytes of bytes and length bytes of address") {
          return ::sendto(borrow().as_raw(), bytes.data(), bytes.size(), detail::send_flags, address, length);
        }
      });
    }));
  }

  /** @brief Receives one datagram; what does not fit in @p out is lost. */
  [[nodiscard]] result<datagram> receive_from(span<std::byte> out) const noexcept { return receive_from(out, 0); }

  /**
   * @brief Receives up to `out.size()` datagrams, each into its own buffer: waits for the first, if the socket may, and
   * takes those that are there already with it. Gives their number, at least 1 unless @p out is empty.
   */
  result<std::size_t> receive_many(span<net::incoming_datagram> out) const noexcept {
#if defined(MSG_WAITFORONE)
    return in_batches(out.size(), [&](std::size_t from, std::size_t count) noexcept {
      return receive_batch(out.subspan(from, count), from == 0 ? MSG_WAITFORONE : MSG_DONTWAIT);
    });
#else
    for (std::size_t i = 0; i < out.size(); ++i) {
      const result<datagram> got = receive_from(out[i].buffer, i == 0 ? 0 : MSG_DONTWAIT);
      if (!got) {
        return i == 0 ? result<std::size_t>(reloco::unexpected(got.error())) : result<std::size_t>(i);
      }
      out[i].size = got->size;
      out[i].sender = got->sender;
    }
    return out.size();
#endif
  }

  /** @brief Sends @p all in order, and gives how many went: fewer if a later one failed or would have to wait. The
   * error is that of the first. */
  result<std::size_t> send_many(span<const net::outgoing_datagram> all) const noexcept {
#if defined(MSG_WAITFORONE)
    return in_batches(
        all.size(), [&](std::size_t from, std::size_t count) noexcept { return send_batch(all.subspan(from, count)); });
#else
    for (std::size_t i = 0; i < all.size(); ++i) {
      if (const result<std::size_t> n = send_to(all[i].bytes, all[i].to); !n) {
        return i == 0 ? n : result<std::size_t>(i);
      }
    }
    return all.size();
#endif
  }

  [[nodiscard]] result<socket_address> local_address() const noexcept { return detail::local_address_of(borrow()); }

private:
  friend class net::detail::udp_options<udp_socket>;
  template <typename Value> result<void> set_udp_option(int level, int option, const Value &value) const noexcept {
    return detail::set_option(borrow(), level, option, value);
  }
  [[nodiscard]] RELOCO_NOINLINE static result<udp_socket> bind_to(const socket_address &address, bool shared) noexcept {
    const detail::raw_address raw(address);
    result<owned_c_fd> fd = detail::make_socket(raw.family(), SOCK_DGRAM);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    if (shared) {
#if defined(__linux__) || !defined(SO_REUSEPORT)
      constexpr int share = SO_REUSEADDR;
#else
      constexpr int share = SO_REUSEPORT; // the BSDs share a port of any address only so
#endif
      if (const result<void> r = detail::set_option(fd->borrow(), SOL_SOCKET, share, 1); !r) {
        return reloco::unexpected(r.error());
      }
    }
    if (const result<void> r = detail::bind_to(fd->borrow(), raw); !r) {
      return reloco::unexpected(r.error());
    }
    return udp_socket(std::move(*fd));
  }
  [[nodiscard]] RELOCO_NOINLINE result<datagram> receive_from(span<std::byte> out, int flags) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_read, error::connection_reset);
    detail::raw_address raw;
    const result<std::size_t> n = detail::byte_count(detail::retry([&]() noexcept {
      return raw.receive([&](struct sockaddr *address, socklen_t *length) noexcept {
        RELOCO_UNSAFE("recvfrom writes at most out.size() bytes of out and *length bytes of address") {
          return ::recvfrom(borrow().as_raw(), out.data(), out.size(), flags, address, length);
        }
      });
    }));
    if (!n) {
      return reloco::unexpected(n.error());
    }
    const result<socket_address> sender = raw.to_socket_address();
    if (!sender) {
      return reloco::unexpected(sender.error());
    }
    return datagram{*n, *sender};
  }
#if defined(MSG_WAITFORONE)                     // recvmmsg and sendmmsg
  static constexpr std::size_t batch_size = 16; // about 2 KiB of stack

  template <typename Batch> static result<std::size_t> in_batches(std::size_t all, Batch batch) noexcept {
    std::size_t done = 0;
    while (done < all) {
      const std::size_t count = std::min(all - done, batch_size);
      const result<std::size_t> n = batch(done, count);
      if (!n) {
        return done == 0 ? n : result<std::size_t>(done);
      }
      done += *n;
      if (*n < count) {
        break;
      }
    }
    return done;
  }

  result<std::size_t> receive_batch(span<net::incoming_datagram> out, int flags) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_read, error::connection_reset);
    array<struct mmsghdr, batch_size> headers{};
    array<struct iovec, batch_size> parts{};
    array<struct sockaddr_in6, batch_size> senders{}; // the larger of the two kinds
    RELOCO_UNSAFE("each header names a buffer and an address with their sizes, all of which outlive the call; "
                  "in_batches passes no more than batch_size datagrams") {
      for (std::size_t i = 0; i < out.size(); ++i) {
        parts[i].iov_base = out[i].buffer.data();
        parts[i].iov_len = out[i].buffer.size();
        headers[i].msg_hdr.msg_iov = &parts[i];
        headers[i].msg_hdr.msg_iovlen = 1;
        headers[i].msg_hdr.msg_name = &senders[i];
        headers[i].msg_hdr.msg_namelen = sizeof(senders[i]);
      }
      const result<std::size_t> n = detail::byte_count(detail::retry([&]() noexcept {
        return static_cast<ssize_t>(
            ::recvmmsg(borrow().as_raw(), headers.data(), static_cast<unsigned>(out.size()), flags, nullptr));
      }));
      for (std::size_t i = 0; n && i < *n; ++i) {
        const result<socket_address> sender =
            detail::raw_address(reinterpret_cast<const struct sockaddr *>(&senders[i]), headers[i].msg_hdr.msg_namelen)
                .to_socket_address();
        if (!sender) {
          return reloco::unexpected(sender.error());
        }
        out[i].size = headers[i].msg_len;
        out[i].sender = *sender;
      }
      return n;
    }
  }

  result<std::size_t> send_batch(span<const net::outgoing_datagram> all) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_write, error::connection_reset);
    array<struct mmsghdr, batch_size> headers{};
    array<struct iovec, batch_size> parts{};
    array<struct sockaddr_in6, batch_size> to{};
    RELOCO_UNSAFE("as in receive_batch; the call only reads the bytes, although iovec is not const, and an IP address "
                  "of either kind fits in a sockaddr_in6") {
      for (std::size_t i = 0; i < all.size(); ++i) {
        parts[i].iov_base = const_cast<std::byte *>(all[i].bytes.data());
        parts[i].iov_len = all[i].bytes.size();
        headers[i].msg_hdr.msg_iov = &parts[i];
        headers[i].msg_hdr.msg_iovlen = 1;
        headers[i].msg_hdr.msg_name = &to[i];
        headers[i].msg_hdr.msg_namelen =
            detail::raw_address(all[i].to).pass([&](const struct sockaddr *address, socklen_t length) noexcept {
              std::memcpy(&to[i], address, length);
              return length;
            });
      }
      return detail::byte_count(detail::retry([&]() noexcept {
        return static_cast<ssize_t>(
            ::sendmmsg(borrow().as_raw(), headers.data(), static_cast<unsigned>(all.size()), detail::send_flags));
      }));
    }
  }
#endif
  explicit udp_socket(owned_c_fd &&fd) noexcept : socket_base(std::move(fd)) {}
};

/** @brief A connection between processes of one machine. */
class unix_stream : public detail::stream_socket {
public:
  /** @brief The most descriptors `write_all_with_fds` sends at once. */
  static constexpr std::size_t max_fds = 16;

  /** @brief What `read_with_fds` got. */
  struct message {
    std::size_t size;                       ///< Bytes read; 0 once the peer has finished writing.
    inline_vector<owned_c_fd, max_fds> fds; ///< Descriptors that came with them; `pop()` takes one.
    bool fds_lost;                          ///< Whether there were more, which are closed.
  };

  /**
   * @brief Writes all of @p bytes, and gives the peer a copy of each of @p fds, which it gets with the first byte.
   * `error::invalid_argument` if @p bytes is empty, `error::capacity_exceeded` for more than `max_fds`.
   */
  result<void> write_all_with_fds(span<const std::byte> bytes, span<const c_fd> fds) const noexcept {
    const result<std::size_t> sent = write_with_fds(bytes, fds);
    if (!sent) {
      return reloco::unexpected(sent.error());
    }
    if (*sent == 0) {
      return reloco::unexpected(error::io_error);
    }
    return write_all(bytes.subspan(*sent)); // the descriptors went with the first part
  }

  /** @brief One write: gives how many of @p bytes went, at least one, and with them all of @p fds. The errors are those
   * of `write_all_with_fds`; after one, none of the descriptors were sent. */
  result<std::size_t> write_with_fds(span<const std::byte> bytes, span<const c_fd> fds) const noexcept {
    if (bytes.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (fds.size() > max_fds) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (fds.empty()) {
      return write(bytes);
    }
    RELOCO_FAULT_FAIL(fault::socket_write, error::connection_reset);
    array<int, max_fds> numbers{};
    for (std::size_t i = 0; i < fds.size(); ++i) {
      numbers[i] = fds[i].as_raw();
    }
    const std::size_t payload = fds.size() * sizeof(int);
    control_buffer control;
    struct iovec part = {};
    struct msghdr header = {};
    ssize_t n = 0;
    RELOCO_UNSAFE("sendmsg only reads bytes, although iovec is not const; control has room for max_fds descriptors, so "
                  "its first header and the payload copied behind it are within it") {
      part.iov_base = const_cast<std::byte *>(bytes.data());
      part.iov_len = bytes.size();
      header.msg_iov = &part;
      header.msg_iovlen = 1;
      header.msg_control = control.bytes.data();
      header.msg_controllen = static_cast<decltype(header.msg_controllen)>(CMSG_SPACE(payload));
      struct cmsghdr *const rights = CMSG_FIRSTHDR(&header);
      rights->cmsg_level = SOL_SOCKET;
      rights->cmsg_type = SCM_RIGHTS;
      rights->cmsg_len = static_cast<decltype(rights->cmsg_len)>(CMSG_LEN(payload));
      std::memcpy(CMSG_DATA(rights), numbers.data(), payload);
      n = detail::retry([&]() noexcept { return ::sendmsg(borrow().as_raw(), &header, detail::send_flags); });
    }
    return detail::byte_count(n);
  }

  /**
   * @brief Reads up to `out.size()` bytes and the descriptors sent with them; @p out must not be empty. `read` would
   * lose the descriptors. Check what a peer sends before relying on it: any kind of file may come.
   */
  [[nodiscard]] result<message> read_with_fds(span<std::byte> out) const noexcept {
    if (out.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
#if defined(MSG_CMSG_CLOEXEC)
    constexpr int flags = MSG_CMSG_CLOEXEC;
#else
    constexpr int flags = 0;
#endif
    RELOCO_FAULT_FAIL(fault::socket_read, error::connection_reset);
    control_buffer control;
    struct iovec part = {};
    struct msghdr header = {};
    message got{0, {}, false};
    RELOCO_UNSAFE("recvmsg writes within out and control, whose sizes it is given. The kernel lays out the headers it "
                  "returns, and every descriptor in them is new and owned once here") {
      part.iov_base = out.data();
      part.iov_len = out.size();
      header.msg_iov = &part;
      header.msg_iovlen = 1;
      header.msg_control = control.bytes.data();
      header.msg_controllen = static_cast<decltype(header.msg_controllen)>(control.bytes.size());
      const result<std::size_t> n =
          detail::byte_count(detail::retry([&]() noexcept { return ::recvmsg(borrow().as_raw(), &header, flags); }));
      if (!n) {
        return reloco::unexpected(n.error());
      }
      got.size = *n;
      got.fds_lost = (header.msg_flags & MSG_CTRUNC) != 0;
      for (struct cmsghdr *at = CMSG_FIRSTHDR(&header); at != nullptr; at = next_control(header, at)) {
        if (at->cmsg_level != SOL_SOCKET || at->cmsg_type != SCM_RIGHTS) {
          continue;
        }
        const std::size_t count = (static_cast<std::size_t>(at->cmsg_len) - CMSG_LEN(0)) / sizeof(int);
        for (std::size_t i = 0; i < count; ++i) {
          int number = -1;
          std::memcpy(&number, CMSG_DATA(at) + i * sizeof(int), sizeof(int));
          owned_c_fd fd = owned_c_fd::from_raw(number); // closed here if it cannot be kept
#if !defined(MSG_CMSG_CLOEXEC)
          (void)detail::set_close_on_exec(fd.borrow());
#endif
          if (!got.fds.try_push_back(std::move(fd))) {
            got.fds_lost = true;
          }
        }
      }
    }
    return got;
  }

  /** @brief Connects to the listener at @p path. */
  [[nodiscard]] static result<unix_stream> connect(string_view path) noexcept {
    const result<detail::raw_address> raw = detail::raw_address::from_path(path);
    if (!raw) {
      return reloco::unexpected(raw.error());
    }
    result<owned_c_fd> fd = detail::make_socket(AF_UNIX, SOCK_STREAM);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    if (const result<void> r = detail::connect_to(fd->borrow(), *raw); !r) {
      return reloco::unexpected(r.error());
    }
    return unix_stream(std::move(*fd));
  }

  /** @brief Begins to connect without waiting, as `tcp_stream::start_connect`. If the listener's queue is full, some
   * systems (Linux) fail with `error::try_again` instead of waiting for room. */
  [[nodiscard]] static result<unix_stream> start_connect(string_view path) noexcept {
    const result<detail::raw_address> raw = detail::raw_address::from_path(path);
    if (!raw) {
      return reloco::unexpected(raw.error());
    }
    result<owned_c_fd> fd = detail::make_socket(AF_UNIX, SOCK_STREAM);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    unix_stream stream(std::move(*fd));
    if (const result<void> r = stream.set_nonblocking(true); !r) {
      return reloco::unexpected(r.error());
    }
    if (const result<void> r = detail::start_connect_to(stream.borrow(), *raw); !r) {
      return reloco::unexpected(r.error());
    }
    return stream;
  }

  /** @brief Two sockets connected to each other. */
  [[nodiscard]] static result<std::pair<unix_stream, unix_stream>> make_pair() noexcept {
    result<std::pair<owned_c_fd, owned_c_fd>> fds = detail::make_socket_pair(SOCK_STREAM);
    if (!fds) {
      return reloco::unexpected(fds.error());
    }
    return std::pair<unix_stream, unix_stream>(unix_stream(std::move(fds->first)), unix_stream(std::move(fds->second)));
  }

private:
  friend class unix_listener;

  // CMSG_NXTHDR, whose own casts some systems' headers do not keep quiet about.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-align"
#endif
  RELOCO_UNSAFE("callers pass a header the kernel filled in, and a control message of it")
  [[nodiscard]] static struct cmsghdr *next_control(struct msghdr &header, struct cmsghdr *at) noexcept {
    return CMSG_NXTHDR(&header, at);
  }
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

  // Room for one control message with max_fds descriptors.
  struct control_buffer {
    alignas(struct cmsghdr) array<std::byte, CMSG_SPACE(max_fds * sizeof(int))> bytes{};
  };

  explicit unix_stream(owned_c_fd &&fd) noexcept : stream_socket(std::move(fd)) {}
};

/** @brief A socket waiting for connections at a path. */
class unix_listener : public detail::socket_base {
public:
  /**
   * @brief Creates a socket file at @p path and listens on it. `error::address_in_use` if the path exists; the file
   * stays when the listener ends, so remove it (`remove_file`). With `@name` there is no file.
   */
  [[nodiscard]] static result<unix_listener> bind(string_view path, int backlog = 128) noexcept {
    const result<detail::raw_address> raw = detail::raw_address::from_path(path);
    if (!raw) {
      return reloco::unexpected(raw.error());
    }
    result<owned_c_fd> fd = detail::make_socket(AF_UNIX, SOCK_STREAM);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    if (const result<void> r = detail::bind_to(fd->borrow(), *raw); !r) {
      return reloco::unexpected(r.error());
    }
    if (const result<void> r = detail::check(::listen(fd->borrow().as_raw(), backlog)); !r) {
      return reloco::unexpected(r.error());
    }
    return unix_listener(std::move(*fd));
  }

  /** @brief Waits for a connection. */
  [[nodiscard]] result<unix_stream> accept() const noexcept {
    detail::raw_address raw;
    result<owned_c_fd> fd = detail::accept_from(borrow(), raw);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    return unix_stream(std::move(*fd));
  }

private:
  explicit unix_listener(owned_c_fd &&fd) noexcept : socket_base(std::move(fd)) {}
};

/** @brief Where a Unix socket is: its path, `@` and a name (see the file comment), or nothing for a socket that was not
 * bound. */
class unix_address {
public:
  /** @brief Of a socket without a path. */
  unix_address() noexcept = default;
  /** @brief `error::name_too_long` past about 100 bytes, which is all the system takes. */
  [[nodiscard]] static result<unix_address> from_path(string_view path) noexcept {
    const result<detail::raw_address> raw = detail::raw_address::from_path(path);
    if (!raw) {
      return reloco::unexpected(raw.error());
    }
    return unix_address(*raw);
  }

  /** @brief The path; empty without one. */
  [[nodiscard]] string_view path() const noexcept RELOCO_LIFETIMEBOUND {
    return string_view(path_.data(), path_.size()).substr(0, size_);
  }
  [[nodiscard]] bool is_unnamed() const noexcept { return size_ == 0; }

private:
  friend class unix_datagram;
  explicit unix_address(const detail::raw_address &raw) noexcept : size_(raw.copy_path(path_)) {}
  array<char, sizeof(sockaddr_un::sun_path)> path_{};
  std::size_t size_{0};
};

/** @brief A socket for datagrams between processes of one machine. They arrive whole, in order, and none is lost. */
class unix_datagram : public detail::socket_base {
public:
  /** @brief What `receive_from` got. */
  struct datagram {
    std::size_t size;
    unix_address sender; ///< Unnamed if the sender has no path, which cannot be answered.
  };

  /** @brief A socket receiving at @p path, where it creates a socket file, as `unix_listener::bind` does. */
  [[nodiscard]] static result<unix_datagram> bind(string_view path) noexcept {
    const result<detail::raw_address> raw = detail::raw_address::from_path(path);
    if (!raw) {
      return reloco::unexpected(raw.error());
    }
    result<unix_datagram> s = unbound();
    if (s) {
      if (const result<void> r = detail::bind_to(s->borrow(), *raw); !r) {
        return reloco::unexpected(r.error());
      }
    }
    return s;
  }
  /** @brief A socket without a path, for sending. */
  [[nodiscard]] static result<unix_datagram> unbound() noexcept {
    result<owned_c_fd> fd = detail::make_socket(AF_UNIX, SOCK_DGRAM);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    return unix_datagram(std::move(*fd));
  }
  /** @brief Two sockets connected to each other. */
  [[nodiscard]] static result<std::pair<unix_datagram, unix_datagram>> make_pair() noexcept {
    result<std::pair<owned_c_fd, owned_c_fd>> fds = detail::make_socket_pair(SOCK_DGRAM);
    if (!fds) {
      return reloco::unexpected(fds.error());
    }
    return std::pair<unix_datagram, unix_datagram>(unix_datagram(std::move(fds->first)),
                                                   unix_datagram(std::move(fds->second)));
  }

  /** @brief Has `send` go to the socket at @p path, and receives only from it. */
  result<void> connect(string_view path) const noexcept {
    const result<detail::raw_address> raw = detail::raw_address::from_path(path);
    if (!raw) {
      return reloco::unexpected(raw.error());
    }
    return detail::connect_to(borrow(), *raw);
  }

  /** @brief Sends @p bytes as one datagram to the connected socket; `error::message_too_large` if they do not fit. */
  result<std::size_t> send(span<const std::byte> bytes) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_write, error::connection_reset);
    return detail::byte_count(detail::retry([&]() noexcept {
      RELOCO_UNSAFE("send reads bytes.size() bytes of bytes") {
        return ::send(borrow().as_raw(), bytes.data(), bytes.size(), detail::send_flags);
      }
    }));
  }
  /** @brief Sends @p bytes as one datagram to the socket at @p path. */
  RELOCO_NOINLINE result<std::size_t> send_to(span<const std::byte> bytes, string_view path) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_write, error::connection_reset);
    const result<detail::raw_address> raw = detail::raw_address::from_path(path);
    if (!raw) {
      return reloco::unexpected(raw.error());
    }
    return detail::byte_count(detail::retry([&]() noexcept {
      return raw->pass([&](const struct sockaddr *address, socklen_t length) noexcept {
        RELOCO_UNSAFE("sendto reads bytes.size() bytes of bytes and length bytes of address") {
          return ::sendto(borrow().as_raw(), bytes.data(), bytes.size(), detail::send_flags, address, length);
        }
      });
    }));
  }
  /** @brief Receives one datagram; what does not fit in @p out is lost. */
  [[nodiscard]] result<std::size_t> receive(span<std::byte> out) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_read, error::connection_reset);
    return detail::byte_count(detail::retry([&]() noexcept {
      RELOCO_UNSAFE("recv writes at most out.size() bytes of out") {
        return ::recv(borrow().as_raw(), out.data(), out.size(), 0);
      }
    }));
  }
  /** @brief `receive`, and who sent it. */
  [[nodiscard]] result<datagram> receive_from(span<std::byte> out) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_read, error::connection_reset);
    detail::raw_address raw;
    const result<std::size_t> n = detail::byte_count(detail::retry([&]() noexcept {
      return raw.receive([&](struct sockaddr *address, socklen_t *length) noexcept {
        RELOCO_UNSAFE("recvfrom writes at most out.size() bytes of out and *length bytes of address") {
          return ::recvfrom(borrow().as_raw(), out.data(), out.size(), 0, address, length);
        }
      });
    }));
    if (!n) {
      return reloco::unexpected(n.error());
    }
    return datagram{*n, unix_address(raw)};
  }

private:
  explicit unix_datagram(owned_c_fd &&fd) noexcept : socket_base(std::move(fd)) {}
};

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
