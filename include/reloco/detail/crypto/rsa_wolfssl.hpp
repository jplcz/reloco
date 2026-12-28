// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rsa_wolfssl.hpp
 * @brief wolfSSL (wolfCrypt) behind `rsa.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "rsa_kind.hpp"

#include <wolfssl/options.h>

#include <wolfssl/wolfcrypt/hash.h>
#include <wolfssl/wolfcrypt/rsa.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

#if !defined(NO_RSA) && defined(WC_RSA_PSS)
inline constexpr bool wolfssl_has_rsa = true;
#else
inline constexpr bool wolfssl_has_rsa = false; // it was built without
#endif

class wolfssl_rsa_engine {
public:
  static constexpr const char *name = "wolfSSL";
  static constexpr bool verifies = wolfssl_has_rsa;

  wolfssl_rsa_engine() noexcept = default;
  wolfssl_rsa_engine(const wolfssl_rsa_engine &) = delete;
  wolfssl_rsa_engine &operator=(const wolfssl_rsa_engine &) = delete;
  ~wolfssl_rsa_engine() { drop(); }

  [[nodiscard]] bool verify(const rsa_question &q) noexcept {
    drop();
#if !defined(NO_RSA) && defined(WC_RSA_PSS)
    const auto size = static_cast<::word32>(q.signature.size());
    const auto digest_size = static_cast<::word32>(q.digest.size());
    RELOCO_UNSAFE("every buffer is used for its size; the key is freed by drop") {
      made_ = ::wc_InitRsaKey(&key_, nullptr) == 0;
      if (!made_ ||
          ::wc_RsaPublicKeyDecodeRaw(bytes(q.modulus), static_cast<::word32>(q.modulus.size()), bytes(q.exponent),
                                     static_cast<::word32>(q.exponent.size()), &key_) != 0) {
        return false;
      }
      if (q.padding == rsa_padding::pss) {
        const auto hash = hash_choice(q.hash, ::WC_HASH_TYPE_SHA, ::WC_HASH_TYPE_SHA256, ::WC_HASH_TYPE_SHA384,
                                      ::WC_HASH_TYPE_SHA512);
        return ::wc_RsaPSS_VerifyCheck(bytes(q.signature), size, work_.data(), static_cast<::word32>(work_.size()),
                                       bytes(q.digest), digest_size, hash,
                                       hash_choice<int>(q.hash, 0, WC_MGF1SHA256, WC_MGF1SHA384, WC_MGF1SHA512),
                                       &key_) > 0;
      }
      const int got =
          ::wc_RsaSSL_Verify(bytes(q.signature), size, work_.data(), static_cast<::word32>(work_.size()), &key_);
      const auto head = rsa_digest_head(q.hash);
      if (got < 0 || static_cast<std::size_t>(got) != head.size() + q.digest.size()) {
        return false;
      }
      unsigned different = 0;
      for (std::size_t i = 0; i < static_cast<std::size_t>(got); ++i) {
        different |= static_cast<unsigned>(work_[i]) ^
                     (i < head.size() ? head[i] : std::to_integer<unsigned>(q.digest[i - head.size()]));
      }
      return different == 0;
    }
#else
    (void)q;
    return false;
#endif
  }

private:
  void drop() noexcept {
#if !defined(NO_RSA) && defined(WC_RSA_PSS)
    if (made_) {
      RELOCO_UNSAFE("it was initialized, and is freed once") { (void)::wc_FreeRsaKey(&key_); }
      made_ = false;
    }
#endif
  }
  [[nodiscard]] static const ::byte *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const ::byte *>(v.data()); }
  }

#if !defined(NO_RSA) && defined(WC_RSA_PSS)
  ::RsaKey key_{};
#endif
  array<::byte, rsa_max_bytes> work_{};
  bool made_{false};
};

} // namespace reloco::detail
