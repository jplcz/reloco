// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xts_psa.hpp
 * @brief Mbed TLS 3 or later, and anything else with the PSA Crypto API, which has no XTS, only AES-ECB, behind
 * `xts.hpp`. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"

#include "xts_blocks.hpp"
#include "xts_kind.hpp"

#include <psa/crypto.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class psa_aes_blocks {
public:
  static constexpr const char *name = "Mbed TLS";

  psa_aes_blocks() noexcept = default;
  psa_aes_blocks(const psa_aes_blocks &) = delete;
  psa_aes_blocks &operator=(const psa_aes_blocks &) = delete;
  ~psa_aes_blocks() {
    for (const ::psa_key_id_t key : {data_, tweak_}) {
      if (key != PSA_KEY_ID_NULL) {
        RELOCO_UNSAFE("they are ours, and destroyed here only") { (void)::psa_destroy_key(key); }
      }
    }
  }

  [[nodiscard]] bool begin(span<const std::byte> data_key, span<const std::byte> tweak_key) noexcept {
    return import(data_key, data_) && import(tweak_key, tweak_);
  }
  [[nodiscard]] bool encrypt_tweak(xts_tweak &tweak) noexcept { return run(tweak_, true, tweak.as_span()); }
  [[nodiscard]] bool blocks(bool encrypting, span<std::byte> data) noexcept { return run(data_, encrypting, data); }

private:
  [[nodiscard]] static bool import(span<const std::byte> key, ::psa_key_id_t &id) noexcept {
    RELOCO_UNSAFE("psa_crypto_init may be called again, and key is read for its size") {
      ::psa_key_attributes_t about = PSA_KEY_ATTRIBUTES_INIT;
      ::psa_set_key_type(&about, PSA_KEY_TYPE_AES);
      ::psa_set_key_usage_flags(&about, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
      ::psa_set_key_algorithm(&about, PSA_ALG_ECB_NO_PADDING);
      return ::psa_crypto_init() == PSA_SUCCESS &&
             ::psa_import_key(&about, reinterpret_cast<const std::uint8_t *>(key.data()), key.size(), &id) ==
                 PSA_SUCCESS;
    }
  }
  [[nodiscard]] static bool run(::psa_key_id_t key, bool encrypting, span<std::byte> data) noexcept {
    RELOCO_UNSAFE("an initialized operation, aborted at the end; every buffer is used for at most its size, "
                  "and the API allows input and output in the same place") {
      ::psa_cipher_operation_t op = PSA_CIPHER_OPERATION_INIT;
      bool good = (encrypting ? ::psa_cipher_encrypt_setup(&op, key, PSA_ALG_ECB_NO_PADDING)
                              : ::psa_cipher_decrypt_setup(&op, key, PSA_ALG_ECB_NO_PADDING)) == PSA_SUCCESS;
      std::size_t written = 0;
      auto *const at = reinterpret_cast<std::uint8_t *>(data.data());
      good = good && ::psa_cipher_update(&op, at, data.size(), at, data.size(), &written) == PSA_SUCCESS &&
             written == data.size() && ::psa_cipher_finish(&op, at, 0, &written) == PSA_SUCCESS;
      (void)::psa_cipher_abort(&op);
      return good;
    }
  }

  ::psa_key_id_t data_{PSA_KEY_ID_NULL};
  ::psa_key_id_t tweak_{PSA_KEY_ID_NULL};
};
using psa_xts_engine = xts_over_blocks<psa_aes_blocks>;

} // namespace reloco::detail
