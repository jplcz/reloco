// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file aead_openssl.hpp
 * @brief OpenSSL 1.1.1 or later, LibreSSL, BoringSSL and AWS-LC, behind `aead.hpp`. BoringSSL's EVP interface has no
 * ChaCha20-Poly1305. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "aead_kind.hpp"

#include <openssl/evp.h>

#include <cstddef>

namespace reloco::detail {

class openssl_aead_engine {
public:
  static constexpr const char *name = "OpenSSL";
  [[nodiscard]] static constexpr bool supports([[maybe_unused]] aead_kind kind) noexcept {
#if defined(OPENSSL_IS_BORINGSSL)
    return kind != aead_kind::chacha20_poly1305;
#else
    return true;
#endif
  }

  openssl_aead_engine() noexcept = default;
  openssl_aead_engine(const openssl_aead_engine &) = delete;
  openssl_aead_engine &operator=(const openssl_aead_engine &) = delete;
  ~openssl_aead_engine() {
    RELOCO_UNSAFE("null or what EVP_CIPHER_CTX_new gave, freed and wiped here only") {
      ::EVP_CIPHER_CTX_free(context_);
    }
  }

  [[nodiscard]] bool begin(aead_kind kind, span<const std::byte> key) noexcept {
    RELOCO_UNSAFE("the context is new, a null one is not used, and key has the size of the cipher's") {
      context_ = ::EVP_CIPHER_CTX_new();
      const ::EVP_CIPHER *const cipher = algorithm(kind);
      return context_ != nullptr && cipher != nullptr &&
             ::EVP_CipherInit_ex(context_, cipher, nullptr, bytes(key), nullptr, 1) == 1; // the nonce has 12 bytes
    }
  }
  [[nodiscard]] bool seal(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<std::byte> tag) noexcept {
    RELOCO_UNSAFE("a begun context; tag is written for its size") {
      return run(nonce, with, data, 1, {}) &&
             ::EVP_CIPHER_CTX_ctrl(context_, EVP_CTRL_AEAD_GET_TAG, static_cast<int>(tag.size()), tag.data()) == 1;
    }
  }
  [[nodiscard]] bool open(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<const std::byte> tag) noexcept {
    return run(nonce, with, data, 0, tag);
  }

private:
  [[nodiscard]] bool run(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data, int sealing,
                         span<const std::byte> expected) noexcept {
    RELOCO_UNSAFE(
        "a begun context with its key; sizes fit in an int; the ciphers write as many bytes as they read, and "
        "allow the same place for both; OpenSSL does not write the tag it is given to compare") {
      int written = 0;
      unsigned char none = 0;
      if (::EVP_CipherInit_ex(context_, nullptr, nullptr, nullptr, bytes(nonce), sealing) != 1) {
        return false;
      }
      if (sealing == 0 && ::EVP_CIPHER_CTX_ctrl(context_, EVP_CTRL_AEAD_SET_TAG, static_cast<int>(expected.size()),
                                                const_cast<std::byte *>(expected.data())) != 1) {
        return false;
      }
      if (!with.empty() &&
          ::EVP_CipherUpdate(context_, nullptr, &written, bytes(with), static_cast<int>(with.size())) != 1) {
        return false;
      }
      auto *const at = data.empty() ? &none : reinterpret_cast<unsigned char *>(data.data());
      if (!data.empty() && ::EVP_CipherUpdate(context_, at, &written, at, static_cast<int>(data.size())) != 1) {
        return false;
      }
      return ::EVP_CipherFinal_ex(context_, &none, &written) == 1;
    }
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }
  [[nodiscard]] static const ::EVP_CIPHER *algorithm(aead_kind kind) noexcept {
    RELOCO_UNSAFE("gives a constant of the library") {
      switch (kind) {
      case aead_kind::aes_128_gcm:
        return ::EVP_aes_128_gcm();
      case aead_kind::aes_256_gcm:
        return ::EVP_aes_256_gcm();
      default:
#if defined(OPENSSL_IS_BORINGSSL)
        return nullptr;
#else
        return ::EVP_chacha20_poly1305();
#endif
      }
    }
  }

  ::EVP_CIPHER_CTX *context_{nullptr};
};

} // namespace reloco::detail
