// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rsa_mbedtls.hpp
 * @brief The RSA functions of Mbed TLS 2 and 3, without PSA, behind `rsa.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "rsa_kind.hpp"

#include <mbedtls/md.h>
#include <mbedtls/rsa.h>
#include <mbedtls/version.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

#if defined(MBEDTLS_RSA_C) && defined(MBEDTLS_PKCS1_V15) && defined(MBEDTLS_PKCS1_V21)
inline constexpr bool mbedtls_has_rsa = true;
#else
inline constexpr bool mbedtls_has_rsa = false; // it was built without
#endif

class mbedtls_rsa_engine {
public:
  static constexpr const char *name = "Mbed TLS";
  static constexpr bool verifies = mbedtls_has_rsa;

  mbedtls_rsa_engine() noexcept = default;
  mbedtls_rsa_engine(const mbedtls_rsa_engine &) = delete;
  mbedtls_rsa_engine &operator=(const mbedtls_rsa_engine &) = delete;
  ~mbedtls_rsa_engine() { drop(); }

  [[nodiscard]] bool verify(const rsa_question &q) noexcept {
    drop();
#if defined(MBEDTLS_RSA_C) && defined(MBEDTLS_PKCS1_V15) && defined(MBEDTLS_PKCS1_V21)
    const bool pss = q.padding == rsa_padding::pss;
    const ::mbedtls_md_type_t hash =
        hash_choice(q.hash, MBEDTLS_MD_SHA1, MBEDTLS_MD_SHA256, MBEDTLS_MD_SHA384, MBEDTLS_MD_SHA512);
    const auto size = static_cast<unsigned>(q.digest.size());
    RELOCO_UNSAFE("every buffer is read for its size; the signature is as long as the key; the key is freed by drop") {
#if MBEDTLS_VERSION_NUMBER >= 0x03000000
      ::mbedtls_rsa_init(&key_);
      made_ = true;
      if (::mbedtls_rsa_set_padding(&key_, pss ? MBEDTLS_RSA_PKCS_V21 : MBEDTLS_RSA_PKCS_V15,
                                    pss ? hash : MBEDTLS_MD_NONE) != 0) {
        return false;
      }
#else
      ::mbedtls_rsa_init(&key_, pss ? MBEDTLS_RSA_PKCS_V21 : MBEDTLS_RSA_PKCS_V15, pss ? hash : MBEDTLS_MD_NONE);
      made_ = true;
#endif
      if (::mbedtls_rsa_import_raw(&key_, bytes(q.modulus), q.modulus.size(), nullptr, 0, nullptr, 0, nullptr, 0,
                                   bytes(q.exponent), q.exponent.size()) != 0 ||
          ::mbedtls_rsa_complete(&key_) != 0 || ::mbedtls_rsa_check_pubkey(&key_) != 0 ||
          ::mbedtls_rsa_get_len(&key_) != q.signature.size()) {
        return false;
      }
#if MBEDTLS_VERSION_NUMBER >= 0x03000000
      return (pss ? ::mbedtls_rsa_rsassa_pss_verify_ext(&key_, hash, size, bytes(q.digest), hash,
                                                        static_cast<int>(size), bytes(q.signature))
                  : ::mbedtls_rsa_rsassa_pkcs1_v15_verify(&key_, hash, size, bytes(q.digest), bytes(q.signature))) == 0;
#else
      return (pss ? ::mbedtls_rsa_rsassa_pss_verify_ext(&key_, nullptr, nullptr, MBEDTLS_RSA_PUBLIC, hash, size,
                                                        bytes(q.digest), hash, static_cast<int>(size),
                                                        bytes(q.signature))
                  : ::mbedtls_rsa_rsassa_pkcs1_v15_verify(&key_, nullptr, nullptr, MBEDTLS_RSA_PUBLIC, hash, size,
                                                          bytes(q.digest), bytes(q.signature))) == 0;
#endif
    }
#else
    (void)q;
    return false;
#endif
  }

private:
  void drop() noexcept {
    if (made_) {
      RELOCO_UNSAFE("it was initialized, and is freed once") { ::mbedtls_rsa_free(&key_); }
      made_ = false;
    }
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }

  ::mbedtls_rsa_context key_{};
  bool made_{false};
};

} // namespace reloco::detail
