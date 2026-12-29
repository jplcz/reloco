// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file tls_openssl.hpp
 * @brief TLS for `tls_stream` (`tls.hpp`) by OpenSSL 1.1.1 or later, or by wolfSSL through its OpenSSL functions.
 * Including this file is the choice of the library; link it yourself.
 *
 * @code
 * auto client = io::openssl_tls::client();                        // the system's trusted certificates
 * auto internal = io::openssl_tls::client(ca_pem);                // only these
 * auto server = io::openssl_tls::server(chain_pem, key_pem);
 * @endcode
 *
 * For wolfSSL, built with `--enable-opensslextra`, include `<wolfssl/options.h>` first, and give the compiler its
 * `wolfssl` directory too, where its `openssl/ssl.h` is.
 *
 * It allows TLS 1.2 and later and always checks the server's certificate and name. For any other setting, use OpenSSL's
 * own functions on `native()`.
 */

#include "../allocator.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../net/address.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string.hpp"
#include "../string_view.hpp"
#include "../unique_ptr.hpp"
#include "../value_ptr.hpp"
#include "../vector.hpp"
#include "tls.hpp"

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <climits>
#include <cstddef>
#include <cstring>
#include <utility>

namespace reloco::io {

class openssl_tls;
class openssl_dtls;
class openssl_dtls_session;

namespace detail {

/** @brief The functions through which OpenSSL reads and writes a `tls_wire`. */
struct openssl_wire {
  static ::BIO *make(tls_wire &wire) noexcept {
    RELOCO_UNSAFE("the BIO is given back whole, or not at all; the wire outlives it, as attach() requires") {
      ::BIO *const bio = method() != nullptr ? ::BIO_new(method()) : nullptr;
      if (bio != nullptr) {
        ::BIO_set_data(bio, std::addressof(wire));
        ::BIO_set_init(bio, 1);
      }
      return bio;
    }
  }

private:
  static const ::BIO_METHOD *method() noexcept {
    RELOCO_UNSAFE("made once, by the first caller, and never changed") {
      static const ::BIO_METHOD *const made = make_method();
      return made;
    }
  }
  static ::BIO_METHOD *make_method() noexcept {
    RELOCO_UNSAFE("the method is kept until the program ends") {
#if defined(LIBWOLFSSL_VERSION_HEX)
      ::BIO_METHOD *const m = ::BIO_meth_new(0x4ff, "reloco"); // it gives no numbers, and wants any
#else
      ::BIO_METHOD *const m = ::BIO_meth_new(::BIO_get_new_index() | BIO_TYPE_SOURCE_SINK, "reloco");
#endif
      if (m != nullptr) {
        (void)::BIO_meth_set_read(m, &read);
        (void)::BIO_meth_set_write(m, &write);
        (void)::BIO_meth_set_ctrl(m, &control);
      }
      return m;
    }
  }
  static int read(::BIO *bio, char *out, int size) noexcept {
    RELOCO_UNSAFE("OpenSSL calls this with a BIO of make() and room for size bytes") {
      auto &wire = *static_cast<tls_wire *>(::BIO_get_data(bio));
      ::BIO_clear_retry_flags(bio);
      if (out == nullptr || size <= 0) {
        return 0;
      }
      const std::size_t n =
          wire.take(span<std::byte>(reinterpret_cast<std::byte *>(out), static_cast<std::size_t>(size)));
      if (n == 0 && !wire.ended()) {
        ::BIO_set_retry_read(bio);
        return -1;
      }
      return static_cast<int>(n);
    }
  }
  static int write(::BIO *bio, const char *data, int size) noexcept {
    RELOCO_UNSAFE("OpenSSL calls this with a BIO of make() and size bytes") {
      auto &wire = *static_cast<tls_wire *>(::BIO_get_data(bio));
      ::BIO_clear_retry_flags(bio);
      if (data == nullptr || size <= 0) {
        return 0;
      }
      const std::size_t n =
          wire.put(span<const std::byte>(reinterpret_cast<const std::byte *>(data), static_cast<std::size_t>(size)));
      if (n == 0) {
        ::BIO_set_retry_write(bio);
        return -1;
      }
      return static_cast<int>(n);
    }
  }
  static long control(::BIO *bio, int command, long, void *) noexcept {
    RELOCO_UNSAFE("OpenSSL calls this with a BIO of make()") {
      if (command == BIO_CTRL_EOF) {
        return static_cast<const tls_wire *>(::BIO_get_data(bio))->ended() ? 1 : 0;
      }
      return command == BIO_CTRL_FLUSH ? 1 : 0;
    }
  }
};

} // namespace detail

/** @brief One side of a connection, for a `tls_stream`. Made by an `openssl_tls`. */
class RELOCO_OWNER openssl_session {
public:
  static constexpr bool thread_safe = true;

  openssl_session(openssl_session &&other) noexcept
      : ssl_(std::exchange(other.ssl_, nullptr)), wire_(other.wire_), failure_(other.failure_) {}
  openssl_session &operator=(openssl_session &&) = delete;
  openssl_session(const openssl_session &) = delete;
  openssl_session &operator=(const openssl_session &) = delete;
  ~openssl_session() {
    RELOCO_UNSAFE("ssl_ is null or this object's own") { ::SSL_free(ssl_); }
  }

  /** @brief OpenSSL's object, for its other functions. Not while an operation runs on the stream. */
  [[nodiscard]] ::SSL *native() const noexcept RELOCO_LIFETIMEBOUND { return ssl_; }

  // The rest is for tls_stream.

  void attach(tls_wire &wire RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_UNSAFE("ssl_ is this object's own, and frees the BIO it is given; without one it fails in its handshake") {
      wire_ = std::addressof(wire);
      ::BIO *const bio = detail::openssl_wire::make(wire);
      ::SSL_set_bio(ssl_, bio, bio); // one reference for both
    }
  }
  [[nodiscard]] result<void> handshake() noexcept {
    RELOCO_UNSAFE("ssl_ is this object's own, with its BIO attached") {
      ::ERR_clear_error();
      const int r = ::SSL_do_handshake(ssl_);
      if (r == 1) {
        return {};
      }
      return reloco::unexpected(error_of(r));
    }
  }
  [[nodiscard]] result<std::size_t> read(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("ssl_ is this object's own, and out has room for what is asked for") {
      ::ERR_clear_error();
      std::size_t n = 0;
      const int r = ::SSL_read(ssl_, out.data(), clamp(out.size()));
      if (r > 0) {
        n = static_cast<std::size_t>(r);
      } else if (::SSL_get_error(ssl_, r) != SSL_ERROR_ZERO_RETURN) {
        return reloco::unexpected(error_of(r));
      }
      return n;
    }
  }
  [[nodiscard]] result<std::size_t> write(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("ssl_ is this object's own, and data is read for its size") {
      ::ERR_clear_error();
      const int r = ::SSL_write(ssl_, data.data(), clamp(data.size()));
      if (r > 0) {
        return static_cast<std::size_t>(r);
      }
      return reloco::unexpected(error_of(r));
    }
  }
  [[nodiscard]] result<void> close() noexcept {
    RELOCO_UNSAFE("ssl_ is this object's own") {
      ::ERR_clear_error();
      const int r = ::SSL_shutdown(ssl_);
      if (r >= 0) { // 0: the other side has not said it yet
        return {};
      }
      return reloco::unexpected(error_of(r));
    }
  }
  [[nodiscard]] string_view version() const noexcept {
    RELOCO_UNSAFE("ssl_ is this object's own; gives a constant") { return string_view(::SSL_get_version(ssl_)); }
  }
  [[nodiscard]] string_view application_protocol() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("gives memory of ssl_ and its size") {
      const unsigned char *name = nullptr;
      unsigned size = 0;
      ::SSL_get0_alpn_selected(ssl_, &name, &size);
      return name == nullptr ? string_view() : string_view(reinterpret_cast<const char *>(name), size);
    }
  }
  [[nodiscard]] string_view failure() const noexcept RELOCO_LIFETIMEBOUND { return failure_.view(); }

private:
  friend class openssl_tls;
  friend class openssl_dtls_session;
  explicit openssl_session(::SSL *ssl RELOCO_LIFETIMEBOUND) noexcept : ssl_(ssl) {}

  [[nodiscard]] static int clamp(std::size_t n) noexcept {
    return n > static_cast<std::size_t>(INT_MAX) ? INT_MAX : static_cast<int>(n);
  }
  /** @brief What the call that gave @p r failed with. */
  [[nodiscard]] error error_of(int r) noexcept {
    RELOCO_UNSAFE("ssl_ is this object's own, and its last call was on this thread; the texts are constants") {
      const int why = ::SSL_get_error(ssl_, r);
      if (why == SSL_ERROR_WANT_READ || why == SSL_ERROR_WANT_WRITE) {
        return error::try_again;
      }
      const auto code = ::ERR_peek_last_error();
      const char *text = ::ERR_reason_error_string(code);
      const long verified = ::SSL_get_verify_result(ssl_);
#if defined(LIBWOLFSSL_VERSION_HEX) // it has reasons of its own
      const bool distrusted = verified != X509_V_OK || why == DOMAIN_NAME_MISMATCH || why == IPADDR_MISMATCH;
#else
      const bool distrusted = verified != X509_V_OK && ERR_GET_REASON(code) == SSL_R_CERTIFICATE_VERIFY_FAILED;
#endif
      if (distrusted && verified != X509_V_OK) {
        text = ::X509_verify_cert_error_string(verified);
      }
      const bool cut = wire_ && wire_->ended();
      ::ERR_clear_error();
      if (text != nullptr) {
        failure_ = tls_text(string_view(text));
      }
      return distrusted ? error::security_violation : cut ? error::connection_reset : error::protocol_error;
    }
  }

  ::SSL *ssl_;
  value_ptr<const tls_wire> wire_{};
  tls_text failure_{};
};

/** @brief What all connections of a program's client or server have in common: certificates and settings. Set it up
 * first; then any thread may make sessions from it. It must outlive them. */
class RELOCO_OWNER openssl_tls {
public:
  using session_type = openssl_session;

  /** @brief For a client that trusts the certificates OpenSSL finds on the system. */
  [[nodiscard]] static result<openssl_tls>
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
  [[nodiscard]] static result<openssl_tls>
  client(string_view trusted_pem, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(false, alloc);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->trust(trusted_pem));
    }
    return made;
  }
  /** @brief For a client that trusts no certificate yet: use `trust`, or a check of your own on `native()`. */
  [[nodiscard]] static result<openssl_tls>
  client_without_trust(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    return make(false, alloc);
  }
  /** @brief For a server with the certificate that is first in @p chain_pem, followed by those that vouch for it. */
  [[nodiscard]] static result<openssl_tls>
  server(string_view chain_pem, string_view key_pem,
         allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(true, alloc);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->set_certificate(chain_pem, key_pem));
    }
    return made;
  }

  /** @brief Also trusts the certificates in @p pem. */
  [[nodiscard]] result<void> trust(string_view pem) noexcept {
    RELOCO_UNSAFE("the store is the context's, and keeps its own reference to what is added") {
      const pem_reader in(pem);
      std::size_t count = 0;
      for (;;) {
        ::X509 *const cert = in.bio != nullptr ? ::PEM_read_bio_X509(in.bio, nullptr, &no_password, nullptr) : nullptr;
        if (cert == nullptr) {
          break;
        }
        // A macro in wolfSSL. Reads the extensions here, not in the first handshakes.
        (void)X509_check_purpose(cert, -1, 0);
        const int added = ::X509_STORE_add_cert(::SSL_CTX_get_cert_store(native()), cert);
        ::X509_free(cert);
        if (added != 1) {
          return fail();
        }
        ++count;
      }
      return count != 0 && at_end() ? result<void>() : fail();
    }
  }
  /** @brief The certificate this side shows, and its private key, which is not encrypted. */
  [[nodiscard]] result<void> set_certificate(string_view chain_pem, string_view key_pem) noexcept {
    RELOCO_UNSAFE("the context keeps its own references, except to the chain's certificates, which it takes over") {
      const pem_reader chain(chain_pem);
      const pem_reader key_in(key_pem);
      if (chain.bio == nullptr || key_in.bio == nullptr) {
        return fail();
      }
      ::X509 *const own = ::PEM_read_bio_X509(chain.bio, nullptr, &no_password, nullptr);
      ::EVP_PKEY *const key = ::PEM_read_bio_PrivateKey(key_in.bio, nullptr, &no_password, nullptr);
      const bool set = own != nullptr && key != nullptr && ::SSL_CTX_use_certificate(native(), own) == 1 &&
                       ::SSL_CTX_use_PrivateKey(native(), key) == 1 && ::SSL_CTX_check_private_key(native()) == 1;
      ::X509_free(own);
      ::EVP_PKEY_free(key);
      if (!set) {
        return fail();
      }
      (void)SSL_CTX_clear_chain_certs(native());
      for (;;) {
        ::X509 *const next = ::PEM_read_bio_X509(chain.bio, nullptr, &no_password, nullptr);
        if (next == nullptr) {
          return at_end() ? result<void>() : fail();
        }
        if (SSL_CTX_add0_chain_cert(native(), next) != 1) {
          ::X509_free(next);
          return fail();
        }
      }
    }
  }
  /** @brief A server only: every client has to show a certificate that one of @p trusted_pem vouches for. */
  [[nodiscard]] result<void> require_client_certificate(string_view trusted_pem) noexcept {
    RELOCO_RETURN_IF_ERROR(trust(trusted_pem));
    RELOCO_UNSAFE("the context is this object's own") {
      ::SSL_CTX_set_verify(native(), SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
    }
    return {};
  }
  /** @brief What to speak over TLS, best first, such as "h2" and "http/1.1" (ALPN). A server refuses a client that
   * names only others. */
  [[nodiscard]] result<void> set_protocols(span<const string_view> names) noexcept {
    vector<unsigned char> list(state_->protocols.get_allocator());
    for (const string_view name : names) {
      if (name.empty() || name.size() > 255) {
        return reloco::unexpected(error::invalid_argument);
      }
      RELOCO_RETURN_IF_ERROR(list.try_push_back(static_cast<unsigned char>(name.size())));
      for (const char c : name) {
        RELOCO_RETURN_IF_ERROR(list.try_push_back(static_cast<unsigned char>(c)));
      }
    }
    state_->protocols = std::move(list);
    RELOCO_UNSAFE("the list is copied, or, for a server, read from state_, which outlives the context's sessions") {
      const vector<unsigned char> &kept = state_->protocols;
      if (state_->server) {
        ::SSL_CTX_set_alpn_select_cb(native(), &choose, state_.get());
      } else if (::SSL_CTX_set_alpn_protos(native(), kept.data(), static_cast<unsigned>(kept.size())) != 0) {
        return fail();
      }
    }
    return {};
  }

  /** @brief Of a client: a connection to @p host, a name or an address, which the certificate has to be for. */
  [[nodiscard]] RELOCO_NOINLINE result<openssl_session>
  client_session(string_view host) const noexcept RELOCO_LIFETIMEBOUND {
    if (state_->server || host.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (host.back() == '.') {
      host = host.substr(0, host.size() - 1); // a certificate has the name without it
    }
    auto name = string::try_allocate(state_->protocols.get_allocator(), host);
    if (!name) {
      return reloco::unexpected(name.error());
    }
    if (name->view().contains('\0') || host.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto s = session();
    if (!s) {
      return s;
    }
    RELOCO_UNSAFE("the session is new; the name ends with NUL, and is copied") {
      const bool address = net::ipv4_address::parse(host).has_value() || net::ipv6_address::parse(host).has_value();
      const bool set = address ? ::X509_VERIFY_PARAM_set1_ip_asc(::SSL_get0_param(s->ssl_), name->data()) == 1
                               : ::X509_VERIFY_PARAM_set1_host(::SSL_get0_param(s->ssl_), name->data(), 0) == 1 &&
                                     name_server(s->ssl_, name->data());
      ::SSL_set_connect_state(s->ssl_);
      if (!set) {
        ::ERR_clear_error();
        return reloco::unexpected(error::invalid_argument);
      }
    }
    return s;
  }
  /** @brief Of a server: a connection it has accepted. */
  [[nodiscard]] RELOCO_NOINLINE result<openssl_session> server_session() const noexcept RELOCO_LIFETIMEBOUND {
    if (!state_->server) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto s = session();
    if (s) {
      RELOCO_UNSAFE("the session is new") { ::SSL_set_accept_state(s->ssl_); }
    }
    return s;
  }

  /** @brief OpenSSL's object, for its other functions, before the first session is made. */
  [[nodiscard]] ::SSL_CTX *native() const noexcept RELOCO_LIFETIMEBOUND { return state_->context; }

private:
  friend class openssl_dtls;
  /** @brief At an address of its own, which OpenSSL keeps. */
  struct state {
    explicit state(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : protocols(alloc) {}
    state(const state &) = delete;
    state &operator=(const state &) = delete;
    ~state() {
      RELOCO_UNSAFE("null or this object's own") { ::SSL_CTX_free(context); }
    }
    ::SSL_CTX *context{nullptr};
    vector<unsigned char> protocols; // each with its length before it
    bool server{false};
  };
  struct pem_reader {
    explicit pem_reader(string_view pem RELOCO_LIFETIMEBOUND) noexcept {
      RELOCO_UNSAFE("the BIO reads pem, which outlives this reader") {
        ::ERR_clear_error();
        bio = pem.size() > static_cast<std::size_t>(INT_MAX)
                  ? nullptr
                  : ::BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
      }
    }
    pem_reader(const pem_reader &) = delete;
    pem_reader &operator=(const pem_reader &) = delete;
    ~pem_reader() {
      RELOCO_UNSAFE("null or this object's own") { (void)::BIO_free(bio); }
    }
    ::BIO *bio{nullptr};
  };

  explicit openssl_tls(unique_ptr<state> s) noexcept : state_(std::move(s)) {}

  [[nodiscard]] static result<openssl_tls> make(bool server, allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                bool datagrams = false) noexcept {
    auto s = unique_ptr<state>::try_allocate(alloc, alloc);
    if (!s) {
      return reloco::unexpected(s.error());
    }
    RELOCO_UNSAFE("the context is new, and owned by the state at once") {
      ::ERR_clear_error();
      ::SSL_CTX *const c = ::SSL_CTX_new(datagrams ? (server ? ::DTLS_server_method() : ::DTLS_client_method())
                                                   : (server ? ::TLS_server_method() : ::TLS_client_method()));
      (*s)->context = c;
      (*s)->server = server;
      static constexpr unsigned char id[] = {'r', 'e', 'l', 'o', 'c', 'o'};
      if (c == nullptr || SSL_CTX_set_min_proto_version(c, datagrams ? DTLS1_2_VERSION : TLS1_2_VERSION) != 1 ||
          ::SSL_CTX_set_session_id_context(c, id, sizeof id) != 1) {
        ::ERR_clear_error();
        return reloco::unexpected(error::allocation_failed);
      }
      (void)SSL_CTX_set_mode(c, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER |
                                    SSL_MODE_RELEASE_BUFFERS);
#if defined(SSL_OP_NO_RENEGOTIATION)
      (void)::SSL_CTX_set_options(c, SSL_OP_NO_RENEGOTIATION);
#endif
      ::SSL_CTX_set_verify(c, server ? SSL_VERIFY_NONE : SSL_VERIFY_PEER, nullptr);
    }
    return openssl_tls(std::move(*s));
  }

  [[nodiscard]] RELOCO_NOINLINE result<openssl_session> session() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the new object is owned by the session at once") {
      ::SSL *const ssl = ::SSL_new(state_->context);
      if (ssl == nullptr) {
        ::ERR_clear_error();
        return reloco::unexpected(error::allocation_failed);
      }
      return openssl_session(ssl);
    }
  }
  /** @brief Sends @p name with the handshake (SNI). */
  [[nodiscard]] static bool name_server(::SSL *ssl, char *name) noexcept {
#if defined(SSL_CTRL_SET_TLSEXT_HOSTNAME) // the macro SSL_set_tlsext_host_name has old casts
    RELOCO_UNSAFE("copies the name, which ends with NUL") {
      return ::SSL_ctrl(ssl, SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name, name) == 1;
    }
#else
    RELOCO_UNSAFE("copies the name, which ends with NUL") { return ::SSL_set_tlsext_host_name(ssl, name) == 1; }
#endif
  }
  /** @brief Whether reading PEM stopped because there was no more of it. */
  [[nodiscard]] static bool at_end() noexcept {
    RELOCO_UNSAFE("reads this thread's errors") {
      const auto code = ::ERR_peek_last_error();
      const bool end = ERR_GET_LIB(code) == ERR_LIB_PEM && ERR_GET_REASON(code) == PEM_R_NO_START_LINE;
      ::ERR_clear_error();
      return end;
    }
  }
  [[nodiscard]] static result<void> fail() noexcept {
    RELOCO_UNSAFE("clears this thread's errors") { ::ERR_clear_error(); }
    return reloco::unexpected(error::invalid_argument);
  }
  /** @brief OpenSSL would otherwise ask for one on the terminal. */
  static int no_password(char *, int, int, void *) noexcept { return -1; }

  static int choose(::SSL *, const unsigned char **out, unsigned char *out_size, const unsigned char *offered,
                    unsigned size, void *of) noexcept {
    RELOCO_UNSAFE("of is the state set_protocols() gave, and offered has size bytes; what is chosen is in either, both "
                  "of which OpenSSL lets us point to") {
      const vector<unsigned char> &ours = static_cast<const state *>(of)->protocols;
      unsigned char *chosen = nullptr;
      if (::SSL_select_next_proto(&chosen, out_size, ours.data(), static_cast<unsigned>(ours.size()), offered, size) !=
          OPENSSL_NPN_NEGOTIATED) {
        return SSL_TLSEXT_ERR_ALERT_FATAL;
      }
      *out = chosen;
      return SSL_TLSEXT_ERR_OK;
    }
  }

  unique_ptr<state> state_;
};

} // namespace reloco::io

namespace reloco {
template <>
struct RELOCO_UNSAFE("OpenSSL lets a connection be used by one thread after another")
    is_send<io::openssl_session> : std::true_type {};
template <>
struct RELOCO_UNSAFE("a context counts its references atomically") is_send<io::openssl_tls> : std::true_type {};
template <>
struct RELOCO_UNSAFE("its const functions only make sessions, which OpenSSL allows on several threads at once")
    is_sync<io::openssl_tls> : std::true_type {};
} // namespace reloco
