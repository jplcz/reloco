// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xts_wolfssl.hpp
 * @brief wolfSSL (wolfCrypt) behind `xts.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"

#include "xts_kind.hpp"

#include <wolfssl/options.h>

#include <wolfssl/wolfcrypt/aes.h>

#include <cstddef>

namespace reloco::detail {

#if defined(WOLFSSL_AES_XTS)
class wolfssl_xts_engine {
public:
  static constexpr const char *name = "wolfSSL";
  static constexpr bool supported = true;

  wolfssl_xts_engine() noexcept = default;
  wolfssl_xts_engine(const wolfssl_xts_engine &) = delete;
  wolfssl_xts_engine &operator=(const wolfssl_xts_engine &) = delete;
  ~wolfssl_xts_engine() {
    RELOCO_UNSAFE("those that begin initialized, freed and wiped here only") {
      if (encrypts_) {
        (void)::wc_AesXtsFree(&encrypt_);
      }
      if (decrypts_) {
        (void)::wc_AesXtsFree(&decrypt_);
      }
    }
  }

  [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
    const auto size = static_cast<::word32>(key.size());
    RELOCO_UNSAFE("members, which do not move; key is read for its size") {
      encrypts_ = ::wc_AesXtsSetKey(&encrypt_, bytes(key), size, AES_ENCRYPTION, nullptr, INVALID_DEVID) == 0;
      decrypts_ = ::wc_AesXtsSetKey(&decrypt_, bytes(key), size, AES_DECRYPTION, nullptr, INVALID_DEVID) == 0;
    }
    return encrypts_ && decrypts_;
  }
  [[nodiscard]] bool crypt(bool encrypting, const xts_tweak &tweak, span<std::byte> data) noexcept {
    RELOCO_UNSAFE("a context with its key; data is read and written for its size, and may be the same place") {
      auto *const at = reinterpret_cast<unsigned char *>(data.data());
      const auto size = static_cast<::word32>(data.size());
      return (encrypting ? ::wc_AesXtsEncrypt(&encrypt_, at, at, size, bytes(tweak.as_span()), 16)
                         : ::wc_AesXtsDecrypt(&decrypt_, at, at, size, bytes(tweak.as_span()), 16)) == 0;
    }
  }

private:
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }

  ::XtsAes encrypt_{};
  ::XtsAes decrypt_{};
  bool encrypts_{false};
  bool decrypts_{false};
};
#else
/** @brief The library was built without WOLFSSL_AES_XTS. */
struct wolfssl_xts_engine {
  static constexpr const char *name = "wolfSSL";
  static constexpr bool supported = false;
  [[nodiscard]] bool begin(span<const std::byte>) noexcept { return false; }
  [[nodiscard]] bool crypt(bool, const xts_tweak &, span<std::byte>) noexcept { return false; }
};
#endif

} // namespace reloco::detail
