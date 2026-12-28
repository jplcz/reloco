// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rsa_cng.hpp
 * @brief Windows CNG (bcrypt.dll) behind `rsa.hpp`. */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "rsa_kind.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <bcrypt.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class cng_rsa_engine {
public:
  static constexpr const char *name = "Windows CNG";
  static constexpr bool verifies = true;

  cng_rsa_engine() noexcept = default;
  cng_rsa_engine(const cng_rsa_engine &) = delete;
  cng_rsa_engine &operator=(const cng_rsa_engine &) = delete;
  ~cng_rsa_engine() { drop(); }

  [[nodiscard]] bool verify(const rsa_question &q) noexcept {
    drop();
    size_ = 0;
    put(BCRYPT_RSAPUBLIC_MAGIC);
    put(8U * q.modulus.size());
    put(q.exponent.size());
    put(q.modulus.size());
    put(0); // the primes, which are not public
    put(0);
    put(q.exponent);
    put(q.modulus);
    const LPCWSTR hash = hash_choice<LPCWSTR>(q.hash, BCRYPT_SHA1_ALGORITHM, BCRYPT_SHA256_ALGORITHM,
                                              BCRYPT_SHA384_ALGORITHM, BCRYPT_SHA512_ALGORITHM);
    RELOCO_UNSAFE("the handles are written on success only, and closed by drop; the system only reads the buffers, for "
                  "their sizes") {
      ::BCRYPT_PKCS1_PADDING_INFO pkcs1{hash};
      ::BCRYPT_PSS_PADDING_INFO pss{hash, static_cast<ULONG>(q.digest.size())};
      const bool is_pss = q.padding == rsa_padding::pss;
      return ::BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_RSA_ALGORITHM, nullptr, 0) >= 0 &&
             ::BCryptImportKeyPair(algorithm_, nullptr, BCRYPT_RSAPUBLIC_BLOB, &key_, blob_.data(),
                                   static_cast<ULONG>(size_), 0) >= 0 &&
             ::BCryptVerifySignature(key_, is_pss ? static_cast<void *>(&pss) : static_cast<void *>(&pkcs1),
                                     writable(q.digest), static_cast<ULONG>(q.digest.size()), writable(q.signature),
                                     static_cast<ULONG>(q.signature.size()),
                                     is_pss ? BCRYPT_PAD_PSS : BCRYPT_PAD_PKCS1) >= 0;
    }
  }

private:
  void put(std::size_t v) noexcept {
    for (std::size_t i = 0; i < 4; ++i) {
      blob_[size_++] = static_cast<UCHAR>(v >> (8U * i) & 0xFFU);
    }
  }
  void put(span<const std::byte> v) noexcept {
    for (const std::byte b : v) {
      blob_[size_++] = std::to_integer<UCHAR>(b);
    }
  }
  void drop() noexcept {
    RELOCO_UNSAFE("each is null or what its function opened, closed here only, the key before its algorithm") {
      if (key_ != nullptr) {
        (void)::BCryptDestroyKey(key_);
      }
      if (algorithm_ != nullptr) {
        (void)::BCryptCloseAlgorithmProvider(algorithm_, 0);
      }
    }
    key_ = nullptr;
    algorithm_ = nullptr;
  }
  RELOCO_UNSAFE("for functions that only read what they take by PUCHAR")
  [[nodiscard]] static PUCHAR writable(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("this function's contract") {
      return const_cast<PUCHAR>(reinterpret_cast<const UCHAR *>(data.data()));
    }
  }

  static_assert(sizeof(::BCRYPT_RSAKEY_BLOB) == 24);
  array<UCHAR, 24 + 4 + rsa_max_bytes> blob_{};
  std::size_t size_{0};
  BCRYPT_ALG_HANDLE algorithm_{nullptr};
  BCRYPT_KEY_HANDLE key_{nullptr};
};

} // namespace reloco::detail
