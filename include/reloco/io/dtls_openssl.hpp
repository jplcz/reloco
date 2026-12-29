// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file dtls_openssl.hpp
 * @brief DTLS 1.2 for `dtls_socket` (`dtls.hpp`) by OpenSSL 1.1.1 or later. Including this file is the choice of the
 * library; link it yourself.
 *
 * @code
 * auto client = io::openssl_dtls::client(ca_pem);                 // or client(), with the system's certificates
 * auto server = io::openssl_dtls::server(chain_pem, key_pem);
 * auto device = io::openssl_dtls::client_with_key("device-7", key);
 * auto hub = io::openssl_dtls::server_with_keys();                // then add_key("device-7", key)
 * @endcode
 *
 * Some small devices know only `TLS_PSK_WITH_AES_128_CCM_8`, which OpenSSL holds to be too weak: its tag has 64 bits.
 * To allow it, name it on `native()`: `SSL_CTX_set_cipher_list(tls->native(), "PSK-AES128-CCM8:@SECLEVEL=0")`.
 */

#include "../allocator.hpp"
#include "../array.hpp"
#include "../default_allocator.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../secure_wipe.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "../unique_ptr.hpp"
#include "../value_ptr.hpp"
#include "dtls.hpp"
#include "tls_openssl.hpp"

#if RELOCO_IO_HAS_SOCKETS

#if defined(LIBWOLFSSL_VERSION_HEX) || defined(LIBRESSL_VERSION_NUMBER)
#error "dtls_openssl.hpp is for OpenSSL itself"
#endif

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <utility>

namespace reloco::io {

namespace detail {
/** @brief What the sessions of an `openssl_dtls` read. */
struct openssl_dtls_state {
  explicit openssl_dtls_state(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : keys(alloc) {}
  openssl_dtls_state(const openssl_dtls_state &) = delete;
  openssl_dtls_state &operator=(const openssl_dtls_state &) = delete;
  ~openssl_dtls_state() { secure_wipe(secret.as_span()); }
  dtls_keys keys;
  array<std::byte, 32> secret{}; // for the cookies
};
} // namespace detail

/** @brief One connection, for a `dtls_socket`. Made by an `openssl_dtls`. */
class RELOCO_OWNER openssl_dtls_session {
public:
  static constexpr bool thread_safe = true;

  openssl_dtls_session(openssl_dtls_session &&) noexcept = default; // before attach()
  openssl_dtls_session &operator=(openssl_dtls_session &&) = delete;
  openssl_dtls_session(const openssl_dtls_session &) = delete;
  openssl_dtls_session &operator=(const openssl_dtls_session &) = delete;
  ~openssl_dtls_session() = default;

  /** @brief OpenSSL's object, for its other functions. Before the session is given to a `dtls_socket`. */
  [[nodiscard]] ::SSL *native() const noexcept RELOCO_LIFETIMEBOUND { return tls_.native(); }

  // The rest is for dtls_socket.

  void attach(dtls_wire &wire RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    wire_ = std::addressof(wire);
    RELOCO_UNSAFE("the object is this session's own, and frees the BIO, whose data is this session, which stays where "
                  "it is and outlives it; without a BIO it fails in its handshake") {
      ::BIO *const bio = method() != nullptr ? ::BIO_new(method()) : nullptr;
      if (bio != nullptr) {
        ::BIO_set_data(bio, this);
        ::BIO_set_init(bio, 1);
      }
      ::SSL_set_bio(native(), bio, bio); // one reference for both
      (void)::SSL_set_options(native(), SSL_OP_NO_QUERY_MTU);
      (void)::SSL_ctrl(native(), SSL_CTRL_SET_MTU, static_cast<long>(wire.limit()), nullptr);
    }
  }
  [[nodiscard]] result<void> handshake() noexcept {
    RELOCO_UNSAFE("the object is this session's own, and its functions for cookies are those of openssl_dtls") {
      ::ERR_clear_error();
      if (listening_) { // unlike a handshake, it takes a client's cookie also if it is the first it sees of it
        ::BIO_ADDR *const nobody = ::BIO_ADDR_new();
        const int r = nobody == nullptr ? 0 : ::DTLSv1_listen(native(), nobody);
        ::BIO_ADDR_free(nobody);
        ::ERR_clear_error();
        if (r <= 0) {
          return reloco::unexpected(error::try_again); // or what came was nothing: another may
        }
        listening_ = false;
        wire_->confirm();
      }
      (void)::SSL_ctrl(native(), DTLS_CTRL_HANDLE_TIMEOUT, 0, nullptr); // if it is time, sends again
    }
    return tls_.handshake();
  }
  [[nodiscard]] result<std::size_t> read(span<std::byte> out) noexcept { return tls_.read(out); }
  [[nodiscard]] result<void> write(span<const std::byte> data) noexcept {
    const auto n = tls_.write(data);
    return n ? result<void>() : result<void>(reloco::unexpected(n.error()));
  }
  void close() noexcept { (void)tls_.close(); }
  [[nodiscard]] optional<instant> due(instant now) const noexcept {
    RELOCO_UNSAFE("the object is this session's own, and left fits what OpenSSL gives") {
      ::timeval left{};
      if (::SSL_ctrl(native(), DTLS_CTRL_GET_TIMEOUT, 0, &left) <= 0) {
        return nullopt;
      }
      return now + duration::from_secs(static_cast<std::uint64_t>(left.tv_sec)) +
             duration::from_micros(static_cast<std::uint64_t>(left.tv_usec));
    }
  }
  [[nodiscard]] string_view identity() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("gives null, or a text of the session's own") {
      const char *const name = ::SSL_get_psk_identity(native());
      return name == nullptr ? string_view() : string_view(name);
    }
  }
  [[nodiscard]] string_view failure() const noexcept RELOCO_LIFETIMEBOUND { return tls_.failure(); }

private:
  friend class openssl_dtls;
  openssl_dtls_session(openssl_session &&s RELOCO_LIFETIMEBOUND,
                       const detail::openssl_dtls_state &state RELOCO_LIFETIMEBOUND, bool server) noexcept
      : tls_(std::move(s)), state_(std::addressof(state)), listening_(server) {}

  static const ::BIO_METHOD *method() noexcept {
    RELOCO_UNSAFE("made once, by the first caller, never changed, and kept until the program ends") {
      static const ::BIO_METHOD *const made = make_method();
      return made;
    }
  }
  static ::BIO_METHOD *make_method() noexcept {
    RELOCO_UNSAFE("the method is kept until the program ends") {
      ::BIO_METHOD *const m = ::BIO_meth_new(::BIO_get_new_index() | BIO_TYPE_SOURCE_SINK, "reloco datagrams");
      if (m != nullptr) {
        (void)::BIO_meth_set_read(m, &receive);
        (void)::BIO_meth_set_write(m, &send);
        (void)::BIO_meth_set_ctrl(m, &control);
      }
      return m;
    }
  }
  static int receive(::BIO *bio, char *out, int size) noexcept {
    RELOCO_UNSAFE("OpenSSL calls this with a BIO of attach() and room for size bytes") {
      ::BIO_clear_retry_flags(bio);
      if (out == nullptr || size <= 0) {
        return 0;
      }
      auto &wire = *static_cast<openssl_dtls_session *>(::BIO_get_data(bio))->wire_;
      const std::size_t n =
          wire.take(span<std::byte>(reinterpret_cast<std::byte *>(out), static_cast<std::size_t>(size)));
      if (n == 0) {
        ::BIO_set_retry_read(bio);
        return -1;
      }
      return static_cast<int>(n);
    }
  }
  static int send(::BIO *bio, const char *data, int size) noexcept {
    RELOCO_UNSAFE("OpenSSL calls this with a BIO of attach() and size bytes") {
      ::BIO_clear_retry_flags(bio);
      if (data == nullptr || size <= 0) {
        return 0;
      }
      auto &wire = *static_cast<openssl_dtls_session *>(::BIO_get_data(bio))->wire_;
      if (!wire.put(span<const std::byte>(reinterpret_cast<const std::byte *>(data), static_cast<std::size_t>(size)))) {
        ::BIO_set_retry_write(bio);
        return -1;
      }
      return size;
    }
  }
  static long control(::BIO *bio, int command, long, void *) noexcept {
    RELOCO_UNSAFE("OpenSSL calls this with a BIO of attach()") {
      switch (command) {
      case BIO_CTRL_FLUSH:
        return 1;
      case BIO_CTRL_DGRAM_QUERY_MTU:
      case BIO_CTRL_DGRAM_GET_FALLBACK_MTU:
        return static_cast<long>(static_cast<openssl_dtls_session *>(::BIO_get_data(bio))->wire_->limit());
      default:
        return 0;
      }
    }
  }

  openssl_session tls_;
  value_ptr<const detail::openssl_dtls_state> state_;
  value_ptr<dtls_wire> wire_{};
  bool listening_; // for a client that shows its cookie
};

/** @brief What all connections of a program's client or server have in common: certificates, keys and settings. Set it
 * up first; then any thread may make sessions from it. It must outlive them. */
class RELOCO_OWNER openssl_dtls {
public:
  using session_type = openssl_dtls_session;

  /** @brief For a client that trusts the certificates OpenSSL finds on the system. */
  [[nodiscard]] static result<openssl_dtls>
  client(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(false, alloc);
    if (made) {
      RELOCO_UNSAFE("the context is made's own") {
        if (::SSL_CTX_set_default_verify_paths(made->native()) != 1) {
          return reloco::unexpected(error::not_found);
        }
      }
    }
    return made;
  }
  /** @brief For a client that trusts only the certificates in @p trusted_pem. */
  [[nodiscard]] static result<openssl_dtls>
  client(string_view trusted_pem, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(false, alloc);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->trust(trusted_pem));
    }
    return made;
  }
  /** @brief For a client that has no certificates, but a key it shares with the server, which knows it by
   * @p identity. The key is random, not a password: 16 bytes or more. */
  [[nodiscard]] static result<openssl_dtls>
  client_with_key(string_view identity, span<const std::byte> key,
                  allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(false, alloc);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->only_keys());
      RELOCO_RETURN_IF_ERROR(made->state_->keys.add(identity, key));
    }
    return made;
  }
  /** @brief For a server with the certificate that is first in @p chain_pem, followed by those that vouch for it. */
  [[nodiscard]] static result<openssl_dtls>
  server(string_view chain_pem, string_view key_pem,
         allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(true, alloc);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->set_certificate(chain_pem, key_pem));
    }
    return made;
  }
  /** @brief For a server without a certificate: give it keys with `add_key`. */
  [[nodiscard]] static result<openssl_dtls>
  server_with_keys(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(true, alloc);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->only_keys());
    }
    return made;
  }

  /** @brief Also trusts the certificates in @p pem. */
  [[nodiscard]] result<void> trust(string_view pem) noexcept { return tls_.trust(pem); }
  /** @brief The certificate this side shows, and its private key, which is not encrypted. */
  [[nodiscard]] result<void> set_certificate(string_view chain_pem, string_view key_pem) noexcept {
    return tls_.set_certificate(chain_pem, key_pem);
  }
  /** @brief A server only: every client without a key has to show a certificate that one of @p trusted_pem vouches
   * for. */
  [[nodiscard]] result<void> require_client_certificate(string_view trusted_pem) noexcept {
    return tls_.require_client_certificate(trusted_pem);
  }
  /** @brief A server only: takes the client that has this key, and gives `dtls_socket::identity` its name, of at most
   * 120 bytes. Any number of them, before the first session. */
  [[nodiscard]] result<void> add_key(string_view identity, span<const std::byte> key) noexcept {
    if (!tls_.state_->server) {
      return reloco::unexpected(error::invalid_state);
    }
    return state_->keys.add(identity, key);
  }

  /** @brief Of a client: a connection to @p host, a name or an address, which the certificate has to be for. */
  [[nodiscard]] RELOCO_NOINLINE result<openssl_dtls_session>
  client_session(string_view host) const noexcept RELOCO_LIFETIMEBOUND {
    return finish(tls_.client_session(host));
  }
  /** @brief Of a client with a key: a connection to the server that has it too. */
  [[nodiscard]] RELOCO_NOINLINE result<openssl_dtls_session> client_session() const noexcept RELOCO_LIFETIMEBOUND {
    if (tls_.state_->server || state_->keys.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto s = tls_.session();
    if (s) {
      RELOCO_UNSAFE("the session is new") { ::SSL_set_connect_state(s->native()); }
    }
    return finish(std::move(s));
  }
  /** @brief Of a server: the next connection. */
  [[nodiscard]] RELOCO_NOINLINE result<openssl_dtls_session> server_session() const noexcept RELOCO_LIFETIMEBOUND {
    return finish(tls_.server_session());
  }

  /** @brief OpenSSL's object, for its other functions, before the first session is made. */
  [[nodiscard]] ::SSL_CTX *native() const noexcept RELOCO_LIFETIMEBOUND { return tls_.native(); }

private:
  openssl_dtls(openssl_tls tls, unique_ptr<detail::openssl_dtls_state> state) noexcept
      : state_(std::move(state)), tls_(std::move(tls)) {}

  [[nodiscard]] static result<openssl_dtls> make(bool server, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    auto tls = openssl_tls::make(server, alloc, true);
    if (!tls) {
      return reloco::unexpected(tls.error());
    }
    auto state = unique_ptr<detail::openssl_dtls_state>::try_allocate(alloc, alloc);
    if (!state) {
      return reloco::unexpected(state.error());
    }
    RELOCO_UNSAFE("the context is new, and the functions are for the sessions of finish()") {
      ::SSL_CTX *const c = tls->native();
      auto &secret = (*state)->secret;
      if (SSL_CTX_set_max_proto_version(c, DTLS1_2_VERSION) != 1 ||
          ::RAND_bytes(reinterpret_cast<unsigned char *>(secret.data()), static_cast<int>(secret.size())) != 1) {
        ::ERR_clear_error();
        return reloco::unexpected(error::unsupported_operation);
      }
      if (server) {
        (void)::SSL_CTX_set_options(c, SSL_OP_COOKIE_EXCHANGE);
        ::SSL_CTX_set_cookie_generate_cb(c, &give_cookie);
        ::SSL_CTX_set_cookie_verify_cb(c, &check_cookie);
        ::SSL_CTX_set_psk_server_callback(c, &find_key);
      }
    }
    return openssl_dtls(std::move(*tls), std::move(*state));
  }
  [[nodiscard]] result<void> only_keys() noexcept {
    RELOCO_UNSAFE("the context is this object's own") {
      if (::SSL_CTX_set_cipher_list(native(), "kECDHEPSK+CHACHA20:kPSK+AESGCM:kPSK+AESCCM:kPSK+CHACHA20") != 1) {
        ::ERR_clear_error();
        return reloco::unexpected(error::unsupported_operation);
      }
    }
    return {};
  }
  [[nodiscard]] RELOCO_NOINLINE result<openssl_dtls_session>
  finish(result<openssl_session> &&s) const noexcept RELOCO_LIFETIMEBOUND {
    if (!s) {
      return reloco::unexpected(s.error());
    }
    if (!tls_.state_->server && !state_->keys.empty()) {
      RELOCO_UNSAFE("the session is new, and the function is for sessions of this") {
        ::SSL_set_psk_client_callback(s->native(), &show_key);
      }
    }
    return openssl_dtls_session(std::move(*s), *state_, tls_.state_->server);
  }

  // OpenSSL calls these during a handshake.

  /** @brief The session that @p ssl belongs to. */
  [[nodiscard]] static openssl_dtls_session &session_of(const ::SSL *ssl RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("the BIO is that of attach(), whose data is the session") {
      return *static_cast<openssl_dtls_session *>(::BIO_get_data(::SSL_get_rbio(ssl)));
    }
  }
  /** @brief The cookie of who is on the wire: as only this server can make it, somebody who has it got it there. */
  [[nodiscard]] static bool make_cookie(const openssl_dtls_session &s, array<unsigned char, 32> &out) noexcept {
    RELOCO_UNSAFE("state and wire outlive the session; the id is read for its size, and out has room for a SHA-256") {
      const auto id = s.wire_->id();
      const auto &secret = s.state_->secret;
      unsigned size = 0;
      return ::HMAC(::EVP_sha256(), secret.data(), static_cast<int>(secret.size()),
                    reinterpret_cast<const unsigned char *>(id.data()), id.size(), out.data(), &size) != nullptr &&
             size == out.size();
    }
  }
  static int give_cookie(::SSL *ssl, unsigned char *cookie, unsigned *size) noexcept {
    array<unsigned char, 32> made{};
    if (!make_cookie(session_of(ssl), made)) {
      return 0;
    }
    RELOCO_UNSAFE("OpenSSL has room for DTLS1_COOKIE_LENGTH bytes, which is more") {
      std::copy_n(made.begin(), made.size(), cookie);
      *size = static_cast<unsigned>(made.size());
    }
    return 1;
  }
  static int check_cookie(::SSL *ssl, const unsigned char *cookie, unsigned size) noexcept {
    array<unsigned char, 32> made{};
    RELOCO_UNSAFE("OpenSSL gives size bytes") {
      const openssl_dtls_session &s = session_of(ssl);
      return size == made.size() && make_cookie(s, made) && ::CRYPTO_memcmp(made.data(), cookie, made.size()) == 0;
    }
  }
  [[nodiscard]] static unsigned give_key(span<const std::byte> key, unsigned char *out, unsigned room) noexcept {
    if (key.size() > room) {
      return 0;
    }
    RELOCO_UNSAFE("OpenSSL has this much room") {
      std::memcpy(out, key.data(), key.size());
      return static_cast<unsigned>(key.size());
    }
  }
  static unsigned find_key(::SSL *ssl, const char *identity, unsigned char *out, unsigned room) noexcept {
    RELOCO_UNSAFE("the identity is null or ends with NUL; state_ outlives the session") {
      const auto key = identity == nullptr ? nullopt : session_of(ssl).state_->keys.find(string_view(identity));
      return key ? give_key(*key, out, room) : 0;
    }
  }
  static unsigned show_key(::SSL *ssl, const char *, char *identity, unsigned identity_room, unsigned char *out,
                           unsigned room) noexcept {
    RELOCO_UNSAFE("state_ outlives the session, and has a key, as finish() saw; OpenSSL has this much room") {
      const auto &keys = session_of(ssl).state_->keys;
      const string &name = keys.first();
      const auto key = keys.find(name.view());
      if (name.size() >= identity_room || !key) {
        return 0;
      }
      std::memcpy(identity, name.data(), name.size() + 1);
      return give_key(*key, out, room);
    }
  }

  unique_ptr<detail::openssl_dtls_state> state_; // destroyed after tls_
  openssl_tls tls_;
};

} // namespace reloco::io

namespace reloco {
template <>
struct RELOCO_UNSAFE("OpenSSL lets a connection be used by one thread after another")
    is_send<io::openssl_dtls_session> : std::true_type {};
template <>
struct RELOCO_UNSAFE("a context counts its references atomically") is_send<io::openssl_dtls> : std::true_type {};
template <>
struct RELOCO_UNSAFE("its const functions only make sessions, which OpenSSL allows on several threads at once")
    is_sync<io::openssl_dtls> : std::true_type {};
} // namespace reloco

#endif // RELOCO_IO_HAS_SOCKETS
