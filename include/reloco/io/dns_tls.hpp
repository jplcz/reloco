// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file dns_tls.hpp
 * @brief DNS over TLS (RFC 7858): `dns_over_tls`, with which `dns.hpp` asks servers where nobody on the way can read or
 * change what is asked. The TLS library is the one whose header you include (`tls.hpp`).
 *
 * @code
 * net::dns::resolver_config servers;                                                  // or what system_resolver() has
 * (void)servers.servers.try_push_back(net::socket_address(*net::ipv4_address::parse("9.9.9.9"), 853));
 * auto tls = io::openssl_tls::client();                                               // result<openssl_tls>
 * const io::dns_over_tls names(servers, "dns.quad9.net", *tls);
 *
 * auto addresses = co_await io::resolve(r, names, std::move(host), 443);
 * auto server = co_await io::connect_host(r, names, std::move(host), 443);
 * const io::tcp_dialer dialer(r, names);                                              // for an http_client
 * @endcode
 *
 * In C++17 `dns_lookup<Reactor, dns_over_tls<Tls>>` and `host_connector` do this with a handler.
 *
 * - All servers have to show a certificate for that name, which may also be an IP address. One that cannot is not
 * asked, and nothing is ever asked without TLS: if no server will do, the lookup fails.
 * - A server at port 53, as those in a `resolv.conf` are, is asked at port 853.
 * - Each lookup makes a connection and asks both questions on it, and those for the names after the first one if the
 *   host is a short name. All queries have the same size.
 *
 * Empty unless `RELOCO_IO_HAS_SOCKETS`.
 */

#include "dns.hpp"
#include "http_client.hpp"
#include "tls.hpp"

#if RELOCO_IO_HAS_SOCKETS

#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

/** @brief Whom to ask, and the TLS settings of a client for it; see the file comment. It borrows all three. */
template <typename Tls> class RELOCO_POINTER dns_over_tls {
public:
  using tls_type = Tls;

  dns_over_tls(const reloco::net::dns::resolver_config &names RELOCO_LIFETIMEBOUND,
               string_view server_name RELOCO_LIFETIMEBOUND, const Tls &tls RELOCO_LIFETIMEBOUND) noexcept
      : names_(names), server_name_(server_name), tls_(tls) {}

  [[nodiscard]] const reloco::net::dns::resolver_config &settings() const noexcept { return *names_; }
  [[nodiscard]] string_view server_name() const noexcept { return server_name_; }
  [[nodiscard]] const Tls &tls() const noexcept { return *tls_; }

private:
  optional<const reloco::net::dns::resolver_config &> names_;
  string_view server_name_;
  optional<const Tls &> tls_;
};

namespace detail {
template <typename Reactor, typename Tls> struct dns_wire<Reactor, dns_over_tls<Tls>> {
  static constexpr bool encrypted = true;
  using source = dns_over_tls<Tls>;
  using transport = tcp_transport<Reactor>;
  using stream = tls_stream<transport, typename Tls::session_type>;
  using opening = typename stream::handshake_operation;
  using write = stream_write_operation<stream>;
  using read = stream_read_operation<stream>;

  [[nodiscard]] static const reloco::net::dns::resolver_config &
  settings(const source &s RELOCO_LIFETIMEBOUND) noexcept {
    return s.settings();
  }
  [[nodiscard]] static reloco::net::socket_address address(const reloco::net::socket_address &a) noexcept {
    return a.port() != 53 ? a : a.with_port(853);
  }
  [[nodiscard]] static result<stream> wrap(const Reactor &r RELOCO_LIFETIMEBOUND, const source &s RELOCO_LIFETIMEBOUND,
                                           reloco::net::tcp_stream socket,
                                           allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    (void)socket.set_nodelay(true); // questions are written whole
    auto session = s.tls().client_session(s.server_name());
    if (!session) {
      return reloco::unexpected(session.error());
    }
    return stream::try_create(r, transport(std::move(socket)), std::move(*session), tls_stream_options{}, alloc);
  }
};

template <typename Reactor, typename Tls> struct lookup_with<Reactor, dns_over_tls<Tls>> {
  using type = dns_lookup<Reactor, dns_over_tls<Tls>>;
};
} // namespace detail

#if RELOCO_HAS_COROUTINES
/** @brief `co_await`: looks up @p host by asking the servers of @p names over TLS (see `dns_lookup`). Yields a
 * `vector<socket_address>`, IPv6 first. Ends with `operation_canceled` when @p cancel is emitted. */
template <typename Reactor, typename Tls>
host_awaiter<Reactor, dns_lookup<Reactor, dns_over_tls<Tls>>, dns_over_tls<Tls>, vector<reloco::net::socket_address>>
resolve(const Reactor &r RELOCO_LIFETIMEBOUND, const dns_over_tls<Tls> &names RELOCO_LIFETIMEBOUND, string host,
        std::uint16_t port,
        optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, names, std::move(host), port, cancel.as_ptr()};
}
#endif

} // namespace reloco::io

namespace reloco {
template <typename Tls>
struct RELOCO_UNSAFE("borrows of settings and of a name, which nobody changes, and of TLS settings, which are Sync")
    is_sync<io::dns_over_tls<Tls>> : std::true_type {};
} // namespace reloco

#endif // RELOCO_IO_HAS_SOCKETS
