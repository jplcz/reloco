// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file aead_psa.hpp
 * @brief Mbed TLS 3 or later, and anything else with the PSA Crypto API, behind `aead.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "aead_kind.hpp"

#include <psa/crypto.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class psa_aead_engine {
public:
  static constexpr const char *name = "Mbed TLS";
  [[nodiscard]] static constexpr bool supports(aead_kind) noexcept { return true; } // or the program's build has it not

  psa_aead_engine() noexcept = default;
  psa_aead_engine(const psa_aead_engine &) = delete;
  psa_aead_engine &operator=(const psa_aead_engine &) = delete;
  ~psa_aead_engine() {
    if (key_ != PSA_KEY_ID_NULL) {
      RELOCO_UNSAFE("key_ is ours, and destroyed here only") { (void)::psa_destroy_key(key_); }
    }
  }

  [[nodiscard]] bool begin(aead_kind kind, span<const std::byte> key) noexcept {
    algorithm_ = kind == aead_kind::chacha20_poly1305 ? PSA_ALG_CHACHA20_POLY1305 : PSA_ALG_GCM;
    RELOCO_UNSAFE("psa_crypto_init may be called again, and key is read for its size") {
      ::psa_key_attributes_t about = PSA_KEY_ATTRIBUTES_INIT;
      ::psa_set_key_type(&about, kind == aead_kind::chacha20_poly1305 ? PSA_KEY_TYPE_CHACHA20 : PSA_KEY_TYPE_AES);
      ::psa_set_key_usage_flags(&about, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
      ::psa_set_key_algorithm(&about, algorithm_);
      return ::psa_crypto_init() == PSA_SUCCESS &&
             ::psa_import_key(&about, bytes(key), key.size(), &key_) == PSA_SUCCESS;
    }
  }
  [[nodiscard]] bool seal(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<std::byte> tag) noexcept {
    RELOCO_UNSAFE("an initialized operation, aborted at the end; every buffer is used for at most its size") {
      ::psa_aead_operation_t op = PSA_AEAD_OPERATION_INIT;
      std::size_t rest = 0;
      std::size_t written = 0;
      const bool good = ::psa_aead_encrypt_setup(&op, key_, algorithm_) == PSA_SUCCESS && run(op, nonce, with, data) &&
                        ::psa_aead_finish(&op, nullptr, 0, &rest, reinterpret_cast<std::uint8_t *>(tag.data()),
                                          tag.size(), &written) == PSA_SUCCESS;
      (void)::psa_aead_abort(&op);
      return good && written == tag.size();
    }
  }
  [[nodiscard]] bool open(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<const std::byte> tag) noexcept {
    RELOCO_UNSAFE("an initialized operation, aborted at the end; every buffer is used for at most its size") {
      ::psa_aead_operation_t op = PSA_AEAD_OPERATION_INIT;
      std::size_t rest = 0;
      const bool good = ::psa_aead_decrypt_setup(&op, key_, algorithm_) == PSA_SUCCESS && run(op, nonce, with, data) &&
                        ::psa_aead_verify(&op, nullptr, 0, &rest, bytes(tag), tag.size()) == PSA_SUCCESS;
      (void)::psa_aead_abort(&op);
      return good;
    }
  }

private:
  [[nodiscard]] static bool run(::psa_aead_operation_t &op, span<const std::byte> nonce, span<const std::byte> with,
                                span<std::byte> data) noexcept {
    RELOCO_UNSAFE("an operation that was set up; the API allows input and output in the same place") {
      std::size_t written = 0;
      return ::psa_aead_set_lengths(&op, with.size(), data.size()) == PSA_SUCCESS &&
             ::psa_aead_set_nonce(&op, bytes(nonce), nonce.size()) == PSA_SUCCESS &&
             (with.empty() || ::psa_aead_update_ad(&op, bytes(with), with.size()) == PSA_SUCCESS) &&
             (data.empty() ||
              (::psa_aead_update(&op, bytes(data), data.size(), reinterpret_cast<std::uint8_t *>(data.data()),
                                 data.size(), &written) == PSA_SUCCESS &&
               written == data.size()));
    }
  }
  [[nodiscard]] static const std::uint8_t *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const std::uint8_t *>(v.data()); }
  }

  ::psa_key_id_t key_{PSA_KEY_ID_NULL};
  ::psa_algorithm_t algorithm_{PSA_ALG_GCM};
};

} // namespace reloco::detail
