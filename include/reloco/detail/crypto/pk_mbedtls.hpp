// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pk_mbedtls.hpp
 * @brief Mbed TLS 2 and 3 by their own functions (`mbedtls/ecdsa.h`, `mbedtls/ecp.h`), without the PSA API, behind
 * `signature.hpp` and `key_exchange.hpp`. No source of random numbers is needed: the signatures are those of RFC 6979,
 * and what hides the secret from side channels is derived from it. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "pk_kind.hpp"

#include <mbedtls/version.h>
#if MBEDTLS_VERSION_NUMBER >= 0x04000000
#error "Mbed TLS 4 has only the PSA API: define RELOCO_CRYPTO_MBEDTLS instead of RELOCO_CRYPTO_MBEDTLS_DIRECT"
#endif
#include <mbedtls/bignum.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/hmac_drbg.h>
#include <mbedtls/md.h>

#include <cstddef>

namespace reloco::detail {

template <pk_kind Kind> class mbedtls_pk_engine {
#if defined(MBEDTLS_HMAC_DRBG_C) && defined(MBEDTLS_ECP_C)
  static constexpr bool has_basics = true;
#else
  static constexpr bool has_basics = false;
#endif
#if defined(MBEDTLS_ECDSA_C) && defined(MBEDTLS_ECDSA_DETERMINISTIC) && defined(MBEDTLS_ECP_DP_SECP256R1_ENABLED)
  static constexpr bool has_p256 = has_basics;
#else
  static constexpr bool has_p256 = false;
#endif
#if defined(MBEDTLS_ECDSA_C) && defined(MBEDTLS_ECDSA_DETERMINISTIC) && defined(MBEDTLS_ECP_DP_SECP384R1_ENABLED)
  static constexpr bool has_p384 = has_basics;
#else
  static constexpr bool has_p384 = false;
#endif
#if defined(MBEDTLS_ECP_DP_CURVE25519_ENABLED)
  static constexpr bool has_x25519 = has_basics;
#else
  static constexpr bool has_x25519 = false;
#endif

public:
  static constexpr const char *name = "Mbed TLS";
  /** @brief What the library was built with. */
  static constexpr bool verifies = Kind == pk_kind::ecdsa_p256   ? has_p256
                                   : Kind == pk_kind::ecdsa_p384 ? has_p384
                                                                 : Kind == pk_kind::x25519 && has_x25519;
  static constexpr bool signs = verifies;

  mbedtls_pk_engine() noexcept {
    RELOCO_UNSAFE("they are this object's own") {
      ::mbedtls_ecp_group_init(&group_);
      ::mbedtls_ecp_point_init(&point_);
      ::mbedtls_ecp_point_init(&product_);
      ::mbedtls_mpi_init(&secret_);
      ::mbedtls_mpi_init(&r_);
      ::mbedtls_mpi_init(&s_);
      ::mbedtls_hmac_drbg_init(&random_);
    }
  }
  mbedtls_pk_engine(const mbedtls_pk_engine &) = delete;
  mbedtls_pk_engine &operator=(const mbedtls_pk_engine &) = delete;
  ~mbedtls_pk_engine() {
    RELOCO_UNSAFE("initialized by the constructor; wipes the secret") {
      ::mbedtls_hmac_drbg_free(&random_);
      ::mbedtls_mpi_free(&s_);
      ::mbedtls_mpi_free(&r_);
      ::mbedtls_mpi_free(&secret_);
      ::mbedtls_ecp_point_free(&product_);
      ::mbedtls_ecp_point_free(&point_);
      ::mbedtls_ecp_group_free(&group_);
    }
  }

  [[nodiscard]] bool public_key(span<const std::byte> secret, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("initialized objects; out is written for its size") {
      std::size_t size = 0;
      return begin(secret) &&
             ::mbedtls_ecp_mul(&group_, &product_, &secret_, &group_.G, ::mbedtls_hmac_drbg_random, &random_) == 0 &&
             ::mbedtls_ecp_point_write_binary(&group_, &product_, MBEDTLS_ECP_PF_UNCOMPRESSED, &size, writable(out),
                                              out.size()) == 0 &&
             size == out.size();
    }
  }
  [[nodiscard]] bool sign(span<const std::byte> secret, span<const std::byte>, span<const std::byte> message,
                          span<std::byte> out) noexcept {
    RELOCO_UNSAFE("initialized objects; every buffer is used for its size") {
      return begin(secret) &&
             ::mbedtls_ecdsa_sign_det_ext(&group_, &r_, &s_, &secret_, bytes(message), message.size(),
                                          Kind == pk_kind::ecdsa_p384 ? MBEDTLS_MD_SHA384 : MBEDTLS_MD_SHA256,
                                          ::mbedtls_hmac_drbg_random, &random_) == 0 &&
             ::mbedtls_mpi_write_binary(&r_, writable(out.first(half)), half) == 0 &&
             ::mbedtls_mpi_write_binary(&s_, writable(out.subspan(half)), half) == 0;
    }
  }
  [[nodiscard]] bool verify(span<const std::byte> key, span<const std::byte> message,
                            span<const std::byte> signature) noexcept {
    RELOCO_UNSAFE("initialized objects; every buffer is read for its size") {
      return load_group() && ::mbedtls_ecp_point_read_binary(&group_, &point_, bytes(key), key.size()) == 0 &&
             ::mbedtls_ecp_check_pubkey(&group_, &point_) == 0 &&
             ::mbedtls_mpi_read_binary(&r_, bytes(signature.first(half)), half) == 0 &&
             ::mbedtls_mpi_read_binary(&s_, bytes(signature.subspan(half)), half) == 0 &&
             ::mbedtls_ecdsa_verify(&group_, bytes(message), message.size(), &point_, &r_, &s_) == 0;
    }
  }
  [[nodiscard]] bool agree(span<const std::byte> secret, span<const std::byte> key, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("initialized objects; every buffer is used for its size; the library checks the point") {
      return begin(secret) && ::mbedtls_ecp_point_read_binary(&group_, &point_, bytes(key), key.size()) == 0 &&
             ::mbedtls_ecp_mul(&group_, &product_, &secret_, &point_, ::mbedtls_hmac_drbg_random, &random_) == 0 &&
             write_x(out);
    }
  }

private:
  static constexpr std::size_t half = pk_secret_size(Kind); // of a signature

  /** @brief Writes the x of the product, which is all of it for X25519. */
  [[nodiscard]] bool write_x(span<std::byte> out) noexcept {
    array<std::byte, pk_public_size(Kind)> whole{};
    RELOCO_UNSAFE("initialized objects; whole is written for its size") {
      std::size_t size = 0;
      if (::mbedtls_ecp_point_write_binary(&group_, &product_, MBEDTLS_ECP_PF_UNCOMPRESSED, &size,
                                           writable(whole.as_span()), whole.size()) != 0 ||
          size != whole.size()) {
        return false;
      }
    }
    out.copy_from(span<const std::byte>(whole).subspan(is_ecdsa(Kind) ? 1 : 0, half));
    secure_wipe(whole);
    return true;
  }
  [[nodiscard]] bool load_group() noexcept {
    RELOCO_UNSAFE("an initialized group; loading frees what it had") {
      return ::mbedtls_ecp_group_load(&group_, Kind == pk_kind::ecdsa_p256   ? MBEDTLS_ECP_DP_SECP256R1
                                               : Kind == pk_kind::ecdsa_p384 ? MBEDTLS_ECP_DP_SECP384R1
                                                                             : MBEDTLS_ECP_DP_CURVE25519) == 0;
    }
  }
  [[nodiscard]] bool begin(span<const std::byte> secret) noexcept {
    RELOCO_UNSAFE("initialized objects; secret is read for its size, and begins with its lowest byte for X25519") {
      ::mbedtls_hmac_drbg_free(&random_); // seeding does not free what it had
      ::mbedtls_hmac_drbg_init(&random_);
      return load_group() &&
             (is_ecdsa(Kind) ? ::mbedtls_mpi_read_binary : ::mbedtls_mpi_read_binary_le)(&secret_, bytes(secret),
                                                                                         secret.size()) == 0 &&
             ::mbedtls_hmac_drbg_seed_buf(&random_, ::mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), bytes(secret),
                                          secret.size()) == 0;
    }
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }
  [[nodiscard]] static unsigned char *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<unsigned char *>(v.data()); }
  }

  ::mbedtls_ecp_group group_{};
  ::mbedtls_ecp_point point_{};
  ::mbedtls_ecp_point product_{};
  ::mbedtls_mpi secret_{};
  ::mbedtls_mpi r_{};
  ::mbedtls_mpi s_{};
  ::mbedtls_hmac_drbg_context random_{};
};

} // namespace reloco::detail
