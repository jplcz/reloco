// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file aead_gcrypt.hpp
 * @brief libgcrypt behind `aead.hpp`. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "aead_kind.hpp"

#include "gcrypt.hpp"

#include <cstddef>

namespace reloco::detail {

class gcrypt_aead_engine {
public:
  static constexpr const char *name = "libgcrypt";
  [[nodiscard]] static constexpr bool supports(aead_kind) noexcept { return true; }

  gcrypt_aead_engine() noexcept = default;
  gcrypt_aead_engine(const gcrypt_aead_engine &) = delete;
  gcrypt_aead_engine &operator=(const gcrypt_aead_engine &) = delete;
  ~gcrypt_aead_engine() {
    RELOCO_UNSAFE("null or what gcry_cipher_open gave, closed and wiped here only") { ::gcry_cipher_close(cipher_); }
  }

  [[nodiscard]] bool begin(aead_kind kind, span<const std::byte> key) noexcept {
    const bool chacha = kind == aead_kind::chacha20_poly1305;
    RELOCO_UNSAFE("cipher_ is null on failure, and key is read for its size") {
      return gcrypt_ready() &&
             ::gcry_cipher_open(&cipher_,
                                chacha                           ? ::GCRY_CIPHER_CHACHA20
                                : kind == aead_kind::aes_128_gcm ? ::GCRY_CIPHER_AES128
                                                                 : ::GCRY_CIPHER_AES256,
                                chacha ? ::GCRY_CIPHER_MODE_POLY1305 : ::GCRY_CIPHER_MODE_GCM, 0) == 0 &&
             ::gcry_cipher_setkey(cipher_, key.data(), key.size()) == 0;
    }
  }
  [[nodiscard]] bool seal(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<std::byte> tag) noexcept {
    RELOCO_UNSAFE("cipher_ is open; with no input given, data is encrypted in place") {
      return start(nonce, with) && ::gcry_cipher_encrypt(cipher_, data.data(), data.size(), nullptr, 0) == 0 &&
             ::gcry_cipher_gettag(cipher_, tag.data(), tag.size()) == 0;
    }
  }
  [[nodiscard]] bool open(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<const std::byte> tag) noexcept {
    RELOCO_UNSAFE("cipher_ is open; with no input given, data is decrypted in place") {
      return start(nonce, with) && ::gcry_cipher_decrypt(cipher_, data.data(), data.size(), nullptr, 0) == 0 &&
             ::gcry_cipher_checktag(cipher_, tag.data(), tag.size()) == 0;
    }
  }

private:
  [[nodiscard]] bool start(span<const std::byte> nonce, span<const std::byte> with) noexcept {
    RELOCO_UNSAFE("cipher_ is open and has its key; nonce and with are read for their sizes") {
      return ::gcry_cipher_reset(cipher_) == 0 && ::gcry_cipher_setiv(cipher_, nonce.data(), nonce.size()) == 0 &&
             (with.empty() || ::gcry_cipher_authenticate(cipher_, with.data(), with.size()) == 0) &&
             ::gcry_cipher_final(cipher_) == 0;
    }
  }

  ::gcry_cipher_hd_t cipher_{nullptr};
};

} // namespace reloco::detail
