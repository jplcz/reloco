// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file aead_cng.hpp
 * @brief Windows CNG (bcrypt.dll) behind `aead.hpp`. ChaCha20-Poly1305 needs Windows 11 or Server 2022. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "aead_kind.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <bcrypt.h>

#include <cstddef>

namespace reloco::detail {

/** An empty message still needs a buffer: without one, CNG only tells the size, and takes any tag for a good one. */
class cng_aead_engine {
public:
  static constexpr const char *name = "Windows CNG";
  [[nodiscard]] static constexpr bool supports(aead_kind) noexcept { return true; }

  cng_aead_engine() noexcept = default;
  cng_aead_engine(const cng_aead_engine &) = delete;
  cng_aead_engine &operator=(const cng_aead_engine &) = delete;
  ~cng_aead_engine() {
    RELOCO_UNSAFE("each is null or what its function opened, closed here only, the key before its algorithm") {
      if (key_ != nullptr) {
        (void)::BCryptDestroyKey(key_);
      }
      if (algorithm_ != nullptr) {
        (void)::BCryptCloseAlgorithmProvider(algorithm_, 0);
      }
    }
  }

  [[nodiscard]] bool begin(aead_kind kind, span<const std::byte> key) noexcept {
    RELOCO_UNSAFE("the handles are written on success only; the system allocates the key's state, and only reads the "
                  "name of the mode and the key, for their sizes") {
      if (kind == aead_kind::chacha20_poly1305) {
        if (::BCryptOpenAlgorithmProvider(&algorithm_, L"CHACHA20_POLY1305", nullptr, 0) < 0) {
          return false;
        }
      } else if (::BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0 ||
                 ::BCryptSetProperty(algorithm_, BCRYPT_CHAINING_MODE,
                                     reinterpret_cast<PUCHAR>(const_cast<wchar_t *>(BCRYPT_CHAIN_MODE_GCM)),
                                     sizeof(BCRYPT_CHAIN_MODE_GCM), 0) < 0) {
        return false;
      }
      return ::BCryptGenerateSymmetricKey(algorithm_, &key_, nullptr, 0, writable(key), static_cast<ULONG>(key.size()),
                                          0) >= 0;
    }
  }
  [[nodiscard]] bool seal(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<std::byte> tag) noexcept {
    RELOCO_UNSAFE("key_ is open, every size fits in 32 bits, and the system works in place") {
      BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO about = info(nonce, with, tag);
      ULONG written = 0;
      UCHAR none = 0;
      PUCHAR const at = data.empty() ? &none : reinterpret_cast<PUCHAR>(data.data()); // see the class
      const auto size = static_cast<ULONG>(data.size());
      return ::BCryptEncrypt(key_, at, size, &about, nullptr, 0, at, size, &written, 0) >= 0 && written == size;
    }
  }
  [[nodiscard]] bool open(span<const std::byte> nonce, span<const std::byte> with, span<std::byte> data,
                          span<const std::byte> tag) noexcept {
    RELOCO_UNSAFE("key_ is open, every size fits in 32 bits, the system works in place, and only reads the tag") {
      BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO about = info(nonce, with, tag);
      ULONG written = 0;
      UCHAR none = 0;
      PUCHAR const at = data.empty() ? &none : reinterpret_cast<PUCHAR>(data.data()); // see the class
      const auto size = static_cast<ULONG>(data.size());
      return ::BCryptDecrypt(key_, at, size, &about, nullptr, 0, at, size, &written, 0) >= 0 && written == size;
    }
  }

private:
  RELOCO_UNSAFE("the result is used while the spans live, and only seal has the tag written")
  [[nodiscard]] static BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO
  info(span<const std::byte> nonce, span<const std::byte> with, span<const std::byte> tag) noexcept {
    RELOCO_UNSAFE("this function's contract") {
      BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO out;
      BCRYPT_INIT_AUTH_MODE_INFO(out);
      out.pbNonce = writable(nonce);
      out.cbNonce = static_cast<ULONG>(nonce.size());
      out.pbAuthData = with.empty() ? nullptr : writable(with);
      out.cbAuthData = static_cast<ULONG>(with.size());
      out.pbTag = writable(tag);
      out.cbTag = static_cast<ULONG>(tag.size());
      return out;
    }
  }
  RELOCO_UNSAFE("for functions that only read what they take by PUCHAR, or were given a writable span")
  [[nodiscard]] static PUCHAR writable(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("this function's contract") {
      return const_cast<PUCHAR>(reinterpret_cast<const UCHAR *>(data.data()));
    }
  }

  BCRYPT_ALG_HANDLE algorithm_{nullptr};
  BCRYPT_KEY_HANDLE key_{nullptr};
};

} // namespace reloco::detail
