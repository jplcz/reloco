// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xts_mbedtls.hpp
 * @brief Mbed TLS 2 and 3 by `mbedtls/aes.h`, without the PSA API, behind `xts.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"

#include "xts_kind.hpp"

#include <mbedtls/version.h>
#if MBEDTLS_VERSION_NUMBER >= 0x04000000
#error "Mbed TLS 4 has only the PSA API: define RELOCO_CRYPTO_MBEDTLS instead of RELOCO_CRYPTO_MBEDTLS_DIRECT"
#endif
#include <mbedtls/aes.h>

#include <cstddef>

namespace reloco::detail {

#if defined(MBEDTLS_CIPHER_MODE_XTS)
class mbedtls_xts_engine {
public:
  static constexpr const char *name = "Mbed TLS";
  static constexpr bool supported = true;

  mbedtls_xts_engine() noexcept {
    RELOCO_UNSAFE("they are this object's own") {
      ::mbedtls_aes_xts_init(&encrypt_);
      ::mbedtls_aes_xts_init(&decrypt_);
    }
  }
  mbedtls_xts_engine(const mbedtls_xts_engine &) = delete;
  mbedtls_xts_engine &operator=(const mbedtls_xts_engine &) = delete;
  ~mbedtls_xts_engine() {
    RELOCO_UNSAFE("initialized by the constructor; wipes the keys") {
      ::mbedtls_aes_xts_free(&encrypt_);
      ::mbedtls_aes_xts_free(&decrypt_);
    }
  }

  [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
    const auto bits = static_cast<unsigned>(8U * key.size());
    RELOCO_UNSAFE("initialized contexts, and key is read for its size") {
      return ::mbedtls_aes_xts_setkey_enc(&encrypt_, bytes(key), bits) == 0 &&
             ::mbedtls_aes_xts_setkey_dec(&decrypt_, bytes(key), bits) == 0;
    }
  }
  [[nodiscard]] bool crypt(bool encrypting, const xts_tweak &tweak, span<std::byte> data) noexcept {
    RELOCO_UNSAFE("a context with its key; data is read and written for its size, and may be the same place") {
      auto *const at = reinterpret_cast<unsigned char *>(data.data());
      return ::mbedtls_aes_crypt_xts(encrypting ? &encrypt_ : &decrypt_,
                                     encrypting ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT, data.size(),
                                     bytes(tweak.as_span()), at, at) == 0;
    }
  }

private:
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }

  ::mbedtls_aes_xts_context encrypt_{};
  ::mbedtls_aes_xts_context decrypt_{};
};
#else
/** @brief The library was built without MBEDTLS_CIPHER_MODE_XTS. */
struct mbedtls_xts_engine {
  static constexpr const char *name = "Mbed TLS";
  static constexpr bool supported = false;
  [[nodiscard]] bool begin(span<const std::byte>) noexcept { return false; }
  [[nodiscard]] bool crypt(bool, const xts_tweak &, span<std::byte>) noexcept { return false; }
};
#endif

} // namespace reloco::detail
