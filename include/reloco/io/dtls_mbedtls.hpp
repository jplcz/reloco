// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file dtls_mbedtls.hpp
 * @brief DTLS 1.2 for `dtls_socket` (`dtls.hpp`) by Mbed TLS 3.6 or later, built with `MBEDTLS_SSL_PROTO_DTLS`; a
 * server also needs `MBEDTLS_SSL_COOKIE_C` and `MBEDTLS_SSL_DTLS_HELLO_VERIFY`. Including this file is the choice of
 * the library; link `mbedtls`, `mbedx509` and its crypto library yourself.
 *
 * @code
 * auto client = io::mbedtls_dtls::client(ca_pem);
 * auto server = io::mbedtls_dtls::server(chain_pem, key_pem);
 * auto device = io::mbedtls_dtls::client_with_key("device-7", key);
 * auto hub = io::mbedtls_dtls::server_with_keys();                // then add_key("device-7", key)
 * @endcode
 *
 * With or without the library's PSA functions, as `tls_mbedtls.hpp` says.
 */

#include "../allocator.hpp"
#include "../default_allocator.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "../unique_ptr.hpp"
#include "../value_ptr.hpp"
#include "dtls.hpp"
#include "tls_mbedtls.hpp"

#if RELOCO_IO_HAS_SOCKETS && defined(MBEDTLS_SSL_PROTO_DTLS)

#if defined(MBEDTLS_SSL_SRV_C) && defined(MBEDTLS_SSL_COOKIE_C) && defined(MBEDTLS_SSL_DTLS_HELLO_VERIFY)
#define RELOCO_DETAIL_MBEDTLS_DTLS_SERVER 1
#include <mbedtls/ssl_cookie.h>
#else
#define RELOCO_DETAIL_MBEDTLS_DTLS_SERVER 0
#endif
#if defined(MBEDTLS_SSL_HANDSHAKE_WITH_PSK_ENABLED)
#define RELOCO_DETAIL_MBEDTLS_DTLS_KEYS 1
#else
#define RELOCO_DETAIL_MBEDTLS_DTLS_KEYS 0
#endif

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace reloco::io {

namespace detail {
/** @brief At an address of its own, which the configuration has. */
struct mbedtls_dtls_state {
  mbedtls_dtls_state(allocator_ref alloc RELOCO_LIFETIMEBOUND, bool is_server) noexcept
      : keys(alloc), server(is_server) {
#if RELOCO_DETAIL_MBEDTLS_DTLS_SERVER
    RELOCO_UNSAFE("it is this object's own") { ::mbedtls_ssl_cookie_init(&cookies); }
#endif
  }
  mbedtls_dtls_state(const mbedtls_dtls_state &) = delete;
  mbedtls_dtls_state &operator=(const mbedtls_dtls_state &) = delete;
  ~mbedtls_dtls_state() {
#if RELOCO_DETAIL_MBEDTLS_DTLS_SERVER
    RELOCO_UNSAFE("it is this object's own") { ::mbedtls_ssl_cookie_free(&cookies); }
#endif
  }
  dtls_keys keys;
  const bool server;
#if RELOCO_DETAIL_MBEDTLS_DTLS_SERVER
  ::mbedtls_ssl_cookie_ctx cookies{};
#endif
};
} // namespace detail

/** @brief One connection, for a `dtls_socket`. Made by an `mbedtls_dtls`. */
class RELOCO_OWNER mbedtls_dtls_session {
public:
  static constexpr bool thread_safe = mbedtls_session::thread_safe;

  mbedtls_dtls_session(mbedtls_dtls_session &&) noexcept = default; // before attach()
  mbedtls_dtls_session &operator=(mbedtls_dtls_session &&) = delete;
  mbedtls_dtls_session(const mbedtls_dtls_session &) = delete;
  mbedtls_dtls_session &operator=(const mbedtls_dtls_session &) = delete;
  ~mbedtls_dtls_session() = default;

  /** @brief The library's object, for its other functions. Before the session is given to a `dtls_socket`. */
  [[nodiscard]] ::mbedtls_ssl_context *native() noexcept RELOCO_LIFETIMEBOUND { return tls_.native(); }

  // The rest is for dtls_socket.

  void attach(dtls_wire &wire RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    wire_ = std::addressof(wire);
    RELOCO_UNSAFE("the context is this object's own, which stays where it is and outlives it") {
      ::mbedtls_ssl_set_bio(native(), this, &send, &receive, nullptr);
      ::mbedtls_ssl_set_timer_cb(native(), this, &set_timer, &get_timer);
      ::mbedtls_ssl_set_mtu(native(), static_cast<std::uint16_t>(wire.limit()));
      ::mbedtls_ssl_set_user_data_p(native(), this);
    }
    introduced_ = introduce();
  }
  [[nodiscard]] result<void> handshake() noexcept {
    if (!introduced_) {
      return reloco::unexpected(error::allocation_failed);
    }
    sent_ = false;
    RELOCO_UNSAFE("the context is this object's own") {
      const int r = ::mbedtls_ssl_handshake(native());
      if (r == 0) {
        return {};
      }
      if (r == MBEDTLS_ERR_SSL_HELLO_VERIFY_REQUIRED) { // the cookie is on its way; now it begins again
        introduced_ = ::mbedtls_ssl_session_reset(native()) == 0 && introduce();
        return reloco::unexpected(introduced_ ? error::try_again : error::allocation_failed);
      }
      const error why = error_of(r);
      if (why == error::try_again && sent_ && server_) {
        wire_->confirm(); // it was answered with more than a cookie
      }
      if (why != error::try_again && !sent_ && r != MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE) {
        // The library does not always say that it gives up. The other side would go on until its time limit.
        (void)::mbedtls_ssl_send_alert_message(native(), MBEDTLS_SSL_ALERT_LEVEL_FATAL,
                                               MBEDTLS_SSL_ALERT_MSG_HANDSHAKE_FAILURE);
      }
      return reloco::unexpected(why);
    }
  }
  [[nodiscard]] result<std::size_t> read(span<std::byte> out) noexcept { return tls_.read(out); }
  [[nodiscard]] result<void> write(span<const std::byte> data) noexcept {
    const auto n = tls_.write(data);
    return n ? result<void>() : result<void>(reloco::unexpected(n.error()));
  }
  void close() noexcept { (void)tls_.close(); }
  [[nodiscard]] optional<instant> due(instant) const noexcept {
    return timed_ ? optional<instant>(final_) : optional<instant>();
  }
  [[nodiscard]] string_view identity() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the wire of attach(), which is next to this") { return wire_ ? wire_->name() : string_view(); }
  }
  [[nodiscard]] string_view failure() const noexcept RELOCO_LIFETIMEBOUND { return tls_.failure(); }

private:
  friend class mbedtls_dtls;
  mbedtls_dtls_session(mbedtls_session &&s RELOCO_LIFETIMEBOUND,
                       const detail::mbedtls_dtls_state &of RELOCO_LIFETIMEBOUND) noexcept
      : tls_(std::move(s)), state_(std::addressof(of)), server_(of.server) {}

  [[nodiscard]] error error_of(int r) noexcept {
    const error why = tls_.error_of(r);
    return r == MBEDTLS_ERR_SSL_TIMEOUT ? error::timed_out : why;
  }
  /** @brief Tells a server's context who the client is. */
  [[nodiscard]] bool introduce() noexcept {
#if RELOCO_DETAIL_MBEDTLS_DTLS_SERVER
    if (server_) {
      RELOCO_UNSAFE("the context is this object's own, and copies the id; wire_ is that of attach()") {
        const auto id = wire_->id();
        return ::mbedtls_ssl_set_client_transport_id(native(), reinterpret_cast<const unsigned char *>(id.data()),
                                                     id.size()) == 0;
      }
    }
#endif
    return true;
  }

  static int send(void *to, const unsigned char *data, std::size_t size) noexcept {
    RELOCO_UNSAFE("the library calls this with attach()'s session and size bytes, never more than 64 KiB") {
      auto &self = *static_cast<mbedtls_dtls_session *>(to);
      self.sent_ = true;
      return self.wire_->put(span<const std::byte>(reinterpret_cast<const std::byte *>(data), size))
                 ? static_cast<int>(size)
                 : MBEDTLS_ERR_SSL_WANT_WRITE;
    }
  }
  static int receive(void *from, unsigned char *out, std::size_t size) noexcept {
    RELOCO_UNSAFE("the library calls this with attach()'s session and room for size bytes") {
      const std::size_t n = static_cast<mbedtls_dtls_session *>(from)->wire_->take(
          span<std::byte>(reinterpret_cast<std::byte *>(out), size));
      return n == 0 ? MBEDTLS_ERR_SSL_WANT_READ : static_cast<int>(n);
    }
  }
  static void set_timer(void *of, std::uint32_t middle, std::uint32_t final) noexcept {
    RELOCO_UNSAFE("the library calls this with attach()'s session") {
      auto &self = *static_cast<mbedtls_dtls_session *>(of);
      const instant now = self.wire_->now();
      self.timed_ = final != 0;
      self.middle_ = now + duration::from_millis(middle);
      self.final_ = now + duration::from_millis(final);
    }
  }
  /** @brief -1: there is none; else how many of the two times have passed. */
  static int get_timer(void *of) noexcept {
    RELOCO_UNSAFE("the library calls this with attach()'s session") {
      const auto &self = *static_cast<const mbedtls_dtls_session *>(of);
      const instant now = self.wire_->now();
      return !self.timed_ ? -1 : now >= self.final_ ? 2 : now >= self.middle_ ? 1 : 0;
    }
  }

  mbedtls_session tls_;
  value_ptr<const detail::mbedtls_dtls_state> state_; // which made it and has to outlive it
  value_ptr<dtls_wire> wire_{};
  instant middle_{};
  instant final_{};
  bool server_;
  bool timed_{false};
  bool introduced_{false};
  bool sent_{false};
};

/** @brief What all connections of a program's client or server have in common: certificates, keys and settings. Set it
 * up first; then any thread may make sessions from it. It must outlive them. */
class RELOCO_OWNER mbedtls_dtls {
public:
  using session_type = mbedtls_dtls_session;

  /** @brief For a client that trusts only the certificates in @p trusted_pem. */
  [[nodiscard]] static result<mbedtls_dtls>
  client(string_view trusted_pem, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(false, alloc);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->trust(trusted_pem));
    }
    return made;
  }
#if RELOCO_DETAIL_MBEDTLS_DTLS_KEYS
  /** @brief For a client that has no certificates, but a key it shares with the server, which knows it by
   * @p identity. The key is random, not a password: 16 bytes or more. */
  [[nodiscard]] static result<mbedtls_dtls>
  client_with_key(string_view identity, span<const std::byte> key,
                  allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(false, alloc);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->state_->keys.add(identity, key));
      RELOCO_UNSAFE("the configuration is made's own, and copies both") {
        const int r =
            ::mbedtls_ssl_conf_psk(made->native(), reinterpret_cast<const unsigned char *>(key.data()), key.size(),
                                   reinterpret_cast<const unsigned char *>(identity.data()), identity.size());
        if (r != 0) {
          return reloco::unexpected(error::invalid_argument);
        }
      }
    }
    return made;
  }
#endif
#if RELOCO_DETAIL_MBEDTLS_DTLS_SERVER
  /** @brief For a server with the certificate that is first in @p chain_pem, followed by those that vouch for it. */
  [[nodiscard]] static result<mbedtls_dtls>
  server(string_view chain_pem, string_view key_pem,
         allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(true, alloc);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->set_certificate(chain_pem, key_pem));
    }
    return made;
  }
#if RELOCO_DETAIL_MBEDTLS_DTLS_KEYS
  /** @brief For a server without a certificate: give it keys with `add_key`. */
  [[nodiscard]] static result<mbedtls_dtls>
  server_with_keys(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    return make(true, alloc);
  }
  /** @brief A server only: takes the client that has this key, and gives `dtls_socket::identity` its name, of at most
   * 120 bytes. Any number of them, before the first session. */
  [[nodiscard]] result<void> add_key(string_view identity, span<const std::byte> key) noexcept {
    if (!tls_.state_->server) {
      return reloco::unexpected(error::invalid_state);
    }
    if (key.size() > MBEDTLS_PSK_MAX_LEN) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_RETURN_IF_ERROR(state_->keys.add(identity, key));
    RELOCO_UNSAFE("the keys stay where they are, and outlive the sessions of this") {
      ::mbedtls_ssl_conf_psk_cb(native(), &find_key, std::addressof(state_->keys));
    }
    return {};
  }
#endif
#endif

  /** @brief Also trusts the certificates in @p pem. */
  [[nodiscard]] result<void> trust(string_view pem) noexcept { return tls_.trust(pem); }
  /** @brief The certificate this side shows, and its private key, which is not encrypted. Once. */
  [[nodiscard]] result<void> set_certificate(string_view chain_pem, string_view key_pem) noexcept {
    return tls_.set_certificate(chain_pem, key_pem);
  }
  /** @brief A server only: every client without a key has to show a certificate that one of @p trusted_pem vouches
   * for. */
  [[nodiscard]] result<void> require_client_certificate(string_view trusted_pem) noexcept {
    return tls_.require_client_certificate(trusted_pem);
  }

  /** @brief Of a client: a connection to @p host, a name or an address, which the certificate has to be for. */
  [[nodiscard]] RELOCO_NOINLINE result<mbedtls_dtls_session>
  client_session(string_view host) const noexcept RELOCO_LIFETIMEBOUND {
    return finish(tls_.client_session(host));
  }
  /** @brief Of a client with a key: a connection to the server that has it too. */
  [[nodiscard]] RELOCO_NOINLINE result<mbedtls_dtls_session> client_session() const noexcept RELOCO_LIFETIMEBOUND {
    if (tls_.state_->server || state_->keys.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto s = tls_.session();
    if (s) {
      RELOCO_UNSAFE("the session is new") { // says that there is no name to check
        if (::mbedtls_ssl_set_hostname(s->native(), nullptr) != 0) {
          return reloco::unexpected(error::allocation_failed);
        }
      }
    }
    return finish(std::move(s));
  }
  /** @brief Of a server: the next connection. */
  [[nodiscard]] RELOCO_NOINLINE result<mbedtls_dtls_session> server_session() const noexcept RELOCO_LIFETIMEBOUND {
    return finish(tls_.server_session());
  }

  /** @brief The library's object, for its other functions, before the first session is made. */
  [[nodiscard]] ::mbedtls_ssl_config *native() noexcept RELOCO_LIFETIMEBOUND { return tls_.native(); }

private:
  mbedtls_dtls(mbedtls_tls tls, unique_ptr<detail::mbedtls_dtls_state> s) noexcept
      : state_(std::move(s)), tls_(std::move(tls)) {}

  [[nodiscard]] static result<mbedtls_dtls> make(bool server, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    auto tls = mbedtls_tls::make(server, alloc, true);
    if (!tls) {
      return reloco::unexpected(tls.error());
    }
    auto s = unique_ptr<detail::mbedtls_dtls_state>::try_allocate(alloc, alloc, server);
    if (!s) {
      return reloco::unexpected(s.error());
    }
#if RELOCO_DETAIL_MBEDTLS_DTLS_SERVER
    if (server) {
      RELOCO_UNSAFE("the state outlives the sessions of the configuration, and keeps its address") {
        auto &cookies = (*s)->cookies;
#if MBEDTLS_VERSION_NUMBER < 0x04000000
        const int r = ::mbedtls_ssl_cookie_setup(&cookies, &mbedtls_tls::random_bytes, tls->state_.get());
#else
        const int r = ::mbedtls_ssl_cookie_setup(&cookies);
#endif
        if (r != 0) {
          return reloco::unexpected(error::allocation_failed);
        }
        ::mbedtls_ssl_conf_dtls_cookies(tls->native(), &::mbedtls_ssl_cookie_write, &::mbedtls_ssl_cookie_check,
                                        &cookies);
      }
    }
#endif
    return mbedtls_dtls(std::move(*tls), std::move(*s));
  }
  [[nodiscard]] RELOCO_NOINLINE result<mbedtls_dtls_session>
  finish(result<mbedtls_session> &&s) const noexcept RELOCO_LIFETIMEBOUND {
    if (!s) {
      return reloco::unexpected(s.error());
    }
    return mbedtls_dtls_session(std::move(*s), *state_);
  }

#if RELOCO_DETAIL_MBEDTLS_DTLS_SERVER && RELOCO_DETAIL_MBEDTLS_DTLS_KEYS
  static int find_key(void *of, ::mbedtls_ssl_context *ssl, const unsigned char *identity, std::size_t size) noexcept {
    RELOCO_UNSAFE(
        "the library calls this with the keys of add_key(), a session's context, whose data attach() set, and "
        "size bytes") {
      const string_view name(reinterpret_cast<const char *>(identity), size);
      const auto key = static_cast<const detail::dtls_keys *>(of)->find(name);
      if (!key) {
        return MBEDTLS_ERR_SSL_UNKNOWN_IDENTITY;
      }
      static_cast<mbedtls_dtls_session *>(::mbedtls_ssl_get_user_data_p(ssl))->wire_->name(name);
      return ::mbedtls_ssl_set_hs_psk(ssl, reinterpret_cast<const unsigned char *>(key->data()), key->size());
    }
  }
#endif

  unique_ptr<detail::mbedtls_dtls_state> state_; // destroyed after tls_
  mbedtls_tls tls_;
};

} // namespace reloco::io

namespace reloco {
template <>
struct RELOCO_UNSAFE("a connection may be used by one thread after another")
    is_send<io::mbedtls_dtls_session> : std::bool_constant<io::mbedtls_session::thread_safe> {};
template <>
struct RELOCO_UNSAFE("with threads, the library locks what sessions share")
    is_send<io::mbedtls_dtls> : std::bool_constant<io::mbedtls_session::thread_safe> {};
template <>
struct RELOCO_UNSAFE("its const functions only make sessions; with threads, the library locks what they share")
    is_sync<io::mbedtls_dtls> : std::bool_constant<io::mbedtls_session::thread_safe> {};
} // namespace reloco

#endif
