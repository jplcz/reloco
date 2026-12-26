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
    secure_wipe(mac_);
  }

  [[nodiscard]] bool begin(hash_kind kind) noexcept {
    kind_ = kind;
    RELOCO_UNSAFE("the contexts are members of the types the functions take") {
      return (kind == hash_kind::sha1 ? ::CC_SHA1_Init(&sha1_) : ::CC_SHA256_Init(&sha256_)) == 1;
    }
  }
  [[nodiscard]] bool begin_keyed(hash_kind kind, span<const std::byte> key) noexcept {
    keyed_ = true;
    RELOCO_UNSAFE("key is read for its size") {
      ::CCHmacInit(&mac_, kind == hash_kind::sha1 ? ::kCCHmacAlgSHA1 : ::kCCHmacAlgSHA256, key.data(), key.size());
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
      return (kind_ == hash_kind::sha1 ? ::CC_SHA1_Update(&sha1_, data.data(), size)
                                       : ::CC_SHA256_Update(&sha256_, data.data(), size)) == 1;
    }
  }
  [[nodiscard]] bool finish(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("a begun context, and out has the size of its hash") {
      if (keyed_) {
        ::CCHmacFinal(&mac_, out.data());
        return true;
      }
      auto *const bytes = reinterpret_cast<unsigned char *>(out.data());
      return (kind_ == hash_kind::sha1 ? ::CC_SHA1_Final(bytes, &sha1_) : ::CC_SHA256_Final(bytes, &sha256_)) == 1;
    }
  }

private:
  ::CC_SHA1_CTX sha1_{};
  ::CC_SHA256_CTX sha256_{};
  ::CCHmacContext mac_{};
  hash_kind kind_{hash_kind::sha256};
  bool keyed_{false};
};

} // namespace reloco::detail
