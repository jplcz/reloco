// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file socket.hpp
 * @brief Blocking sockets, after Rust's `std::net` and `std::os::unix::net`: `tcp_listener`, `tcp_stream`,
 * `udp_socket`, `unix_listener`, `unix_stream`, and the addresses they use. Empty unless `RELOCO_HAS_POSIX_OS`.
 *
 * @code
 * using namespace reloco::posix;
 * auto listener = tcp_listener::bind(socket_address(ipv4_address::loopback(), 0));
 * auto client = tcp_stream::connect(*listener->local_address());
 * auto accepted = listener->accept(); // {stream, peer}
 * auto ok = client->write_all(bytes);
 * @endcode
 *
 * Descriptors are close-on-exec, and writing to a closed peer fails with `error::broken_pipe` instead of raising
 * `SIGPIPE`. For io/fd_ops.hpp, call `set_nonblocking(true)` and pass `borrow().as_raw()`.
 */

#include "syscall.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../array.hpp"
#include "../duration.hpp"
#include "../inline_vector.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "../vector.hpp"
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

namespace reloco::posix {

namespace detail {

// inet_pton for text that has no NUL at its end. Out has the size the family needs.
template <std::size_t N> [[nodiscard]] result<array<std::uint8_t, N>> parse_ip(int family, string_view text) noexcept {
  array<char, INET6_ADDRSTRLEN> copy{};
  if (text.size() >= copy.size() || !is_c_text(text)) {
    return reloco::unexpected(error::invalid_argument);
  }
  for (std::size_t i = 0; i < text.size(); ++i) {
    copy[i] = text[i];
  }
  array<std::uint8_t, N> out{};
  static_assert(N == 4 || N == 16);
  RELOCO_UNSAFE("copy is NUL-terminated, being longer than text, and out has the size of an address of the family") {
    if (::inet_pton(family, copy.data(), out.data()) != 1) {
      return reloco::unexpected(error::invalid_argument);
    }
  }
  return out;
}

template <std::size_t N>
[[nodiscard]] result<string> format_ip(int family, const array<std::uint8_t, N> &octets) noexcept {
  array<char, INET6_ADDRSTRLEN> text{};
  RELOCO_UNSAFE("octets has the size of an address of the family, and inet_ntop writes a NUL-terminated text of at "
                "most text.size() bytes") {
    if (::inet_ntop(family, octets.data(), text.data(), static_cast<socklen_t>(text.size())) == nullptr) {
      return reloco::unexpected(from_errno(errno));
    }
    return string::try_create(string_view(text.data(), std::strlen(text.data())));
  }
}

} // namespace detail

/** @brief An IPv4 address, matching Rust's `Ipv4Addr`. */
class ipv4_address {
public:
  constexpr ipv4_address(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) noexcept
      : octets_{{a, b, c, d}} {}
  constexpr explicit ipv4_address(const array<std::uint8_t, 4> &octets) noexcept : octets_(octets) {}

  /** @brief 0.0.0.0: every address of this machine, for binding. */
  [[nodiscard]] static constexpr ipv4_address any() noexcept { return {0, 0, 0, 0}; }
  /** @brief 127.0.0.1. */
  [[nodiscard]] static constexpr ipv4_address loopback() noexcept { return {127, 0, 0, 1}; }
  /** @brief From dotted decimal, such as "192.0.2.1". */
  [[nodiscard]] static result<ipv4_address> parse(string_view text) noexcept {
    const auto octets = detail::parse_ip<4>(AF_INET, text);
    if (!octets) {
      return reloco::unexpected(octets.error());
    }
    return ipv4_address(*octets);
  }

  /** @brief The bytes in the order they are written. */
  [[nodiscard]] constexpr const array<std::uint8_t, 4> &octets() const noexcept RELOCO_LIFETIMEBOUND { return octets_; }
  [[nodiscard]] result<string> try_to_string() const noexcept { return detail::format_ip(AF_INET, octets_); }

  [[nodiscard]] friend constexpr bool operator==(const ipv4_address &a, const ipv4_address &b) noexcept {
    return a.octets_ == b.octets_;
  }
  [[nodiscard]] friend constexpr bool operator!=(const ipv4_address &a, const ipv4_address &b) noexcept {
    return !(a == b);
  }

private:
  array<std::uint8_t, 4> octets_;
};

/** @brief An IPv6 address, matching Rust's `Ipv6Addr`. */
class ipv6_address {
public:
  constexpr explicit ipv6_address(const array<std::uint8_t, 16> &octets) noexcept : octets_(octets) {}

  /** @brief `::`: every address of this machine, for binding. */
  [[nodiscard]] static constexpr ipv6_address any() noexcept { return ipv6_address(array<std::uint8_t, 16>{}); }
  /** @brief `::1`. */
  [[nodiscard]] static constexpr ipv6_address loopback() noexcept {
    return ipv6_address(array<std::uint8_t, 16>{{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}});
  }
  /** @brief From text such as "2001:db8::1", without brackets or a zone. */
  [[nodiscard]] static result<ipv6_address> parse(string_view text) noexcept {
    const auto octets = detail::parse_ip<16>(AF_INET6, text);
    if (!octets) {
      return reloco::unexpected(octets.error());
    }
    return ipv6_address(*octets);
  }

  /** @brief The bytes in the order they are written. */
  [[nodiscard]] constexpr const array<std::uint8_t, 16> &octets() const noexcept RELOCO_LIFETIMEBOUND {
    return octets_;
  }
  [[nodiscard]] result<string> try_to_string() const noexcept { return detail::format_ip(AF_INET6, octets_); }

  [[nodiscard]] friend constexpr bool operator==(const ipv6_address &a, const ipv6_address &b) noexcept {
    return a.octets_ == b.octets_;
  }
  [[nodiscard]] friend constexpr bool operator!=(const ipv6_address &a, const ipv6_address &b) noexcept {
    return !(a == b);
  }

private:
  array<std::uint8_t, 16> octets_;
};

/** @brief An IP address and a port, matching Rust's `SocketAddr`. */
class socket_address {
public:
  constexpr socket_address(const ipv4_address &ip, std::uint16_t port) noexcept : v4_(ip), port_(port) {}
  /** @brief @p scope is the interface index, which link-local addresses need. */
  constexpr socket_address(const ipv6_address &ip, std::uint16_t port, std::uint32_t scope = 0) noexcept
      : v6_(ip), scope_(scope), port_(port), is_v6_(true) {}

  /** @brief From text such as "192.0.2.1:80" or "[2001:db8::1]:80". */
  [[nodiscard]] static result<socket_address> parse(string_view text) noexcept {
    const std::size_t colon = text.rfind(':');
    if (colon == string_view::npos) {
      return reloco::unexpected(error::invalid_argument);
    }
    const result<std::uint16_t> port = text.substr(colon + 1).try_parse<std::uint16_t>();
    if (!port) {
      return reloco::unexpected(error::invalid_argument);
    }
    const string_view host = text.substr(0, colon);
    if (host.starts_with('[') && host.ends_with(']') && host.size() > 2) {
      const result<ipv6_address> ip = ipv6_address::parse(host.substr(1, host.size() - 2));
      if (!ip) {
        return reloco::unexpected(ip.error());
      }
      return socket_address(*ip, *port);
    }
    const result<ipv4_address> ip = ipv4_address::parse(host);
    if (!ip) {
      return reloco::unexpected(ip.error());
    }
    return socket_address(*ip, *port);
  }

  [[nodiscard]] constexpr std::uint16_t port() const noexcept { return port_; }
  [[nodiscard]] constexpr bool is_ipv4() const noexcept { return !is_v6_; }
  [[nodiscard]] constexpr bool is_ipv6() const noexcept { return is_v6_; }
  /** @brief The address, if it is an IPv4 one. */
  [[nodiscard]] optional<ipv4_address> ipv4() const noexcept {
    return is_v6_ ? optional<ipv4_address>() : optional<ipv4_address>(v4_);
  }
  /** @brief The address, if it is an IPv6 one. */
  [[nodiscard]] optional<ipv6_address> ipv6() const noexcept {
    return is_v6_ ? optional<ipv6_address>(v6_) : optional<ipv6_address>();
  }
  /** @brief The interface index of an IPv6 address; 0 if there is none. */
  [[nodiscard]] constexpr std::uint32_t scope() const noexcept { return scope_; }

  [[nodiscard]] friend constexpr bool operator==(const socket_address &a, const socket_address &b) noexcept {
    return a.is_v6_ == b.is_v6_ && a.v4_ == b.v4_ && a.v6_ == b.v6_ && a.scope_ == b.scope_ && a.port_ == b.port_;
  }
  [[nodiscard]] friend constexpr bool operator!=(const socket_address &a, const socket_address &b) noexcept {
    return !(a == b);
  }

private:
  ipv4_address v4_ = ipv4_address::any(); // any() unless it is the one in use
  ipv6_address v6_ = ipv6_address::any();
  std::uint32_t scope_ = 0;
  std::uint16_t port_;
  bool is_v6_ = false;
};

/** @brief Which directions `shutdown` closes. */
enum class shutdown_mode : unsigned char { read, write, both };

namespace detail {

/** @brief An address in the form the system calls take. */
class raw_address {
public:
  /** @brief Room for any address, for calls that return one through `out` and `out_length`. */
  raw_address() noexcept = default;

  explicit raw_address(const socket_address &from) noexcept {
    if (const optional<ipv4_address> v4 = from.ipv4()) {
      struct sockaddr_in in = {};
      in.sin_family = AF_INET;
      in.sin_port = htons(from.port());
      RELOCO_UNSAFE("both are the 4 bytes of an IPv4 address") {
        std::memcpy(&in.sin_addr, v4->octets().data(), sizeof(in.sin_addr));
      }
      store(in, sizeof(in));
    } else if (const optional<ipv6_address> v6 = from.ipv6()) {
      struct sockaddr_in6 in = {};
      in.sin6_family = AF_INET6;
      in.sin6_port = htons(from.port());
      in.sin6_scope_id = from.scope();
      RELOCO_UNSAFE("both are the 16 bytes of an IPv6 address") {
        std::memcpy(&in.sin6_addr, v6->octets().data(), sizeof(in.sin6_addr));
      }
      store(in, sizeof(in));
    }
  }

  /** @brief Copies an address from the system. */
  RELOCO_UNSAFE("callers pass an address of length bytes")
  raw_address(const struct sockaddr *from, socklen_t length) noexcept {
    if (length <= sizeof(storage_)) { // always, or it is left without a family
      std::memcpy(&storage_, from, length);
      length_ = length;
    }
  }

  /** @brief A Unix socket's path; `error::name_too_long` past about 100 bytes, which is all the system takes. */
  [[nodiscard]] static result<raw_address> from_path(string_view path) noexcept {
    struct sockaddr_un un = {};
    if (!is_c_text(path)) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (path.size() >= sizeof(un.sun_path)) {
      return reloco::unexpected(error::name_too_long);
    }
    un.sun_family = AF_UNIX;
    RELOCO_UNSAFE("path is shorter than sun_path, whose last byte stays 0") {
      std::memcpy(un.sun_path, path.data(), path.size());
    }
    raw_address out;
    out.store(un, sizeof(un));
    return out;
  }

  /** @brief As an IP address; `error::address_family_not_supported` if it is of another family. */
  [[nodiscard]] result<socket_address> to_socket_address() const noexcept {
    if (storage_.ss_family == AF_INET && length_ >= sizeof(struct sockaddr_in)) {
      struct sockaddr_in in = {};
      array<std::uint8_t, 4> octets{};
      RELOCO_UNSAFE("storage_ holds a sockaddr_in, and octets has the 4 bytes of its address") {
        std::memcpy(&in, &storage_, sizeof(in));
        std::memcpy(octets.data(), &in.sin_addr, octets.size());
      }
      return socket_address(ipv4_address(octets), ntohs(in.sin_port));
    }
    if (storage_.ss_family == AF_INET6 && length_ >= sizeof(struct sockaddr_in6)) {
      struct sockaddr_in6 in = {};
      array<std::uint8_t, 16> octets{};
      RELOCO_UNSAFE("storage_ holds a sockaddr_in6, and octets has the 16 bytes of its address") {
        std::memcpy(&in, &storage_, sizeof(in));
        std::memcpy(octets.data(), &in.sin6_addr, octets.size());
      }
      return socket_address(ipv6_address(octets), ntohs(in.sin6_port), in.sin6_scope_id);
    }
    return reloco::unexpected(error::address_family_not_supported);
  }

  [[nodiscard]] int family() const noexcept { return storage_.ss_family; }

  /** @brief Calls @p call with the address and its length. */
  template <typename Call> [[nodiscard]] auto pass(Call call) const noexcept {
    RELOCO_UNSAFE("every socket address may be passed as a sockaddr; the call only gets it for its duration") {
      return call(reinterpret_cast<const struct sockaddr *>(&storage_), length_);
    }
  }

  /** @brief Calls @p call to fill in an address and its length. */
  template <typename Call> [[nodiscard]] auto receive(Call call) noexcept {
    length_ = sizeof(storage_);
    RELOCO_UNSAFE("storage_ has room for any address, of which length_ tells the size") {
      return call(reinterpret_cast<struct sockaddr *>(&storage_), &length_);
    }
  }

private:
  template <typename Address> void store(const Address &from, std::size_t size) noexcept {
    static_assert(sizeof(Address) <= sizeof(struct sockaddr_storage));
    RELOCO_UNSAFE("storage_ has room for any address") { std::memcpy(&storage_, &from, size); }
    length_ = static_cast<socklen_t>(size);
  }

  struct sockaddr_storage storage_ = {};
  socklen_t length_ = 0;
};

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

[[nodiscard]] inline result<owned_c_fd> make_socket(int family, int type) noexcept {
#if defined(SOCK_CLOEXEC)
  type |= SOCK_CLOEXEC;
#endif
  RELOCO_UNSAFE("socket returns a new descriptor") { return prepare(adopt(::socket(family, type, 0))); }
}

[[nodiscard]] inline result<void> bind_to(c_fd fd, const raw_address &address) noexcept {
  return check(address.pass([&](const struct sockaddr *to, socklen_t length) noexcept {
    RELOCO_UNSAFE("to is an address of length bytes") { return ::bind(fd.as_raw(), to, length); }
  }));
}

[[nodiscard]] inline result<void> connect_to(c_fd fd, const raw_address &address) noexcept {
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

[[nodiscard]] inline result<owned_c_fd> accept_from(c_fd fd, raw_address &peer) noexcept {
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

[[nodiscard]] inline result<socket_address> local_address_of(c_fd fd) noexcept {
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
 * `error::try_again` if a name server did not answer.
 */
[[nodiscard]] inline result<vector<socket_address>> resolve(const string &host, std::uint16_t port) noexcept {
  if (!detail::is_c_text(host.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
  struct addrinfo hints = {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM; // or every address comes once for each type
  vector<socket_address> found;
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
    const int r = raw.pass([&](const struct sockaddr *to, socklen_t length) noexcept {
      RELOCO_UNSAFE("to is an address of length bytes") { return ::connect(stream.borrow().as_raw(), to, length); }
    });
    if (r != 0 && errno != EINPROGRESS && errno != EINTR) { // interrupted, it goes on in the background
      return reloco::unexpected(from_errno(errno));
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

/** @brief A UDP socket. */
class udp_socket : public detail::socket_base {
public:
  /** @brief What `receive_from` got. */
  struct datagram {
    std::size_t size;
    socket_address sender;
  };

  /** @brief A socket receiving at @p address; port 0 picks a free one. */
  [[nodiscard]] static result<udp_socket> bind(const socket_address &address) noexcept {
    const detail::raw_address raw(address);
    result<owned_c_fd> fd = detail::make_socket(raw.family(), SOCK_DGRAM);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    if (const result<void> r = detail::bind_to(fd->borrow(), raw); !r) {
      return reloco::unexpected(r.error());
    }
    return udp_socket(std::move(*fd));
  }

  /** @brief Sends @p bytes as one datagram; `error::message_too_large` if they do not fit. */
  result<std::size_t> send_to(span<const std::byte> bytes, const socket_address &to) const noexcept {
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
  [[nodiscard]] result<datagram> receive_from(span<std::byte> out) const noexcept {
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
    const result<socket_address> sender = raw.to_socket_address();
    if (!sender) {
      return reloco::unexpected(sender.error());
    }
    return datagram{*n, *sender};
  }

  [[nodiscard]] result<socket_address> local_address() const noexcept { return detail::local_address_of(borrow()); }

private:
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
    if (bytes.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (fds.size() > max_fds) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (fds.empty()) {
      return write_all(bytes);
    }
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
    const result<std::size_t> sent = detail::byte_count(n);
    if (!sent) {
      return reloco::unexpected(sent.error());
    }
    if (*sent == 0) {
      return reloco::unexpected(error::io_error);
    }
    return write_all(bytes.subspan(*sent)); // the descriptors went with the first part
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

  /** @brief Two sockets connected to each other. */
  [[nodiscard]] static result<std::pair<unix_stream, unix_stream>> make_pair() noexcept {
#if defined(SOCK_CLOEXEC)
    constexpr int type = SOCK_STREAM | SOCK_CLOEXEC;
#else
    constexpr int type = SOCK_STREAM;
#endif
    array<int, 2> fds{};
    RELOCO_UNSAFE("socketpair fills fds with two new descriptors, each owned once here") {
      if (::socketpair(AF_UNIX, type, 0, fds.data()) != 0) {
        return reloco::unexpected(from_errno(errno));
      }
      owned_c_fd first = owned_c_fd::from_raw(fds[0]);
      owned_c_fd second = owned_c_fd::from_raw(fds[1]);
      result<owned_c_fd> a = detail::prepare(std::move(first));
      result<owned_c_fd> b = detail::prepare(std::move(second));
      if (!a) {
        return reloco::unexpected(a.error());
      }
      if (!b) {
        return reloco::unexpected(b.error());
      }
      return std::pair<unix_stream, unix_stream>(unix_stream(std::move(*a)), unix_stream(std::move(*b)));
    }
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
   * stays when the listener ends, so remove it (`remove_file`).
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

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
