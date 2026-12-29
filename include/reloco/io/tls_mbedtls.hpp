// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file tls_mbedtls.hpp
 * @brief TLS for `tls_stream` (`tls.hpp`) by Mbed TLS 3.6 or later. Including this file is the choice of the library;
 * link `mbedtls`, `mbedx509` and its crypto library yourself.
 *
 * @code
 * auto client = io::mbedtls_tls::client(ca_pem);                  // Mbed TLS knows no trusted certificates itself
 * auto server = io::mbedtls_tls::server(chain_pem, key_pem);
 * @endcode
 *
 * It uses the library's PSA functions, unless the library was built without `MBEDTLS_PSA_CRYPTO_C` or the program
 * defines `RELOCO_CRYPTO_MBEDTLS_DIRECT` (`digest.hpp`). Then it needs `MBEDTLS_CTR_DRBG_C` and `MBEDTLS_ENTROPY_C`,
 * and goes no further than TLS 1.2, as the library's TLS 1.3 is built on PSA. Mbed TLS 4, and `MBEDTLS_USE_PSA_CRYPTO`,
 * always mean PSA.
 *
 * A multi-threaded reactor needs `MBEDTLS_THREADING_C`. For any setting not here, use the library's own functions on
 * `native()`.
 */

#include "../allocator.hpp"
#include "../array.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string.hpp"
#include "../string_view.hpp"
#include "../unique_ptr.hpp"
#include "../vector.hpp"
#include "tls.hpp"

#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/version.h>
#include <mbedtls/x509_crt.h>
#if MBEDTLS_VERSION_NUMBER < 0x04000000 && !defined(MBEDTLS_USE_PSA_CRYPTO) &&                                         \
    (defined(RELOCO_CRYPTO_MBEDTLS_DIRECT) || !defined(MBEDTLS_PSA_CRYPTO_C))
#define RELOCO_DETAIL_MBEDTLS_TLS_HAS_PSA 0
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#else
#define RELOCO_DETAIL_MBEDTLS_TLS_HAS_PSA 1
#include <psa/crypto.h>
#endif
#if defined(MBEDTLS_ERROR_C)
#include <mbedtls/error.h>
#endif

#include <cstddef>
#include <utility>

namespace reloco::io {

class mbedtls_tls;
class mbedtls_dtls;
class mbedtls_dtls_session;

/** @brief One side of a connection, for a `tls_stream`. Made by an `mbedtls_tls`. */
class RELOCO_OWNER mbedtls_session {
public:
#if defined(MBEDTLS_THREADING_C)
  static constexpr bool thread_safe = true;
#else
  static constexpr bool thread_safe = false;
#endif

  /** @brief The library's object, for its other functions. Not while an operation runs on the stream. */
  [[nodiscard]] ::mbedtls_ssl_context *native() noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("gives a pointer to it, which only unsafe code can use") { return std::addressof(ssl_->it); }
  }

  // The rest is for tls_stream.

  void attach(tls_wire &wire RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_UNSAFE("the wire outlives the session, as attach() requires") {
      ssl_->wire = std::addressof(wire);
      ::mbedtls_ssl_set_bio(native(), std::addressof(wire), &send, &receive, nullptr);
    }
  }
  [[nodiscard]] result<void> handshake() noexcept {
    RELOCO_UNSAFE("the context is this object's own, set up by mbedtls_tls") {
      const int r = ::mbedtls_ssl_handshake(native());
      if (r == 0) {
        return {};
      }
      return reloco::unexpected(error_of(r));
    }
  }
  [[nodiscard]] result<std::size_t> read(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("the context is this object's own, and out has room for what is asked for") {
      for (;;) {
        const int r = ::mbedtls_ssl_read(native(), reinterpret_cast<unsigned char *>(out.data()), out.size());
        if (r > 0) {
          return static_cast<std::size_t>(r);
        }
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
          return std::size_t{0};
        }
#if defined(MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
        if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
          continue;
        }
#endif
        return reloco::unexpected(error_of(r));
      }
    }
  }
  [[nodiscard]] result<std::size_t> write(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("the context is this object's own, and data is read for its size") {
      const int r = ::mbedtls_ssl_write(native(), reinterpret_cast<const unsigned char *>(data.data()), data.size());
      if (r > 0) {
        return static_cast<std::size_t>(r);
      }
      return reloco::unexpected(error_of(r));
    }
  }
  [[nodiscard]] result<void> close() noexcept {
    RELOCO_UNSAFE("the context is this object's own") {
      const int r = ::mbedtls_ssl_close_notify(native());
      if (r == 0) {
        return {};
      }
      return reloco::unexpected(error_of(r));
    }
  }
  [[nodiscard]] string_view version() const noexcept {
    RELOCO_UNSAFE("the context is this object's own; gives a constant") {
      return string_view(::mbedtls_ssl_get_version(&ssl_->it));
    }
  }
  [[nodiscard]] string_view application_protocol() const noexcept RELOCO_LIFETIMEBOUND {
#if defined(MBEDTLS_SSL_ALPN)
    RELOCO_UNSAFE("gives null or a name of the configuration, which outlives the session") {
      const char *const name = ::mbedtls_ssl_get_alpn_protocol(&ssl_->it);
      return name == nullptr ? string_view() : string_view(name);
    }
#else
    return {};
#endif
  }
  [[nodiscard]] string_view failure() const noexcept RELOCO_LIFETIMEBOUND { return failure_.view(); }

private:
  friend class mbedtls_tls;
  friend class mbedtls_dtls_session;
  /** @brief At an address of its own, which the library may keep. */
  struct context {
    context() noexcept {
      RELOCO_UNSAFE("it is this object's own") { ::mbedtls_ssl_init(&it); }
    }
    context(const context &) = delete;
    context &operator=(const context &) = delete;
    ~context() {
      RELOCO_UNSAFE("it is this object's own") { ::mbedtls_ssl_free(&it); }
    }
    ::mbedtls_ssl_context it{};
    value_ptr<const tls_wire> wire{};
  };
  explicit mbedtls_session(unique_ptr<context> ssl) noexcept : ssl_(std::move(ssl)) {}

  static int send(void *to, const unsigned char *data, std::size_t size) noexcept {
    RELOCO_UNSAFE("the library calls this with attach()'s wire and size bytes") {
      const std::size_t most = size < 0x4000'0000U ? size : 0x4000'0000U;
      const std::size_t n =
          static_cast<tls_wire *>(to)->put(span<const std::byte>(reinterpret_cast<const std::byte *>(data), most));
      return n == 0 ? MBEDTLS_ERR_SSL_WANT_WRITE : static_cast<int>(n);
    }
  }
  static int receive(void *from, unsigned char *out, std::size_t size) noexcept {
    RELOCO_UNSAFE("the library calls this with attach()'s wire and room for size bytes") {
      auto &wire = *static_cast<tls_wire *>(from);
      const std::size_t most = size < 0x4000'0000U ? size : 0x4000'0000U;
      const std::size_t n = wire.take(span<std::byte>(reinterpret_cast<std::byte *>(out), most));
      return n == 0 && !wire.ended() ? MBEDTLS_ERR_SSL_WANT_READ : static_cast<int>(n);
    }
  }

  /** @brief What the call that gave @p r failed with; 0 is the end of the wire. */
  [[nodiscard]] error error_of(int r) noexcept {
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
      return error::try_again;
    }
    RELOCO_UNSAFE("the context is this object's own, the texts fit their buffer and end with NUL, and wire is "
                  "attach()'s") {
      array<char, 160> text{};
      const auto flags = ::mbedtls_ssl_get_verify_result(native());
      const bool distrusted = r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
      if (distrusted) {
#if !defined(MBEDTLS_X509_REMOVE_INFO)
        (void)::mbedtls_x509_crt_verify_info(text.data(), text.size(), "", flags);
#endif
      } else {
#if defined(MBEDTLS_ERROR_C)
        ::mbedtls_strerror(r, text.data(), text.size());
#endif
      }
      static_cast<void>(flags);
      string_view line(text.data());
      if (!line.empty() && line.back() == '\n') {
        line = line.substr(0, line.size() - 1);
      }
      failure_ = tls_text(line);
      if (distrusted) {
        return error::security_violation;
      }
      const bool cut = r == 0 || r == MBEDTLS_ERR_SSL_CONN_EOF || (ssl_->wire && ssl_->wire->ended());
      return cut ? error::connection_reset : error::protocol_error;
    }
  }

  unique_ptr<context> ssl_;
  tls_text failure_{};
};

/** @brief What all connections of a program's client or server have in common: certificates and settings. Set it up
 * first; then any thread may make sessions from it. It must outlive them. */
class RELOCO_OWNER mbedtls_tls {
public:
  using session_type = mbedtls_session;

  /** @brief For a client that trusts only the certificates in @p trusted_pem. */
  [[nodiscard]] static result<mbedtls_tls>
  client(string_view trusted_pem, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(false, alloc);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->trust(trusted_pem));
    }
    return made;
  }
  /** @brief For a server with the certificate that is first in @p chain_pem, followed by those that vouch for it. */
  [[nodiscard]] static result<mbedtls_tls>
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
    RELOCO_UNSAFE("the list is the state's own, and is only added to by the library") {
      RELOCO_RETURN_IF_ERROR(parse(state_->trusted, pem, state_->alloc));
    }
    RELOCO_UNSAFE("the certificates and the configuration are of one state") {
      ::mbedtls_ssl_conf_ca_chain(native(), &state_->trusted, nullptr);
    }
    return {};
  }
  /** @brief The certificate this side shows, and its private key, which is not encrypted. Once. */
  [[nodiscard]] result<void> set_certificate(string_view chain_pem, string_view key_pem) noexcept {
    if (state_->certified) {
      return reloco::unexpected(error::invalid_state);
    }
    state_->certified = true;
    RELOCO_UNSAFE("the list is the state's own, and is only added to by the library") {
      RELOCO_RETURN_IF_ERROR(parse(state_->own, chain_pem, state_->alloc));
    }
    const auto text = terminated(key_pem, state_->alloc);
    if (!text) {
      return reloco::unexpected(text.error());
    }
    RELOCO_UNSAFE("key, certificates and configuration are of one state; the text ends with the NUL that counts") {
      const auto *const bytes = reinterpret_cast<const unsigned char *>(text->data());
#if MBEDTLS_VERSION_NUMBER < 0x04000000
      const int read =
          ::mbedtls_pk_parse_key(&state_->key, bytes, text->size() + 1, nullptr, 0, &random_bytes, state_.get());
      const int pair =
          read != 0 ? read : ::mbedtls_pk_check_pair(&state_->own.pk, &state_->key, &random_bytes, state_.get());
#else
      const int read = ::mbedtls_pk_parse_key(&state_->key, bytes, text->size() + 1, nullptr, 0);
      const int pair = read != 0 ? read : ::mbedtls_pk_check_pair(&state_->own.pk, &state_->key);
#endif
      if (pair != 0 || ::mbedtls_ssl_conf_own_cert(native(), &state_->own, &state_->key) != 0) {
        return reloco::unexpected(error::invalid_argument);
      }
    }
    return {};
  }
  /** @brief A server only: every client has to show a certificate that one of @p trusted_pem vouches for. */
  [[nodiscard]] result<void> require_client_certificate(string_view trusted_pem) noexcept {
    RELOCO_RETURN_IF_ERROR(trust(trusted_pem));
    RELOCO_UNSAFE("the configuration is this object's own") {
      ::mbedtls_ssl_conf_authmode(native(), MBEDTLS_SSL_VERIFY_REQUIRED);
    }
    return {};
  }
#if defined(MBEDTLS_SSL_ALPN)
  /** @brief What to speak over TLS, best first, such as "h2" and "http/1.1" (ALPN); at most 8. A server refuses a
   * client that names only others. Once. */
  [[nodiscard]] result<void> set_protocols(span<const string_view> names) noexcept {
    if (!state_->names.empty()) {
      return reloco::unexpected(error::invalid_state);
    }
    if (names.empty() || names.size() >= state_->protocols.size()) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_RETURN_IF_ERROR(state_->names.try_reserve(names.size()));
    for (const string_view name : names) {
      auto text = terminated(name, state_->alloc);
      if (!text) {
        return reloco::unexpected(text.error());
      }
      RELOCO_RETURN_IF_ERROR(state_->names.try_push_back(std::move(*text)));
    }
    RELOCO_UNSAFE("the list and its texts are of the configuration's state, and do not change any more") {
      for (std::size_t i = 0; i < names.size(); ++i) {
        state_->protocols[i] = state_->names[i].data();
      }
      if (::mbedtls_ssl_conf_alpn_protocols(native(), state_->protocols.data()) != 0) {
        return reloco::unexpected(error::invalid_argument);
      }
    }
    return {};
  }
#endif

  /** @brief Of a client: a connection to @p host, a name or an address, which the certificate has to be for. */
  [[nodiscard]] RELOCO_NOINLINE result<mbedtls_session>
  client_session(string_view host) const noexcept RELOCO_LIFETIMEBOUND {
    if (!host.empty() && host.back() == '.') {
      host = host.substr(0, host.size() - 1); // a certificate has the name without it
    }
    if (state_->server || host.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    const auto name = terminated(host, state_->alloc);
    if (!name) {
      return reloco::unexpected(name.error());
    }
    auto s = session();
    if (s) {
      RELOCO_UNSAFE("the session is new; the name ends with NUL, and is copied") {
        if (::mbedtls_ssl_set_hostname(s->native(), name->data()) != 0) {
          return reloco::unexpected(error::invalid_argument);
        }
      }
    }
    return s;
  }
  /** @brief Of a server: a connection it has accepted. */
  [[nodiscard]] RELOCO_NOINLINE result<mbedtls_session> server_session() const noexcept RELOCO_LIFETIMEBOUND {
    if (!state_->server) {
      return reloco::unexpected(error::invalid_argument);
    }
    return session();
  }

  /** @brief The library's object, for its other functions, before the first session is made. */
  [[nodiscard]] ::mbedtls_ssl_config *native() noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("gives a pointer to it, which only unsafe code can use") { return std::addressof(state_->config); }
  }

private:
  friend class mbedtls_dtls;
  /** @brief At an address of its own: its parts point to each other. */
  struct state {
    explicit state(allocator_ref a RELOCO_LIFETIMEBOUND) noexcept : alloc(a), names(a) {
      RELOCO_UNSAFE("they are this object's own") {
        ::mbedtls_ssl_config_init(&config);
        ::mbedtls_x509_crt_init(&trusted);
        ::mbedtls_x509_crt_init(&own);
        ::mbedtls_pk_init(&key);
#if !RELOCO_DETAIL_MBEDTLS_TLS_HAS_PSA
        ::mbedtls_entropy_init(&entropy);
        ::mbedtls_ctr_drbg_init(&random);
#endif
      }
    }
    state(const state &) = delete;
    state &operator=(const state &) = delete;
    ~state() {
      RELOCO_UNSAFE("they are this object's own") {
        ::mbedtls_ssl_config_free(&config);
        ::mbedtls_x509_crt_free(&trusted);
        ::mbedtls_x509_crt_free(&own);
        ::mbedtls_pk_free(&key);
#if !RELOCO_DETAIL_MBEDTLS_TLS_HAS_PSA
        ::mbedtls_ctr_drbg_free(&random);
        ::mbedtls_entropy_free(&entropy);
#endif
      }
    }
    /** @brief Makes the library ready for use. */
    [[nodiscard]] bool begin() noexcept {
#if RELOCO_DETAIL_MBEDTLS_TLS_HAS_PSA
      RELOCO_UNSAFE("may be called again") { return ::psa_crypto_init() == PSA_SUCCESS; }
#else
      RELOCO_UNSAFE("they are this object's own, which does not move") {
        return ::mbedtls_ctr_drbg_seed(&random, &::mbedtls_entropy_func, &entropy, nullptr, 0) == 0;
      }
#endif
    }
    ::mbedtls_ssl_config config{};
    ::mbedtls_x509_crt trusted{};
    ::mbedtls_x509_crt own{};
    ::mbedtls_pk_context key{};
#if !RELOCO_DETAIL_MBEDTLS_TLS_HAS_PSA
    ::mbedtls_entropy_context entropy{};
    ::mbedtls_ctr_drbg_context random{};
#endif
    allocator_ref alloc;
    vector<string> names;
    array<const char *, 9> protocols{}; // null after the last one
    bool server{false};
    bool certified{false};
  };

  explicit mbedtls_tls(unique_ptr<state> s) noexcept : state_(std::move(s)) {}

  [[nodiscard]] static result<mbedtls_tls> make(bool server, allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                bool datagrams = false) noexcept {
    auto s = unique_ptr<state>::try_allocate(alloc, alloc);
    if (!s) {
      return reloco::unexpected(s.error());
    }
    (*s)->server = server;
    RELOCO_UNSAFE("the configuration is the state's own") {
      ::mbedtls_ssl_config *const c = &(*s)->config;
      if (!(*s)->begin() ||
          ::mbedtls_ssl_config_defaults(c, server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT,
                                        datagrams ? MBEDTLS_SSL_TRANSPORT_DATAGRAM : MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        return reloco::unexpected(error::allocation_failed);
      }
#if MBEDTLS_VERSION_NUMBER < 0x04000000
      ::mbedtls_ssl_conf_rng(c, &random_bytes, s->get());
#endif
      ::mbedtls_ssl_conf_min_tls_version(c, MBEDTLS_SSL_VERSION_TLS1_2);
      if (datagrams || !RELOCO_DETAIL_MBEDTLS_TLS_HAS_PSA) {
        ::mbedtls_ssl_conf_max_tls_version(c, MBEDTLS_SSL_VERSION_TLS1_2);
      }
      ::mbedtls_ssl_conf_authmode(c, server ? MBEDTLS_SSL_VERIFY_NONE : MBEDTLS_SSL_VERIFY_REQUIRED);
    }
    return mbedtls_tls(std::move(*s));
  }

#if MBEDTLS_VERSION_NUMBER < 0x04000000 // later versions do this themselves
  /** @brief @p of is the `state`, which outlives all that asks for random bytes. */
  static int random_bytes([[maybe_unused]] void *of, unsigned char *out, std::size_t size) noexcept {
#if RELOCO_DETAIL_MBEDTLS_TLS_HAS_PSA
    RELOCO_UNSAFE("the library calls this with room for size bytes") {
      return ::psa_generate_random(out, size) == PSA_SUCCESS ? 0 : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
#else
    RELOCO_UNSAFE("the library calls this with the state and room for size bytes, and locks the generator itself") {
      return ::mbedtls_ctr_drbg_random(&static_cast<state *>(of)->random, out, size);
    }
#endif
  }
#endif

  [[nodiscard]] RELOCO_NOINLINE result<mbedtls_session> session() const noexcept RELOCO_LIFETIMEBOUND {
    auto ssl = unique_ptr<mbedtls_session::context>::try_allocate(state_->alloc);
    if (!ssl) {
      return reloco::unexpected(ssl.error());
    }
    RELOCO_UNSAFE("the session borrows the configuration, which does not change any more") {
      if (::mbedtls_ssl_setup(&(*ssl)->it, &state_->config) != 0) {
        return reloco::unexpected(error::allocation_failed);
      }
    }
    return mbedtls_session(std::move(*ssl));
  }
  /** @brief A copy that ends with NUL, and has none before. */
  [[nodiscard]] static result<string> terminated(string_view text, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    if (text.contains('\0')) {
      return reloco::unexpected(error::invalid_argument);
    }
    return string::try_allocate(alloc, text);
  }
  [[nodiscard]] static result<void> parse(::mbedtls_x509_crt &into, string_view pem, allocator_ref alloc) noexcept {
    const auto text = terminated(pem, alloc);
    if (!text) {
      return reloco::unexpected(text.error());
    }
    RELOCO_UNSAFE("the text ends with the NUL that counts, and is copied") {
      if (::mbedtls_x509_crt_parse(&into, reinterpret_cast<const unsigned char *>(text->data()), text->size() + 1) !=
          0) {
        return reloco::unexpected(error::invalid_argument);
      }
    }
    return {};
  }

  unique_ptr<state> state_;
};

} // namespace reloco::io

namespace reloco {
template <>
struct RELOCO_UNSAFE("a connection may be used by one thread after another")
    is_send<io::mbedtls_session> : std::bool_constant<io::mbedtls_session::thread_safe> {};
template <>
struct RELOCO_UNSAFE("with threads, the library locks what sessions share")
    is_send<io::mbedtls_tls> : std::bool_constant<io::mbedtls_session::thread_safe> {};
template <>
struct RELOCO_UNSAFE("its const functions only make sessions; with threads, the library locks what they share")
    is_sync<io::mbedtls_tls> : std::bool_constant<io::mbedtls_session::thread_safe> {};
} // namespace reloco
