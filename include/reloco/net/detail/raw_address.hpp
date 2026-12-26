// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// Private to posix/socket.hpp and windows/socket.hpp, which include their system's socket headers first.

#include "../../array.hpp"
#include "../../error.hpp"
#include "../../expected.hpp"
#include "../../lifetime.hpp"
#include "../../optional.hpp"
#include "../../string_view.hpp"
#include "../address.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace reloco::net::detail {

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
    const auto size = static_cast<std::size_t>(length); // socklen_t is an int on Windows
    if (size <= sizeof(storage_)) {                     // always, or it is left without a family
      RELOCO_UNSAFE("from has length bytes, as callers ensure, and they fit") { std::memcpy(&storage_, from, size); }
      length_ = length;
    }
  }

#if defined(RELOCO_HAS_POSIX_OS) && RELOCO_HAS_POSIX_OS
  /** @brief A Unix socket's path, or `@` and a name in Linux's abstract namespace, where the system has a zero byte
   * instead of the `@`. `error::name_too_long` past about 100 bytes, which is all the system takes. */
  [[nodiscard]] static result<raw_address> from_path(string_view path) noexcept {
    struct sockaddr_un un = {};
    if (!path.empty() && path[0] == '@') {
#if defined(__linux__)
      const string_view name = path.substr(1);
      if (name.empty()) {
        return reloco::unexpected(error::invalid_argument);
      }
      if (path.size() > sizeof(un.sun_path)) {
        return reloco::unexpected(error::name_too_long);
      }
      un.sun_family = AF_UNIX;
      RELOCO_UNSAFE("the zero byte and the name fit in sun_path") {
        std::memcpy(&un.sun_path[1], name.data(), name.size());
      }
      raw_address out;
      out.store(un, offsetof(struct sockaddr_un, sun_path) + path.size()); // the length tells where the name ends
      return out;
#else
      return reloco::unexpected(error::unsupported_operation); // and not a file of that name
#endif
    }
    if (!reloco::posix::detail::is_c_text(path)) {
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

  /** @brief Copies a Unix socket's path, in the form `from_path` takes, to @p out and returns its length; 0 for a
   * socket without one. */
  [[nodiscard]] std::size_t copy_path(array<char, sizeof(sockaddr_un::sun_path)> &out) const noexcept {
    constexpr std::size_t before = offsetof(struct sockaddr_un, sun_path);
    const auto length = static_cast<std::size_t>(length_);
    if (storage_.ss_family != AF_UNIX || length <= before) {
      return 0;
    }
    struct sockaddr_un un = {};
    const std::size_t most = length - before < out.size() ? length - before : out.size();
    RELOCO_UNSAFE("storage_ holds an address of length_ bytes, of which most are the path's, and out has room for "
                  "them") {
      std::memcpy(&un, &storage_, before + most);
      std::memcpy(out.data(), un.sun_path, most);
    }
#if defined(__linux__)
    if (out[0] == '\0' && most > 1) {
      out[0] = '@';
      return most; // may hold zero bytes
    }
#endif
    std::size_t size = 0;
    while (size < most && out[size] != '\0') {
      ++size;
    }
    return size;
  }
#endif

  /** @brief As an IP address; `error::address_family_not_supported` if it is of another family. */
  [[nodiscard]] result<socket_address> to_socket_address() const noexcept {
    if (storage_.ss_family == AF_INET && static_cast<std::size_t>(length_) >= sizeof(struct sockaddr_in)) {
      struct sockaddr_in in = {};
      array<std::uint8_t, 4> octets{};
      RELOCO_UNSAFE("storage_ holds a sockaddr_in, and octets has the 4 bytes of its address") {
        std::memcpy(&in, &storage_, sizeof(in));
        std::memcpy(octets.data(), &in.sin_addr, octets.size());
      }
      return socket_address(ipv4_address(octets), ntohs(in.sin_port));
    }
    if (storage_.ss_family == AF_INET6 && static_cast<std::size_t>(length_) >= sizeof(struct sockaddr_in6)) {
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

} // namespace reloco::net::detail
