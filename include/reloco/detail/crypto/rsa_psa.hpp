// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rsa_psa.hpp
 * @brief Mbed TLS 3 or later, and anything else with the PSA Crypto API, behind `rsa.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "rsa_kind.hpp"

#include <psa/crypto.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class psa_rsa_engine {
public:
  static constexpr const char *name = "Mbed TLS";
  static constexpr bool verifies = true;

  psa_rsa_engine() noexcept = default;
  psa_rsa_engine(const psa_rsa_engine &) = delete;
  psa_rsa_engine &operator=(const psa_rsa_engine &) = delete;
  ~psa_rsa_engine() { drop(); }

  [[nodiscard]] bool verify(const rsa_question &q) noexcept {
    drop();
    der_.set(q.modulus, q.exponent);
    const ::psa_algorithm_t hash =
        hash_choice<::psa_algorithm_t>(q.hash, PSA_ALG_SHA_1, PSA_ALG_SHA_256, PSA_ALG_SHA_384, PSA_ALG_SHA_512);
    const ::psa_algorithm_t algorithm =
        q.padding == rsa_padding::pss ? PSA_ALG_RSA_PSS(hash) : PSA_ALG_RSA_PKCS1V15_SIGN(hash);
    RELOCO_UNSAFE("psa_crypto_init may be called again; every buffer is read for its size; the key is destroyed by "
                  "drop") {
      ::psa_key_attributes_t about = PSA_KEY_ATTRIBUTES_INIT;
      ::psa_set_key_type(&about, PSA_KEY_TYPE_RSA_PUBLIC_KEY);
      ::psa_set_key_usage_flags(&about, PSA_KEY_USAGE_VERIFY_HASH);
      ::psa_set_key_algorithm(&about, algorithm);
      return ::psa_crypto_init() == PSA_SUCCESS &&
             ::psa_import_key(&about, bytes(der_.bytes()), der_.bytes().size(), &key_) == PSA_SUCCESS &&
             ::psa_verify_hash(key_, algorithm, bytes(q.digest), q.digest.size(), bytes(q.signature),
                               q.signature.size()) == PSA_SUCCESS;
    }
  }

private:
  void drop() noexcept {
    if (key_ != PSA_KEY_ID_NULL) {
      RELOCO_UNSAFE("key_ is ours, and destroyed here only") { (void)::psa_destroy_key(key_); }
      key_ = PSA_KEY_ID_NULL;
    }
  }
  [[nodiscard]] static const std::uint8_t *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const std::uint8_t *>(v.data()); }
  }

  rsa_key_der der_{};
  ::psa_key_id_t key_{PSA_KEY_ID_NULL};
};

} // namespace reloco::detail
