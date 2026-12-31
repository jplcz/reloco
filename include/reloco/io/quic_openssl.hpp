// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file quic_openssl.hpp
 * @brief The handshake of a `quic::connection` (`quic.hpp`) by OpenSSL 3.5 or later. Including this file is the choice
 * of the library; link it yourself, and define `RELOCO_CRYPTO_OPENSSL` or another `RELOCO_CRYPTO_*`, which seals the
 * packets.
 *
 * @code
 * auto context = io::openssl_tls::client();                      // as for TLS: certificates, names, protocols
 * auto ok = context->set_protocols({{"h3"}});
 * auto session = context->client_session("example.org");
 * quic::connection c(quic::side::client, io::openssl_quic(std::move(*session)), memory.rooms(), {}, seed);
 * @endcode
 *
 * Both sides must agree on a protocol (ALPN): `set_protocols`, and look at `tls().session().application_protocol()`.
 */

#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../quic.hpp"
#include "../span.hpp"
#include "tls_openssl.hpp"

#include <openssl/core_dispatch.h>
#include <openssl/opensslv.h>
#include <openssl/ssl.h>

#if OPENSSL_VERSION_NUMBER < 0x30500000L || defined(LIBWOLFSSL_VERSION_HEX) || defined(OPENSSL_IS_BORINGSSL)
#error "io/quic_openssl.hpp needs OpenSSL 3.5 or later: SSL_set_quic_tls_cbs"
#endif

#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::io {

/** @brief The `Tls` of a `quic::connection`. */
class RELOCO_OWNER openssl_quic {
public:
  explicit openssl_quic(openssl_session session) noexcept : session_(std::move(session)) {}

  /** @brief The names that were agreed upon, and why a handshake failed. */
  [[nodiscard]] const openssl_session &session() const noexcept RELOCO_LIFETIMEBOUND { return session_; }

  // The rest is for the connection.

  [[nodiscard]] result<void> begin(quic::handshake_link &link) noexcept {
    RELOCO_UNSAFE("ssl is the session's own; the link and its parameters stay where they are longer than it is used, "
                  "as both are the connection's; the table ends with a zero entry and is constant") {
      ::SSL *const ssl = session_.native();

      const bool good = ::SSL_set_min_proto_version(ssl, TLS1_3_VERSION) == 1 &&
                        ::SSL_set_ciphersuites(ssl, "TLS_AES_128_GCM_SHA256") == 1 &&
                        ::SSL_set_quic_tls_cbs(ssl, table(), std::addressof(link)) == 1 &&
                        ::SSL_set_quic_tls_transport_params(
                            ssl, reinterpret_cast<const unsigned char *>(link.own_parameters().data()),
                            link.own_parameters().size()) == 1;
      ::ERR_clear_error();
      if (!good) {
        return reloco::unexpected(error::unsupported_operation);
      }
      return {};
    }
  }
  [[nodiscard]] result<bool> advance(quic::handshake_link &) noexcept {
    if (!done_) {
      const result<void> r = session_.handshake();
      if (!r) {
        if (r.error() == error::try_again) {
          return false;
        }
        return reloco::unexpected(r.error());
      }
      done_ = true;
    }
    RELOCO_UNSAFE("reads what comes after the handshake, such as tickets, into nothing: there is no data in TLS here") {
      unsigned char none = 0;
      std::size_t n = 0;
      ::ERR_clear_error();
      const int r = ::SSL_read_ex(session_.native(), &none, 1, &n);
      const bool good = r == 1 || ::SSL_get_error(session_.native(), r) == SSL_ERROR_WANT_READ;
      ::ERR_clear_error();
      if (!good) {
        return reloco::unexpected(error::protocol_error);
      }
    }
    return true;
  }

private:
  [[nodiscard]] static const ::OSSL_DISPATCH *table() noexcept {
    RELOCO_UNSAFE("OpenSSL calls each with the arguments that its number stands for") {
      static const ::OSSL_DISPATCH functions[] = {
          {OSSL_FUNC_SSL_QUIC_TLS_CRYPTO_SEND, reinterpret_cast<void (*)(void)>(&send)},
          {OSSL_FUNC_SSL_QUIC_TLS_CRYPTO_RECV_RCD, reinterpret_cast<void (*)(void)>(&receive)},
          {OSSL_FUNC_SSL_QUIC_TLS_CRYPTO_RELEASE_RCD, reinterpret_cast<void (*)(void)>(&release)},
          {OSSL_FUNC_SSL_QUIC_TLS_YIELD_SECRET, reinterpret_cast<void (*)(void)>(&secret)},
          {OSSL_FUNC_SSL_QUIC_TLS_GOT_TRANSPORT_PARAMS, reinterpret_cast<void (*)(void)>(&parameters)},
          {OSSL_FUNC_SSL_QUIC_TLS_ALERT, reinterpret_cast<void (*)(void)>(&alert)},
          {0, nullptr}};
      return functions;
    }
  }
  [[nodiscard]] static quic::handshake_link &link_of(void *arg RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("what begin() gave to OpenSSL") { return *static_cast<quic::handshake_link *>(arg); }
  }
  [[nodiscard]] static span<const std::byte> view(const unsigned char *b RELOCO_LIFETIMEBOUND, std::size_t n) noexcept {
    RELOCO_UNSAFE("OpenSSL gives memory and its size") { return {reinterpret_cast<const std::byte *>(b), n}; }
  }

  static int send(::SSL *, const unsigned char *b, std::size_t n, std::size_t *consumed, void *arg) noexcept {
    RELOCO_UNSAFE("OpenSSL's own variable") { *consumed = link_of(arg).send(view(b, n)); }
    return 1;
  }
  static int receive(::SSL *, const unsigned char **b, std::size_t *n, void *arg) noexcept {
    RELOCO_UNSAFE("OpenSSL's own variables; the bytes stay until it releases them") {
      const span<const std::byte> in = link_of(arg).received();
      *b = reinterpret_cast<const unsigned char *>(in.data());
      *n = in.size();
    }
    return 1;
  }
  static int release(::SSL *, std::size_t n, void *arg) noexcept {
    link_of(arg).release(n);
    return 1;
  }
  static int secret(::SSL *, std::uint32_t level, int writing, const unsigned char *b, std::size_t n,
                    void *arg) noexcept {
    sha256_digest s{};
    if (n != s.size() ||
        (level != OSSL_RECORD_PROTECTION_LEVEL_HANDSHAKE && level != OSSL_RECORD_PROTECTION_LEVEL_APPLICATION)) {
      return 0;
    }
    s.as_span().copy_from(view(b, n));
    link_of(arg).secret(level == OSSL_RECORD_PROTECTION_LEVEL_HANDSHAKE ? quic::level::handshake
                                                                        : quic::level::application,
                        writing != 0, s);
    secure_wipe(s);
    return 1;
  }
  static int parameters(::SSL *, const unsigned char *b, std::size_t n, void *arg) noexcept {
    link_of(arg).peer_parameters(view(b, n));
    return 1;
  }
  static int alert(::SSL *, unsigned char code, void *arg) noexcept {
    link_of(arg).alert(code);
    return 1;
  }

  openssl_session session_;
  bool done_{false};
};

} // namespace reloco::io
