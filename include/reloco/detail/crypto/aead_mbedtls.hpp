// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file aead_mbedtls.hpp
 * @brief Mbed TLS 2 and 3 by their own functions (`mbedtls/gcm.h`, `mbedtls/chachapoly.h`), without the PSA API, behind
 * `aead.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "aead_kind.hpp"

#include <mbedtls/version.h>
#if MBEDTLS_VERSION_NUMBER >= 0x04000000
#error "Mbed TLS 4 has only the PSA API: define RELOCO_CRYPTO_MBEDTLS instead of RELOCO_CRYPTO_MBEDTLS_DIRECT"
#endif
#if defined(MBEDTLS_GCM_C)
#include <mbedtls/gcm.h>
#endif
#if defined(MBEDTLS_CHACHAPOLY_C)
#include <mbedtls/chachapoly.h>
#endif

#include <cstddef>

namespace reloco::detail {

class mbedtls_aead_engine {
public:
  static constexpr const char *name = "Mbed TLS";
  /** @brief What the library was built with. */
  [[nodiscard]] static constexpr bool supports(aead_kind kind) noexcept {
#if defined(MBEDTLS_GCM_C)
    constexpr bool gcm = true;
#else
    constexpr bool gcm = false;
#endif
#if defined(MBEDTLS_CHACHAPOLY_C)
    constexpr bool chacha = true;
#else
    constexpr bool chacha = false;
#endif
    return kind == aead_kind::chacha20_poly1305 ? chacha : gcm;
  }

  mbedtls_aead_engine() noexcept {
    RELOCO_UNSAFE("they are this object's own") {
#if defined(MBEDTLS_GCM_C)
      ::mbedtls_gcm_init(&gcm_);
#endif
#if defined(MBEDTLS_CHACHAPOLY_C)
      ::mbedtls_chachapoly_init(&chacha_);
#endif
    }
  }
  mbedtls_aead_engine(const mbedtls_aead_engine &) = delete;
  mbedtls_aead_engine &operator=(const mbedtls_aead_engine &) = delete;
  ~mbedtls_aead_engine() {
    RELOCO_UNSAFE("initialized by the constructor; wipes the key") {
#if defined(MBEDTLS_GCM_C)
      ::mbedtls_gcm_free(&gcm_);
#endif
#if defined(MBEDTLS_CHACHAPOLY_C)
      ::mbedtls_chachapoly_free(&chacha_);
#endif
    }
  }

  [[nodiscard]] bool begin(aead_kind kind, [[maybe_unused]] span<const std::byte> key) noexcept {
    kind_ = kind;
    RELOCO_UNSAFE("an initialized context, and key has the size of the cipher's") {
#if defined(MBEDTLS_CHACHAPOLY_C)
      if (kind == aead_kind::chacha20_poly1305) {
        return ::mbedtls_chachapoly_setkey(&chacha_, bytes(key)) == 0;
      }
#endif
#if defined(MBEDTLS_GCM_C)
      if (kind != aead_kind::chacha20_poly1305) {
        return ::mbedtls_gcm_setkey(&gcm_, MBEDTLS_CIPHER_ID_AES, bytes(key), static_cast<unsigned>(8U * key.size())) ==
               0;
      }
#endif
    }
    return false;
  }
  [[nodiscard]] bool seal([[maybe_unused]] span<const std::byte> nonce, [[maybe_unused]] span<const std::byte> with,
                          [[maybe_unused]] span<std::byte> data, [[maybe_unused]] span<std::byte> tag) noexcept {
    RELOCO_UNSAFE("a context with its key; every buffer is used for its size, and the ciphers work in place") {
#if defined(MBEDTLS_CHACHAPOLY_C)
      if (kind_ == aead_kind::chacha20_poly1305) {
        return ::mbedtls_chachapoly_encrypt_and_tag(&chacha_, data.size(), bytes(nonce), bytes(with), with.size(),
                                                    bytes(data), writable(data), writable(tag)) == 0;
      }
#endif
#if defined(MBEDTLS_GCM_C)
      if (kind_ != aead_kind::chacha20_poly1305) {
        return ::mbedtls_gcm_crypt_and_tag(&gcm_, MBEDTLS_GCM_ENCRYPT, data.size(), bytes(nonce), nonce.size(),
                                           bytes(with), with.size(), bytes(data), writable(data), tag.size(),
                                           writable(tag)) == 0;
      }
#endif
    }
    return false;
  }
  [[nodiscard]] bool open([[maybe_unused]] span<const std::byte> nonce, [[maybe_unused]] span<const std::byte> with,
                          [[maybe_unused]] span<std::byte> data, [[maybe_unused]] span<const std::byte> tag) noexcept {
    RELOCO_UNSAFE("a context with its key; every buffer is used for its size, and the ciphers work in place") {
#if defined(MBEDTLS_CHACHAPOLY_C)
      if (kind_ == aead_kind::chacha20_poly1305) {
        return ::mbedtls_chachapoly_auth_decrypt(&chacha_, data.size(), bytes(nonce), bytes(with), with.size(),
                                                 bytes(tag), bytes(data), writable(data)) == 0;
      }
#endif
#if defined(MBEDTLS_GCM_C)
      if (kind_ != aead_kind::chacha20_poly1305) {
        return ::mbedtls_gcm_auth_decrypt(&gcm_, data.size(), bytes(nonce), nonce.size(), bytes(with), with.size(),
                                          bytes(tag), tag.size(), bytes(data), writable(data)) == 0;
      }
#endif
    }
    return false;
  }

private:
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }
  [[nodiscard]] static unsigned char *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<unsigned char *>(v.data()); }
  }

#if defined(MBEDTLS_GCM_C)
  ::mbedtls_gcm_context gcm_{};
#endif
#if defined(MBEDTLS_CHACHAPOLY_C)
  ::mbedtls_chachapoly_context chacha_{};
#endif
  aead_kind kind_{aead_kind::aes_256_gcm};
};

} // namespace reloco::detail
