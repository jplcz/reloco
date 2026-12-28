// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file common_crypto.hpp
 * @brief Apple CommonCrypto, part of the system library, behind `digest.hpp`. */

#include "../../secure_wipe.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "hash_kind.hpp"

#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>

#include <cstddef>

namespace reloco::detail {

class common_crypto_engine {
public:
  static constexpr const char *name = "CommonCrypto";
  common_crypto_engine() noexcept = default;
  common_crypto_engine(const common_crypto_engine &) = delete;
  common_crypto_engine &operator=(const common_crypto_engine &) = delete;
  ~common_crypto_engine() {
    secure_wipe(sha1_);
    secure_wipe(sha256_);
    secure_wipe(sha512_);
    secure_wipe(mac_);
  }

  [[nodiscard]] bool begin(hash_kind kind) noexcept {
    kind_ = kind;
    RELOCO_UNSAFE("the contexts are members of the types the functions take") {
      switch (kind) {
      case hash_kind::sha1:
        return ::CC_SHA1_Init(&sha1_) == 1;
      case hash_kind::sha256:
        return ::CC_SHA256_Init(&sha256_) == 1;
      case hash_kind::sha384:
        return ::CC_SHA384_Init(&sha512_) == 1;
      case hash_kind::sha512:
        break;
      }
      return ::CC_SHA512_Init(&sha512_) == 1;
    }
  }
  [[nodiscard]] bool begin_keyed(hash_kind kind, span<const std::byte> key) noexcept {
    keyed_ = true;
    RELOCO_UNSAFE("key is read for its size") {
      ::CCHmacInit(&mac_,
                   hash_choice(kind, ::kCCHmacAlgSHA1, ::kCCHmacAlgSHA256, ::kCCHmacAlgSHA384, ::kCCHmacAlgSHA512),
                   key.data(), key.size());
    }
    return true;
  }
  [[nodiscard]] bool update(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("a begun context, and data, which fits in 32 bits, is read for its size") {
      if (keyed_) {
        ::CCHmacUpdate(&mac_, data.data(), data.size());
        return true;
      }
      const auto size = static_cast<::CC_LONG>(data.size());
      switch (kind_) {
      case hash_kind::sha1:
        return ::CC_SHA1_Update(&sha1_, data.data(), size) == 1;
      case hash_kind::sha256:
        return ::CC_SHA256_Update(&sha256_, data.data(), size) == 1;
      case hash_kind::sha384:
        return ::CC_SHA384_Update(&sha512_, data.data(), size) == 1;
      case hash_kind::sha512:
        break;
      }
      return ::CC_SHA512_Update(&sha512_, data.data(), size) == 1;
    }
  }
  [[nodiscard]] bool finish(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("a begun context, and out has the size of its hash") {
      if (keyed_) {
        ::CCHmacFinal(&mac_, out.data());
        return true;
      }
      auto *const bytes = reinterpret_cast<unsigned char *>(out.data());
      switch (kind_) {
      case hash_kind::sha1:
        return ::CC_SHA1_Final(bytes, &sha1_) == 1;
      case hash_kind::sha256:
        return ::CC_SHA256_Final(bytes, &sha256_) == 1;
      case hash_kind::sha384:
        return ::CC_SHA384_Final(bytes, &sha512_) == 1;
      case hash_kind::sha512:
        break;
      }
      return ::CC_SHA512_Final(bytes, &sha512_) == 1;
    }
  }

private:
  ::CC_SHA1_CTX sha1_{};
  ::CC_SHA256_CTX sha256_{};
  ::CC_SHA512_CTX sha512_{}; // for SHA-384 too
  ::CCHmacContext mac_{};
  hash_kind kind_{hash_kind::sha256};
  bool keyed_{false};
};

} // namespace reloco::detail
