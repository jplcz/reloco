// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xts_openssl.hpp
 * @brief OpenSSL 1.1.1 or later, LibreSSL, BoringSSL and AWS-LC, behind `xts.hpp`. BoringSSL has only the one with 64
 * bytes of keys. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"

#include "xts_kind.hpp"

#include <openssl/evp.h>

#include <cstddef>

namespace reloco::detail {

class openssl_xts_engine {
public:
  static constexpr const char *name = "OpenSSL";
  static constexpr bool supported = true;

  openssl_xts_engine() noexcept = default;
  openssl_xts_engine(const openssl_xts_engine &) = delete;
  openssl_xts_engine &operator=(const openssl_xts_engine &) = delete;
  ~openssl_xts_engine() {
    RELOCO_UNSAFE("each is null or what EVP_CIPHER_CTX_new gave, freed and wiped here only") {
      ::EVP_CIPHER_CTX_free(encrypt_);
      ::EVP_CIPHER_CTX_free(decrypt_);
    }
  }

  [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
    RELOCO_UNSAFE("the contexts are new, a null one is not used, and key has the size of the cipher's") {
      encrypt_ = ::EVP_CIPHER_CTX_new();
      decrypt_ = ::EVP_CIPHER_CTX_new();
#if defined(OPENSSL_IS_BORINGSSL)
      const ::EVP_CIPHER *const cipher = key.size() == 32 ? nullptr : ::EVP_aes_256_xts();
#else
      const ::EVP_CIPHER *const cipher = key.size() == 32 ? ::EVP_aes_128_xts() : ::EVP_aes_256_xts();
#endif
      return encrypt_ != nullptr && decrypt_ != nullptr && cipher != nullptr &&
             ::EVP_CipherInit_ex(encrypt_, cipher, nullptr, bytes(key), nullptr, 1) == 1 &&
             ::EVP_CipherInit_ex(decrypt_, cipher, nullptr, bytes(key), nullptr, 0) == 1;
    }
  }
  [[nodiscard]] bool crypt(bool encrypting, const xts_tweak &tweak, span<std::byte> data) noexcept {
    ::EVP_CIPHER_CTX *const context = encrypting ? encrypt_ : decrypt_;
    RELOCO_UNSAFE(
        "a begun context with its key; the size fits in an int; as many bytes are written as read, and it may "
        "be the same place") {
      int written = 0;
      auto *const at = reinterpret_cast<unsigned char *>(data.data());
      return ::EVP_CipherInit_ex(context, nullptr, nullptr, nullptr, bytes(tweak.as_span()), -1) == 1 &&
             ::EVP_CipherUpdate(context, at, &written, at, static_cast<int>(data.size())) == 1 &&
             written == static_cast<int>(data.size());
    }
  }

private:
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }

  ::EVP_CIPHER_CTX *encrypt_{nullptr};
  ::EVP_CIPHER_CTX *decrypt_{nullptr};
};

} // namespace reloco::detail
