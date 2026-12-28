// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kdf_psa.hpp
 * @brief Mbed TLS 3 or later, and anything else with the PSA Crypto API, which has no scrypt, behind `password.hpp`.
 */

#include "../../array.hpp"
#include "../../secure_wipe.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "kdf_parameters.hpp"

#include <psa/crypto.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class psa_kdf_engine {
public:
  static constexpr const char *name = "Mbed TLS";
  static constexpr bool has_scrypt = false;
  static constexpr bool needs_work = false;

  [[nodiscard]] static bool pbkdf2_sha256(span<const std::byte> password, span<const std::byte> salt,
                                          std::uint32_t iterations, span<std::byte> out) noexcept {
    const array<std::byte, 1> zero{};
    RELOCO_UNSAFE("psa_crypto_init may be called again") {
      if (::psa_crypto_init() != PSA_SUCCESS) {
        return false;
      }
    }
    // For HMAC, an empty key is the same as one of a zero.
    const span<const std::byte> key = password.empty() ? zero.as_span() : password;
#if defined(PSA_ALG_PBKDF2_HMAC)
    const ::psa_status_t made = at_once(key, salt, iterations, out);
    if (made != PSA_ERROR_NOT_SUPPORTED) {
      return made == PSA_SUCCESS;
    }
#endif
    return with_hmac(key, salt, iterations, out);
  }
  [[nodiscard]] static bool scrypt(span<const std::byte> /*password*/, span<const std::byte> /*salt*/,
                                   const scrypt_parameters & /*p*/, span<std::byte> /*out*/,
                                   span<std::byte> /*work*/) noexcept {
    return false;
  }

private:
#if defined(PSA_ALG_PBKDF2_HMAC)
  [[nodiscard]] static ::psa_status_t at_once(span<const std::byte> key, span<const std::byte> salt,
                                              std::uint32_t iterations, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("each buffer goes with its size, and the operation is aborted on every way out") {
      ::psa_key_derivation_operation_t steps = PSA_KEY_DERIVATION_OPERATION_INIT;
      ::psa_status_t s = ::psa_key_derivation_setup(&steps, PSA_ALG_PBKDF2_HMAC(PSA_ALG_SHA_256));
      if (s == PSA_SUCCESS) {
        s = ::psa_key_derivation_input_integer(&steps, PSA_KEY_DERIVATION_INPUT_COST, iterations);
      }
      if (s == PSA_SUCCESS) {
        s = ::psa_key_derivation_input_bytes(&steps, PSA_KEY_DERIVATION_INPUT_SALT,
                                             reinterpret_cast<const std::uint8_t *>(salt.data()), salt.size());
      }
      if (s == PSA_SUCCESS) {
        s = ::psa_key_derivation_input_bytes(&steps, PSA_KEY_DERIVATION_INPUT_PASSWORD,
                                             reinterpret_cast<const std::uint8_t *>(key.data()), key.size());
      }
      if (s == PSA_SUCCESS) {
        s = ::psa_key_derivation_output_bytes(&steps, reinterpret_cast<std::uint8_t *>(out.data()), out.size());
      }
      (void)::psa_key_derivation_abort(&steps);
      return s;
    }
  }
#endif

  /** For a library built without PBKDF2: the same, step by step, with the HMAC of the library. */
  [[nodiscard]] static bool with_hmac(span<const std::byte> key, span<const std::byte> salt, std::uint32_t iterations,
                                      span<std::byte> out) noexcept {
    ::psa_key_id_t id = PSA_KEY_ID_NULL;
    RELOCO_UNSAFE("key is read for its size") {
      ::psa_key_attributes_t about = PSA_KEY_ATTRIBUTES_INIT;
      ::psa_set_key_type(&about, PSA_KEY_TYPE_HMAC);
      ::psa_set_key_usage_flags(&about, PSA_KEY_USAGE_SIGN_MESSAGE);
      ::psa_set_key_algorithm(&about, PSA_ALG_HMAC(PSA_ALG_SHA_256));
      if (::psa_import_key(&about, reinterpret_cast<const std::uint8_t *>(key.data()), key.size(), &id) !=
          PSA_SUCCESS) {
        return false;
      }
    }
    array<std::byte, 32> last{};
    array<std::byte, 32> before{};
    bool ok = true;
    for (std::uint32_t number = 1; ok && !out.empty(); ++number) {
      const span<std::byte> to = out.first(std::min(out.size(), last.size()));
      array<std::byte, 4> index{};
      for (unsigned i = 0; i < 4; ++i) {
        index[i] = static_cast<std::byte>(number >> (24U - 8U * i) & 0xFFU);
      }
      ok = hmac(id, salt, index.as_span(), last);
      to.copy_from(last.as_span().first(to.size()));
      for (std::uint32_t i = 1; ok && i < iterations; ++i) {
        before = last;
        ok = hmac(id, before.as_span(), {}, last);
        for (std::size_t k = 0; k < to.size(); ++k) {
          to[k] ^= last[k];
        }
      }
      out = out.subspan(to.size());
    }
    secure_wipe(last);
    secure_wipe(before);
    RELOCO_UNSAFE("the key is ours, and not used after this") { (void)::psa_destroy_key(id); }
    return ok;
  }
  [[nodiscard]] static bool hmac(::psa_key_id_t key, span<const std::byte> a, span<const std::byte> b,
                                 array<std::byte, 32> &out) noexcept {
    RELOCO_UNSAFE("each buffer goes with its size, and the operation is aborted on every way out") {
      ::psa_mac_operation_t mac = PSA_MAC_OPERATION_INIT;
      std::size_t size = 0;
      const bool ok =
          ::psa_mac_sign_setup(&mac, key, PSA_ALG_HMAC(PSA_ALG_SHA_256)) == PSA_SUCCESS &&
          ::psa_mac_update(&mac, reinterpret_cast<const std::uint8_t *>(a.data()), a.size()) == PSA_SUCCESS &&
          (b.empty() ||
           ::psa_mac_update(&mac, reinterpret_cast<const std::uint8_t *>(b.data()), b.size()) == PSA_SUCCESS) &&
          ::psa_mac_sign_finish(&mac, reinterpret_cast<std::uint8_t *>(out.data()), out.size(), &size) == PSA_SUCCESS &&
          size == out.size();
      (void)::psa_mac_abort(&mac);
      return ok;
    }
  }
};

} // namespace reloco::detail
