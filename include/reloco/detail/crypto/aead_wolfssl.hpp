// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file aead_wolfssl.hpp
 * @brief wolfSSL (wolfCrypt) behind `aead.hpp`. */

#include "../../array.hpp"
#include "../../lifetime.hpp"
#include "../../secure_wipe.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "aead_kind.hpp"

#include <wolfssl/options.h>

#include <wolfssl/wolfcrypt/aes.h>
#if defined(HAVE_CHACHA) && defined(HAVE_POLY1305)
#include <wolfssl/wolfcrypt/chacha20_poly1305.h>
#endif

#include <cstddef>

namespace reloco::detail {

class wolfssl_aead_engine {
public:
  static constexpr const char *name = "wolfSSL";
  [[nodiscard]] static constexpr bool supports([[maybe_unused]] aead_kind kind) noexcept {
#if defined(HAVE_CHACHA) && defined(HAVE_POLY1305)
    return true;
#else
    return kind != aead_kind::chacha20_poly1305;
#endif
  }

  wolfssl_aead_engine() noexcept = default;
  wolfssl_aead_engine(const wolfssl_aead_engine &) = delete;
  wolfssl_aead_engine &operator=(const wolfssl_aead_engine &) = delete;
  ~wolfssl_aead_engine() {
    if (begun_) {
      RELOCO_UNSAFE("begin initialized it, and it is freed here only") { ::wc_AesFree(&aes_); }
    }
    secure_wipe(key_);
  }

  [[nodiscard]] bool begin(aead_kind kind, span<const std::byte> key) noexcept {
    chacha_ = kind == aead_kind::chacha20_poly1305;
    if (chacha_) {
      key_.as_span().copy_from(key);
      return supports(kind);
    }
    RELOCO_UNSAFE("aes_ is a member, which does not move, and key is read for its size") {
      begun_ = ::wc_AesInit(&aes_, nullptr, INVALID_DEVID) == 0;
      return begun_ && ::wc_AesGcmSetKey(&aes_, bytes(key), static_cast<::word32>(key.size())) == 0;
    }
  }
  [[nodiscard]] bool seal(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<std::byte> tag) noexcept {
    RELOCO_UNSAFE("sizes fit in 32 bits, and are those of the buffers; the ciphers work in place") {
      ::byte none = 0;
      auto *const at = data.empty() ? &none : reinterpret_cast<::byte *>(data.data());
      const auto size = static_cast<::word32>(data.size());
      const auto with_size = static_cast<::word32>(with.size());
      auto *const out = reinterpret_cast<::byte *>(tag.data());
#if defined(HAVE_CHACHA) && defined(HAVE_POLY1305)
      if (chacha_) {
        return ::wc_ChaCha20Poly1305_Encrypt(bytes(key_.as_span()), bytes(nonce), bytes(with), with_size, at, size, at,
                                             out) == 0;
      }
#endif
      return ::wc_AesGcmEncrypt(&aes_, at, at, size, bytes(nonce), static_cast<::word32>(nonce.size()), out,
                                static_cast<::word32>(tag.size()), bytes(with), with_size) == 0;
    }
  }
  [[nodiscard]] bool open(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<const std::byte> tag) noexcept {
    RELOCO_UNSAFE("sizes fit in 32 bits, and are those of the buffers; the ciphers work in place") {
      ::byte none = 0;
      auto *const at = data.empty() ? &none : reinterpret_cast<::byte *>(data.data());
      const auto size = static_cast<::word32>(data.size());
      const auto with_size = static_cast<::word32>(with.size());
#if defined(HAVE_CHACHA) && defined(HAVE_POLY1305)
      if (chacha_) {
        return ::wc_ChaCha20Poly1305_Decrypt(bytes(key_.as_span()), bytes(nonce), bytes(with), with_size, at, size,
                                             bytes(tag), at) == 0;
      }
#endif
      return ::wc_AesGcmDecrypt(&aes_, at, at, size, bytes(nonce), static_cast<::word32>(nonce.size()), bytes(tag),
                                static_cast<::word32>(tag.size()), bytes(with), with_size) == 0;
    }
  }

private:
  [[nodiscard]] static const ::byte *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const ::byte *>(v.data()); }
  }

  ::Aes aes_{};
  array<std::byte, 32> key_{};
  bool chacha_{false};
  bool begun_{false};
};

} // namespace reloco::detail
