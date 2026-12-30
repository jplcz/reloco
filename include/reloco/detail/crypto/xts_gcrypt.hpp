// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xts_gcrypt.hpp
 * @brief libgcrypt behind `xts.hpp`. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"

#include "xts_kind.hpp"

#include "gcrypt.hpp"

#include <cstddef>

namespace reloco::detail {

class gcrypt_xts_engine {
public:
  static constexpr const char *name = "libgcrypt";
  static constexpr bool supported = true;

  gcrypt_xts_engine() noexcept = default;
  gcrypt_xts_engine(const gcrypt_xts_engine &) = delete;
  gcrypt_xts_engine &operator=(const gcrypt_xts_engine &) = delete;
  ~gcrypt_xts_engine() {
    RELOCO_UNSAFE("null or what gcry_cipher_open gave, closed and wiped here only") { ::gcry_cipher_close(cipher_); }
  }

  [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
    RELOCO_UNSAFE("cipher_ is null on failure, and key is read for its size") {
      return gcrypt_ready() &&
             ::gcry_cipher_open(&cipher_, key.size() == 32 ? ::GCRY_CIPHER_AES128 : ::GCRY_CIPHER_AES256,
                                ::GCRY_CIPHER_MODE_XTS, 0) == 0 &&
             ::gcry_cipher_setkey(cipher_, key.data(), key.size()) == 0;
    }
  }
  [[nodiscard]] bool crypt(bool encrypting, const xts_tweak &tweak, span<std::byte> data) noexcept {
    RELOCO_UNSAFE("cipher_ is open and has its key; with no input given, data is changed in place") {
      return ::gcry_cipher_setiv(cipher_, tweak.data(), tweak.size()) == 0 &&
             (encrypting ? ::gcry_cipher_encrypt(cipher_, data.data(), data.size(), nullptr, 0)
                         : ::gcry_cipher_decrypt(cipher_, data.data(), data.size(), nullptr, 0)) == 0;
    }
  }

private:
  ::gcry_cipher_hd_t cipher_{nullptr};
};

} // namespace reloco::detail
