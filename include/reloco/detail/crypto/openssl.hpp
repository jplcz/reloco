// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file openssl.hpp
 * @brief OpenSSL 1.1.1 or later, LibreSSL, BoringSSL and AWS-LC, behind `digest.hpp`. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "hash_kind.hpp"

#include <openssl/evp.h>
#if defined(OPENSSL_VERSION_MAJOR) && OPENSSL_VERSION_MAJOR >= 3
#include <openssl/core_names.h>
#include <openssl/params.h>
#define RELOCO_DETAIL_OPENSSL_HAS_EVP_MAC 1
#else
#include <openssl/hmac.h>
#define RELOCO_DETAIL_OPENSSL_HAS_EVP_MAC 0
#endif

#include <cstddef>

namespace reloco::detail {

class openssl_engine {
public:
  static constexpr const char *name = "OpenSSL";
  openssl_engine() noexcept = default;
  openssl_engine(const openssl_engine &) = delete;
  openssl_engine &operator=(const openssl_engine &) = delete;
  ~openssl_engine() {
    RELOCO_UNSAFE("each is null or what its _new function gave, freed here only") {
      ::EVP_MD_CTX_free(hash_);
#if RELOCO_DETAIL_OPENSSL_HAS_EVP_MAC
      ::EVP_MAC_CTX_free(mac_);
#else
      ::HMAC_CTX_free(mac_);
#endif
    }
  }

  [[nodiscard]] bool begin(hash_kind kind) noexcept {
    RELOCO_UNSAFE("the context is new; a null one is not used") {
      hash_ = ::EVP_MD_CTX_new();
      return hash_ != nullptr && ::EVP_DigestInit_ex(hash_, algorithm(kind), nullptr) == 1;
    }
  }
  [[nodiscard]] bool begin_keyed(hash_kind kind, span<const std::byte> key) noexcept {
#if RELOCO_DETAIL_OPENSSL_HAS_EVP_MAC
    RELOCO_UNSAFE("the parameters live until the call that reads them returns, OpenSSL does not write the digest's "
                  "name, and key is read for its size; a context keeps its own reference to the algorithm") {
      ::EVP_MAC *const hmac = ::EVP_MAC_fetch(nullptr, "HMAC", nullptr);
      if (hmac == nullptr) {
        return false;
      }
      mac_ = ::EVP_MAC_CTX_new(hmac);
      ::EVP_MAC_free(hmac);
      ::OSSL_PARAM what[2] = {
          ::OSSL_PARAM_construct_utf8_string(
              OSSL_MAC_PARAM_DIGEST,
              const_cast<char *>(hash_choice<const char *>(kind, "SHA1", "SHA256", "SHA384", "SHA512")), 0),
          ::OSSL_PARAM_construct_end()};
      return mac_ != nullptr &&
             ::EVP_MAC_init(mac_, reinterpret_cast<const unsigned char *>(key.data()), key.size(), what) == 1;
    }
#else
    RELOCO_UNSAFE("the context is new, a null one is not used, and key is read for its size") {
      mac_ = ::HMAC_CTX_new();
      return mac_ != nullptr &&
             ::HMAC_Init_ex(mac_, key.data(), static_cast<int>(key.size()), algorithm(kind), nullptr) == 1;
    }
#endif
  }
  [[nodiscard]] bool update(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("a begun context, and data is read for its size") {
      const auto *const bytes = reinterpret_cast<const unsigned char *>(data.data());
      if (hash_ != nullptr) {
        return ::EVP_DigestUpdate(hash_, bytes, data.size()) == 1;
      }
#if RELOCO_DETAIL_OPENSSL_HAS_EVP_MAC
      return ::EVP_MAC_update(mac_, bytes, data.size()) == 1;
#else
      return ::HMAC_Update(mac_, bytes, data.size()) == 1;
#endif
    }
  }
  [[nodiscard]] bool finish(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("a begun context, and out has the size of its hash") {
      auto *const bytes = reinterpret_cast<unsigned char *>(out.data());
      if (hash_ != nullptr) {
        return ::EVP_DigestFinal_ex(hash_, bytes, nullptr) == 1;
      }
#if RELOCO_DETAIL_OPENSSL_HAS_EVP_MAC
      std::size_t written = 0;
      return ::EVP_MAC_final(mac_, bytes, &written, out.size()) == 1;
#else
      return ::HMAC_Final(mac_, bytes, nullptr) == 1;
#endif
    }
  }

private:
  [[nodiscard]] static const ::EVP_MD *algorithm(hash_kind kind) noexcept {
    RELOCO_UNSAFE("each gives a constant of the library") {
      return hash_choice(kind, ::EVP_sha1(), ::EVP_sha256(), ::EVP_sha384(), ::EVP_sha512());
    }
  }

  ::EVP_MD_CTX *hash_{nullptr};
#if RELOCO_DETAIL_OPENSSL_HAS_EVP_MAC
  ::EVP_MAC_CTX *mac_{nullptr};
#else
  ::HMAC_CTX *mac_{nullptr};
#endif
};

} // namespace reloco::detail
