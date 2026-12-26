// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file udp_extras.hpp
 * @brief What the UDP sockets of `posix/socket.hpp` and `windows/socket.hpp` share: the options for multicast and
 * broadcast, and the datagrams that several can be received or sent at once. Included by them, after the system's
 * socket headers.
 */

#include "../../error.hpp"
#include "../../expected.hpp"
#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../address.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace reloco::net {

/** @brief Where `receive_many` puts one datagram: the caller sets `buffer`, the call the rest. */
struct RELOCO_POINTER incoming_datagram {
  span<std::byte> buffer;
  std::size_t size{0}; ///< Bytes received; what did not fit is lost.
  socket_address sender{ipv4_address::any(), 0};

  /** @brief What was received. */
  [[nodiscard]] span<const std::byte> bytes() const noexcept { return span<const std::byte>(buffer).first(size); }
};

/** @brief One datagram for `send_many`. */
struct RELOCO_POINTER outgoing_datagram {
  span<const std::byte> bytes;
  socket_address to;
};

namespace detail {

/** @brief Options of a UDP socket. @p Socket has `set_udp_option(level, option, value)` and `local_address()`. */
template <typename Socket> class udp_options {
#if defined(_WIN32)
  using small_option = DWORD;
#else
  using small_option = unsigned char; // the BSDs take nothing else for IPv4
#endif
  using large_option = unsigned int;

public:
  /**
   * @brief Receives what is sent to @p group, too, by the interface that has the address @p on, or by one the system
   * picks. Bind the socket to the group's port, with `bind_shared` if other programs of this machine listen as well.
   */
  result<void> join_group(const ipv4_address &group, const ipv4_address &on = ipv4_address::any()) const noexcept {
    return self().set_udp_option(IPPROTO_IP, IP_ADD_MEMBERSHIP, membership(group, on));
  }
  result<void> leave_group(const ipv4_address &group, const ipv4_address &on = ipv4_address::any()) const noexcept {
    return self().set_udp_option(IPPROTO_IP, IP_DROP_MEMBERSHIP, membership(group, on));
  }
  /** @brief The same for IPv6, where interfaces are numbered (`socket_address::scope`); 0 lets the system pick. */
  result<void> join_group(const ipv6_address &group, std::uint32_t interface_index = 0) const noexcept {
    return self().set_udp_option(IPPROTO_IPV6, IPV6_JOIN_GROUP, membership(group, interface_index));
  }
  result<void> leave_group(const ipv6_address &group, std::uint32_t interface_index = 0) const noexcept {
    return self().set_udp_option(IPPROTO_IPV6, IPV6_LEAVE_GROUP, membership(group, interface_index));
  }

  /** @brief Whether this machine gets what this socket sends to a group (on Windows, what it receives). At first yes.
   */
  result<void> set_multicast_loop(bool on) const noexcept {
    return by_family(IP_MULTICAST_LOOP, IPV6_MULTICAST_LOOP, on ? 1U : 0U);
  }
  /** @brief How many routers may pass on what is sent to a group. At first 1, for this network only. */
  result<void> set_multicast_hops(std::uint8_t hops) const noexcept {
    return by_family(IP_MULTICAST_TTL, IPV6_MULTICAST_HOPS, hops);
  }
  /** @brief The interface that what is sent to a group leaves by. */
  result<void> set_multicast_interface(const ipv4_address &address) const noexcept {
    return self().set_udp_option(IPPROTO_IP, IP_MULTICAST_IF, membership(address, address).imr_interface);
  }
  result<void> set_multicast_interface(std::uint32_t interface_index) const noexcept {
    return self().set_udp_option(IPPROTO_IPV6, IPV6_MULTICAST_IF, static_cast<large_option>(interface_index));
  }
  /** @brief Whether sending to a broadcast address is allowed. At first not. */
  result<void> set_broadcast(bool on) const noexcept {
    return self().set_udp_option(SOL_SOCKET, SO_BROADCAST, on ? 1 : 0);
  }

protected:
  udp_options() noexcept = default;
  udp_options(udp_options &&) noexcept = default;
  udp_options &operator=(udp_options &&) noexcept = default;
  ~udp_options() = default;

private:
  [[nodiscard]] const Socket &self() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("CRTP: only Socket derives from udp_options<Socket>") { return static_cast<const Socket &>(*this); }
  }

  result<void> by_family(int v4, int v6, std::uint8_t value) const noexcept {
    const result<socket_address> local = self().local_address();
    if (!local) {
      return reloco::unexpected(local.error());
    }
    return local->is_ipv4() ? self().set_udp_option(IPPROTO_IP, v4, static_cast<small_option>(value))
                            : self().set_udp_option(IPPROTO_IPV6, v6, static_cast<large_option>(value));
  }

  [[nodiscard]] static struct ip_mreq membership(const ipv4_address &group, const ipv4_address &on) noexcept {
    struct ip_mreq m = {};
    RELOCO_UNSAFE("each pair is the 4 bytes of an IPv4 address") {
      std::memcpy(&m.imr_multiaddr, group.octets().data(), sizeof(m.imr_multiaddr));
      std::memcpy(&m.imr_interface, on.octets().data(), sizeof(m.imr_interface));
    }
    return m;
  }
  [[nodiscard]] static struct ipv6_mreq membership(const ipv6_address &group, std::uint32_t interface_index) noexcept {
    struct ipv6_mreq m = {};
    RELOCO_UNSAFE("both are the 16 bytes of an IPv6 address") {
      std::memcpy(&m.ipv6mr_multiaddr, group.octets().data(), sizeof(m.ipv6mr_multiaddr));
    }
    m.ipv6mr_interface = interface_index;
    return m;
  }
};

} // namespace detail
} // namespace reloco::net
