// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file socket.hpp
 * @brief TCP and UDP sockets on Windows, with the interface of `posix/socket.hpp`: `windows::tcp_listener`,
 * `tcp_stream`, `udp_socket`, `resolve`, on typed addresses (Rust's `std::net`). `net/socket.hpp` gives the ones of
 * the system being built for one name, `reloco::net`.
 *
 * Every socket is made for overlapped I/O, so it also works with an `iocp_platform` reactor (`io/sockets.hpp`). Windows
 * ties a socket to the first reactor that uses it: with another one, its operations never end.
 * Winsock is started when the first socket is made. Link with `ws2_32` (the CMake target does).
 *
 * As in Rust, an IPv6 listener takes only IPv6 connections here, while most Unix systems let it take IPv4 ones too.
 *
 * Empty unless `RELOCO_HAS_WINSOCK`: Windows, outside of a kernel.
 */

#if defined(_WIN32) && !defined(RELOCO_KERNEL)
#define RELOCO_HAS_WINSOCK 1

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// winsock2.h before windows.h, which would otherwise bring in the old winsock.h.
#include <winsock2.h>

#include <windows.h>
#include <ws2tcpip.h>

#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../fault_points.hpp"
#include "../lifetime.hpp"
#include "../net/address.hpp"
#include "../net/detail/raw_address.hpp"
#include "../net/detail/udp_extras.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "../string.hpp"
#include "../vector.hpp"
#include "error.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::windows {

using net::ipv4_address;
using net::ipv6_address;
using net::shutdown_mode;
using net::socket_address;

/** @brief A borrowed, open socket (Rust's `BorrowedSocket`), for calls not covered here. */
class RELOCO_POINTER socket_ref {
public:
  /** @brief Borrows @p s. */
  RELOCO_UNSAFE("callers pass an open socket that stays open while the handle is used")
  [[nodiscard]] static socket_ref from_raw(SOCKET s) noexcept { return socket_ref(s); }
  [[nodiscard]] SOCKET as_raw() const noexcept { return socket_; }

private:
  explicit socket_ref(SOCKET s) noexcept : socket_(s) {}
  SOCKET socket_;
};

/** @brief An open socket, closed by the destructor (Rust's `OwnedSocket`). */
class RELOCO_OWNER owned_socket {
public:
  /** @brief Takes over @p s. */
  RELOCO_UNSAFE("callers pass an open socket that nothing else closes")
  [[nodiscard]] static owned_socket from_raw(SOCKET s) noexcept { return owned_socket(s); }

  owned_socket(owned_socket &&other) noexcept : socket_(std::exchange(other.socket_, INVALID_SOCKET)) {}
  owned_socket &operator=(owned_socket &&other) noexcept {
    if (this != &other) {
      close();
      socket_ = std::exchange(other.socket_, INVALID_SOCKET);
    }
    return *this;
  }
  owned_socket(const owned_socket &) = delete;
  owned_socket &operator=(const owned_socket &) = delete;
  ~owned_socket() { close(); }

  [[nodiscard]] socket_ref borrow() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("socket_ is open, and the result borrows this") { return socket_ref::from_raw(socket_); }
  }
  /** @brief Gives up the socket, which the caller then closes. */
  [[nodiscard]] SOCKET into_raw() && noexcept { return std::exchange(socket_, INVALID_SOCKET); }

private:
  explicit owned_socket(SOCKET s) noexcept : socket_(s) {}
  void close() noexcept {
    if (socket_ != INVALID_SOCKET) {
      (void)::closesocket(socket_);
    }
  }
  SOCKET socket_;
};

namespace detail {

using net::detail::raw_address;

[[nodiscard]] inline error last_socket_error() noexcept { return from_code(static_cast<DWORD>(::WSAGetLastError())); }
[[nodiscard]] inline result<void> check(int r) noexcept {
  if (r == SOCKET_ERROR) {
    return reloco::unexpected(last_socket_error());
  }
  return {};
}
[[nodiscard]] inline result<std::size_t> byte_count(int n) noexcept {
  if (n < 0) {
    return reloco::unexpected(last_socket_error());
  }
  return static_cast<std::size_t>(n);
}
/** @brief A size as the calls take it; less is moved at once if it is larger. */
[[nodiscard]] inline int clamp(std::size_t n) noexcept { return n > 0x7FFFF000U ? 0x7FFFF000 : static_cast<int>(n); }

/** @brief Starts Winsock once for the program, which needs it as long as it runs. */
[[nodiscard]] inline result<void> start_winsock() noexcept {
  static const int failure = []() noexcept {
    WSADATA data{};
    RELOCO_UNSAFE("data is a live local the call fills") { return ::WSAStartup(MAKEWORD(2, 2), &data); }
  }();
  if (failure != 0) {
    return reloco::unexpected(from_code(static_cast<DWORD>(failure)));
  }
  return {};
}

template <typename Value>
[[nodiscard]] result<void> set_option(socket_ref s, int level, int option, const Value &value) noexcept {
  RELOCO_UNSAFE("setsockopt reads sizeof(value) bytes of value") {
    return check(::setsockopt(s.as_raw(), level, option, reinterpret_cast<const char *>(&value), sizeof(value)));
  }
}

/** @brief A new socket for overlapped I/O, which child processes do not inherit. */
[[nodiscard]] inline result<owned_socket> make_socket(int family, int type) noexcept {
  RELOCO_FAULT_FAIL(fault::socket_create, error::too_many_open_files);
  if (auto r = start_winsock(); !r) {
    return reloco::unexpected(r.error());
  }
  RELOCO_UNSAFE("the socket is new, and owned once here") {
    const SOCKET s = ::WSASocketW(family, type, 0, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) {
      return reloco::unexpected(last_socket_error());
    }
    return owned_socket::from_raw(s);
  }
}

[[nodiscard]] inline result<void> bind_to(socket_ref s, const raw_address &address) noexcept {
  RELOCO_FAULT_FAIL(fault::socket_bind, error::address_in_use);
  return check(address.pass([&](const struct sockaddr *to, socklen_t length) noexcept {
    RELOCO_UNSAFE("to is an address of length bytes") { return ::bind(s.as_raw(), to, length); }
  }));
}
[[nodiscard]] inline result<void> connect_to(socket_ref s, const raw_address &address) noexcept {
  RELOCO_FAULT_FAIL(fault::socket_connect, error::connection_refused);
  return check(address.pass([&](const struct sockaddr *to, socklen_t length) noexcept {
    RELOCO_UNSAFE("to is an address of length bytes") { return ::connect(s.as_raw(), to, length); }
  }));
}
[[nodiscard]] inline result<socket_address> local_address_of(socket_ref s) noexcept {
  raw_address address;
  const int r = address.receive([&](struct sockaddr *to, socklen_t *length) noexcept {
    RELOCO_UNSAFE("getsockname writes at most *length bytes of to") { return ::getsockname(s.as_raw(), to, length); }
  });
  if (auto ok = check(r); !ok) {
    return reloco::unexpected(ok.error());
  }
  return address.to_socket_address();
}
[[nodiscard]] inline result<socket_address> peer_address_of(socket_ref s) noexcept {
  raw_address address;
  const int r = address.receive([&](struct sockaddr *to, socklen_t *length) noexcept {
    RELOCO_UNSAFE("getpeername writes at most *length bytes of to") { return ::getpeername(s.as_raw(), to, length); }
  });
  if (auto ok = check(r); !ok) {
    return reloco::unexpected(ok.error());
  }
  return address.to_socket_address();
}

/** @brief What every socket type has: its socket and options. */
class socket_base {
public:
  /** @brief The socket, for calls not covered here. */
  [[nodiscard]] socket_ref borrow() const noexcept RELOCO_LIFETIMEBOUND { return socket_.borrow(); }
  /** @brief Gives up the socket. */
  [[nodiscard]] owned_socket into_socket() && noexcept { return std::move(socket_); }

  /** @brief With true, calls that would wait fail with `error::try_again` instead. */
  result<void> set_nonblocking(bool nonblocking) const noexcept {
    u_long on = nonblocking ? 1 : 0;
    RELOCO_UNSAFE("FIONBIO reads the u_long it is given") {
      return check(::ioctlsocket(borrow().as_raw(), static_cast<long>(FIONBIO), &on));
    }
  }

  /** @brief The error the socket holds, such as why a connection begun with `start_connect` failed; clears it. */
  result<void> take_error() const noexcept {
    int failure = 0;
    int length = sizeof(failure);
    RELOCO_UNSAFE("getsockopt writes the int it is given the size of") {
      if (::getsockopt(borrow().as_raw(), SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&failure), &length) != 0) {
        return reloco::unexpected(last_socket_error());
      }
    }
    if (failure != 0) {
      return reloco::unexpected(from_code(static_cast<DWORD>(failure)));
    }
    return {};
  }

  /** @brief How long receiving waits before failing with `error::timed_out`; nothing means forever, 0 is an error. */
  result<void> set_read_timeout(const optional<duration> &timeout) const noexcept {
    return set_timeout(SO_RCVTIMEO, timeout);
  }
  /** @brief As `set_read_timeout`, for sending. */
  result<void> set_write_timeout(const optional<duration> &timeout) const noexcept {
    return set_timeout(SO_SNDTIMEO, timeout);
  }

protected:
  explicit socket_base(owned_socket &&s) noexcept : socket_(std::move(s)) {}
  socket_base(socket_base &&) noexcept = default;
  socket_base &operator=(socket_base &&) noexcept = default;
  ~socket_base() = default;

private:
  result<void> set_timeout(int option, const optional<duration> &timeout) const noexcept {
    DWORD ms = 0; // zero waits forever
    if (timeout) {
      if (timeout->is_zero()) {
        return reloco::unexpected(error::invalid_argument);
      }
      const std::uint64_t nanos = timeout->as_nanos();
      const std::uint64_t up = nanos / 1'000'000U + (nanos % 1'000'000U != 0 ? 1U : 0U);
      ms = up >= INFINITE ? INFINITE - 1U : static_cast<DWORD>(up);
    }
    return set_option(borrow(), SOL_SOCKET, option, ms);
  }

  owned_socket socket_;
};

/** @brief What connected byte streams share. Reading and writing are `const`: threads may do both at once. */
class stream_socket : public socket_base {
public:
  /** @brief Reads up to `out.size()` bytes; 0 once the peer has finished writing. */
  result<std::size_t> read(span<std::byte> out) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_read, error::connection_reset);
    RELOCO_UNSAFE("recv writes at most out.size() bytes of out") {
      return byte_count(::recv(borrow().as_raw(), reinterpret_cast<char *>(out.data()), clamp(out.size()), 0));
    }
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
    RELOCO_UNSAFE("send reads at most bytes.size() bytes of bytes") {
      return byte_count(
          ::send(borrow().as_raw(), reinterpret_cast<const char *>(bytes.data()), clamp(bytes.size()), 0));
    }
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
    const int how = mode == shutdown_mode::read ? SD_RECEIVE : mode == shutdown_mode::write ? SD_SEND : SD_BOTH;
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
  if (host.empty() || host.view().find('\0') != string_view::npos) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (auto r = detail::start_winsock(); !r) {
    return reloco::unexpected(r.error());
  }
  RELOCO_FAULT_FAIL(fault::name_resolve, error::try_again);
  struct addrinfo hints = {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM; // or every address comes once for each type
  vector<socket_address> found(host.get_allocator());
  RELOCO_UNSAFE("host is NUL-terminated; getaddrinfo gives a list whose entries hold an address of ai_addrlen bytes, "
                "freed once here and not used afterwards") {
    struct addrinfo *list = nullptr;
    switch (const int e = ::getaddrinfo(host.unsafe_c_str(), nullptr, &hints, &list); e) {
    case 0:
      break;
    case WSAHOST_NOT_FOUND:
    case WSANO_DATA:
      return reloco::unexpected(error::not_found);
    case WSATRY_AGAIN:
      return reloco::unexpected(error::try_again);
    case WSA_NOT_ENOUGH_MEMORY:
      return reloco::unexpected(error::allocation_failed);
    default:
      return reloco::unexpected(from_code(static_cast<DWORD>(e)));
    }
    result<void> added;
    for (const struct addrinfo *at = list; at != nullptr && added; at = at->ai_next) {
      const result<socket_address> address =
          detail::raw_address(at->ai_addr, static_cast<socklen_t>(at->ai_addrlen)).to_socket_address();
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
  /** @brief Takes over a connected stream socket. */
  RELOCO_UNSAFE("callers pass a TCP socket")
  explicit tcp_stream(owned_socket &&s) noexcept : stream_socket(std::move(s)) {}

  /** @brief Connects to @p address. */
  [[nodiscard]] static result<tcp_stream> connect(const socket_address &address) noexcept {
    const detail::raw_address raw(address);
    result<owned_socket> s = detail::make_socket(raw.family(), SOCK_STREAM);
    if (!s) {
      return reloco::unexpected(s.error());
    }
    if (const result<void> r = detail::connect_to(s->borrow(), raw); !r) {
      return reloco::unexpected(r.error());
    }
    RELOCO_UNSAFE("made above as a TCP socket") { return tcp_stream(std::move(*s)); }
  }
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
  /**
   * @brief Begins to connect to @p address without waiting, on a non-blocking socket. The connection is made once the
   * socket is ready for writing; if it fails, `take_error` tells why.
   */
  [[nodiscard]] static result<tcp_stream> start_connect(const socket_address &address) noexcept {
    const detail::raw_address raw(address);
    result<owned_socket> s = detail::make_socket(raw.family(), SOCK_STREAM);
    if (!s) {
      return reloco::unexpected(s.error());
    }
    RELOCO_UNSAFE("made above as a TCP socket") {
      tcp_stream stream(std::move(*s));
      if (const result<void> r = stream.set_nonblocking(true); !r) {
        return reloco::unexpected(r.error());
      }
      if (const result<void> r = detail::connect_to(stream.borrow(), raw); !r && r.error() != error::try_again) {
        return reloco::unexpected(r.error());
      }
      return stream;
    }
  }

  [[nodiscard]] result<socket_address> local_address() const noexcept { return detail::local_address_of(borrow()); }
  [[nodiscard]] result<socket_address> peer_address() const noexcept { return detail::peer_address_of(borrow()); }

  /** @brief With true, small writes are sent at once instead of being collected (`TCP_NODELAY`). */
  result<void> set_nodelay(bool nodelay) const noexcept {
    return detail::set_option(borrow(), IPPROTO_TCP, TCP_NODELAY, static_cast<BOOL>(nodelay ? TRUE : FALSE));
  }
};

/** @brief A connection a `tcp_listener` accepted, and where it came from. */
struct tcp_connection {
  tcp_stream stream;
  socket_address peer;
};

/** @brief A socket waiting for TCP connections. */
class tcp_listener : public detail::socket_base {
public:
  /** @brief Listens on @p address; port 0 picks a free one, which `local_address` tells. */
  [[nodiscard]] static result<tcp_listener> bind(const socket_address &address, int backlog = 128) noexcept {
    // No SO_REUSEADDR: here it lets others take a port that is in use, and a port is free right after its listener.
    const detail::raw_address raw(address);
    result<owned_socket> s = detail::make_socket(raw.family(), SOCK_STREAM);
    if (!s) {
      return reloco::unexpected(s.error());
    }
    if (const result<void> r = detail::bind_to(s->borrow(), raw); !r) {
      return reloco::unexpected(r.error());
    }
    if (const result<void> r = detail::check(::listen(s->borrow().as_raw(), backlog)); !r) {
      return reloco::unexpected(r.error());
    }
    return tcp_listener(std::move(*s));
  }

  /** @brief Waits for a connection. */
  [[nodiscard]] result<tcp_connection> accept() const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_accept, error::too_many_open_files);
    detail::raw_address raw;
    const SOCKET s = raw.receive([&](struct sockaddr *from, socklen_t *length) noexcept {
      RELOCO_UNSAFE("accept writes at most *length bytes of from") { return ::accept(borrow().as_raw(), from, length); }
    });
    if (s == INVALID_SOCKET) {
      return reloco::unexpected(detail::last_socket_error());
    }
    RELOCO_UNSAFE("the socket is new, a TCP one like the listener, and owned once here") {
      (void)::SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
      tcp_stream stream(owned_socket::from_raw(s));
      const result<socket_address> peer = raw.to_socket_address();
      if (!peer) {
        return reloco::unexpected(peer.error());
      }
      return tcp_connection{std::move(stream), *peer};
    }
  }

  [[nodiscard]] result<socket_address> local_address() const noexcept { return detail::local_address_of(borrow()); }

private:
  explicit tcp_listener(owned_socket &&s) noexcept : socket_base(std::move(s)) {}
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
  result<std::size_t> send_to(span<const std::byte> bytes, const socket_address &to) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_write, error::connection_reset);
    const detail::raw_address raw(to);
    return detail::byte_count(raw.pass([&](const struct sockaddr *address, socklen_t length) noexcept {
      RELOCO_UNSAFE("sendto reads bytes.size() bytes of bytes and length bytes of address") {
        return ::sendto(borrow().as_raw(), reinterpret_cast<const char *>(bytes.data()), detail::clamp(bytes.size()), 0,
                        address, length);
      }
    }));
  }

  /** @brief Receives one datagram; what does not fit in @p out is lost. */
  [[nodiscard]] result<datagram> receive_from(span<std::byte> out) const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_read, error::connection_reset);
    detail::raw_address raw;
    int n = raw.receive([&](struct sockaddr *address, socklen_t *length) noexcept {
      RELOCO_UNSAFE("recvfrom writes at most out.size() bytes of out and *length bytes of address") {
        return ::recvfrom(borrow().as_raw(), reinterpret_cast<char *>(out.data()), detail::clamp(out.size()), 0,
                          address, length);
      }
    });
    if (n == SOCKET_ERROR && ::WSAGetLastError() == WSAEMSGSIZE) {
      n = detail::clamp(out.size()); // cut off, as elsewhere
    }
    const result<std::size_t> size = detail::byte_count(n);
    if (!size) {
      return reloco::unexpected(size.error());
    }
    const result<socket_address> sender = raw.to_socket_address();
    if (!sender) {
      return reloco::unexpected(sender.error());
    }
    return datagram{*size, *sender};
  }

  /**
   * @brief Receives up to `out.size()` datagrams, each into its own buffer: waits for the first, if the socket may, and
   * takes those that are there already with it. Gives their number, at least 1 unless @p out is empty.
   */
  result<std::size_t> receive_many(span<net::incoming_datagram> out) const noexcept {
    if (out.empty()) {
      return std::size_t{0};
    }
    const result<datagram> got = receive_from(out[0].buffer);
    if (!got) {
      return reloco::unexpected(got.error());
    }
    out[0].size = got->size;
    out[0].sender = got->sender;
    return 1 + receive_waiting(out.subspan(1));
  }
  /** @brief The same, but only what is there already: maybe nothing. An error ends it, and is lost. */
  std::size_t receive_waiting(span<net::incoming_datagram> out) const noexcept {
    std::size_t n = 0;
    for (; n < out.size(); ++n) {
      u_long waiting = 0; // Windows has no flag for a call that does not wait
      RELOCO_UNSAFE("FIONREAD writes the u_long it is given") {
        if (::ioctlsocket(borrow().as_raw(), FIONREAD, &waiting) != 0 || waiting == 0) {
          break;
        }
      }
      const result<datagram> got = receive_from(out[n].buffer);
      if (!got) {
        break;
      }
      out[n].size = got->size;
      out[n].sender = got->sender;
    }
    return n;
  }

  /** @brief Sends @p all in order, and gives how many went: fewer if a later one failed or would have to wait. The
   * error is that of the first. */
  result<std::size_t> send_many(span<const net::outgoing_datagram> all) const noexcept {
    for (std::size_t i = 0; i < all.size(); ++i) {
      if (const result<std::size_t> n = send_to(all[i].bytes, all[i].to); !n) {
        return i == 0 ? n : result<std::size_t>(i);
      }
    }
    return all.size();
  }

  [[nodiscard]] result<socket_address> local_address() const noexcept { return detail::local_address_of(borrow()); }

private:
  friend class net::detail::udp_options<udp_socket>;
  template <typename Value> result<void> set_udp_option(int level, int option, const Value &value) const noexcept {
    return detail::set_option(borrow(), level, option, value);
  }
  [[nodiscard]] static result<udp_socket> bind_to(const socket_address &address, bool shared) noexcept {
    const detail::raw_address raw(address);
    result<owned_socket> s = detail::make_socket(raw.family(), SOCK_DGRAM);
    if (!s) {
      return reloco::unexpected(s.error());
    }
    // Otherwise a datagram sent to where nobody listens makes a later receive fail with connection_reset.
    BOOL report = FALSE;
    DWORD bytes = 0;
    RELOCO_UNSAFE("the call reads the BOOL it is given the size of, and writes bytes") {
      (void)::WSAIoctl(s->borrow().as_raw(), report_unreachable, &report, sizeof(report), nullptr, 0, &bytes, nullptr,
                       nullptr); // a refinement: older systems lack it
    }
    if (shared) {
      if (const result<void> r = detail::set_option(s->borrow(), SOL_SOCKET, SO_REUSEADDR, BOOL{TRUE}); !r) {
        return reloco::unexpected(r.error());
      }
    }
    if (const result<void> r = detail::bind_to(s->borrow(), raw); !r) {
      return reloco::unexpected(r.error());
    }
    return udp_socket(std::move(*s));
  }
  static constexpr DWORD report_unreachable = 0x9800000CU; // SIO_UDP_CONNRESET, which not every SDK declares
  explicit udp_socket(owned_socket &&s) noexcept : socket_base(std::move(s)) {}
};

} // namespace reloco::windows

#else
#define RELOCO_HAS_WINSOCK 0
#endif
