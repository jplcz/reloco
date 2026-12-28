// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file psa.hpp
 * @brief Mbed TLS 3 or later, and anything else with the PSA Crypto API, behind `digest.hpp`. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "hash_kind.hpp"

#include <psa/crypto.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class psa_engine {
public:
  static constexpr const char *name = "Mbed TLS";
  psa_engine() noexcept = default;
  psa_engine(const psa_engine &) = delete;
  psa_engine &operator=(const psa_engine &) = delete;
  ~psa_engine() {
    RELOCO_UNSAFE("aborting an operation that is initialized is allowed in any state, and key_ is ours or null") {
      (void)::psa_hash_abort(&hash_);
      (void)::psa_mac_abort(&mac_);
      if (key_ != PSA_KEY_ID_NULL) {
        (void)::psa_destroy_key(key_);
      }
    }
  }

  [[nodiscard]] bool begin(hash_kind kind) noexcept {
    RELOCO_UNSAFE("hash_ is initialized; psa_crypto_init may be called again") {
      return ::psa_crypto_init() == PSA_SUCCESS && ::psa_hash_setup(&hash_, algorithm(kind)) == PSA_SUCCESS;
    }
  }
  [[nodiscard]] bool begin_keyed(hash_kind kind, span<const std::byte> key) noexcept {
    keyed_ = true;
    RELOCO_UNSAFE("mac_ is initialized, and key is read for its size") {
      const ::psa_algorithm_t hmac = PSA_ALG_HMAC(algorithm(kind));
      ::psa_key_attributes_t about = PSA_KEY_ATTRIBUTES_INIT;
      ::psa_set_key_type(&about, PSA_KEY_TYPE_HMAC);
      ::psa_set_key_usage_flags(&about, PSA_KEY_USAGE_SIGN_MESSAGE);
      ::psa_set_key_algorithm(&about, hmac);
      return ::psa_crypto_init() == PSA_SUCCESS &&
             ::psa_import_key(&about, reinterpret_cast<const std::uint8_t *>(key.data()), key.size(), &key_) ==
                 PSA_SUCCESS &&
             ::psa_mac_sign_setup(&mac_, key_, hmac) == PSA_SUCCESS;
    }
  }
  [[nodiscard]] bool update(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("a begun operation, and data is read for its size") {
      const auto *const bytes = reinterpret_cast<const std::uint8_t *>(data.data());
      return (keyed_ ? ::psa_mac_update(&mac_, bytes, data.size()) : ::psa_hash_update(&hash_, bytes, data.size())) ==
             PSA_SUCCESS;
    }
  }
  [[nodiscard]] bool finish(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("a begun operation, and out is written for at most its size") {
      auto *const bytes = reinterpret_cast<std::uint8_t *>(out.data());
      std::size_t written = 0;
      return (keyed_ ? ::psa_mac_sign_finish(&mac_, bytes, out.size(), &written)
                     : ::psa_hash_finish(&hash_, bytes, out.size(), &written)) == PSA_SUCCESS;
    }
  }

private:
  [[nodiscard]] static constexpr ::psa_algorithm_t algorithm(hash_kind kind) noexcept {
    return hash_choice<::psa_algorithm_t>(kind, PSA_ALG_SHA_1, PSA_ALG_SHA_256, PSA_ALG_SHA_384, PSA_ALG_SHA_512);
  }

  ::psa_hash_operation_t hash_ = PSA_HASH_OPERATION_INIT;
  ::psa_mac_operation_t mac_ = PSA_MAC_OPERATION_INIT;
  ::psa_key_id_t key_{PSA_KEY_ID_NULL};
  bool keyed_{false};
};

} // namespace reloco::detail
