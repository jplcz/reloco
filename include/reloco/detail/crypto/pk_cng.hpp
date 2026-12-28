// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pk_cng.hpp
 * @brief Windows CNG (bcrypt.dll) behind `signature.hpp`: it checks signatures of P-256. It cannot sign, as CNG wants
 * the public key along with the secret one; the curves of 25519 are not here. */

#include "../../array.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "pk_kind.hpp"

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

template <pk_kind Kind> class cng_pk_engine {
public:
  static constexpr const char *name = "Windows CNG";
  static constexpr bool verifies = is_ecdsa(Kind);
  static constexpr bool signs = false;

  cng_pk_engine() noexcept = default;
  cng_pk_engine(const cng_pk_engine &) = delete;
  cng_pk_engine &operator=(const cng_pk_engine &) = delete;
  ~cng_pk_engine() { drop(); }

  [[nodiscard]] bool verify(span<const std::byte> key, span<const std::byte> message,
                            span<const std::byte> signature) noexcept {
    drop();
    if (key[0] != std::byte{4}) {
      return false;
    }
    array<UCHAR, sizeof(BCRYPT_ECCKEY_BLOB) + 2U * half> blob{};
    put(blob.as_span().first(4), p384 ? BCRYPT_ECDSA_PUBLIC_P384_MAGIC : BCRYPT_ECDSA_PUBLIC_P256_MAGIC);
    put(blob.as_span().subspan(4, 4), static_cast<ULONG>(half));
    for (std::size_t i = 0; i < 2U * half; ++i) {
      blob[sizeof(BCRYPT_ECCKEY_BLOB) + i] = std::to_integer<UCHAR>(key[1U + i]);
    }
    RELOCO_UNSAFE("the handles are written on success only; the system checks the point, and only reads the buffers, "
                  "for their sizes") {
      return ::BCryptOpenAlgorithmProvider(
                 &algorithm_, p384 ? BCRYPT_ECDSA_P384_ALGORITHM : BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) >= 0 &&
             ::BCryptImportKeyPair(algorithm_, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key_, blob.data(),
                                   static_cast<ULONG>(blob.size()), 0) >= 0 &&
             ::BCryptVerifySignature(key_, nullptr, writable(message), static_cast<ULONG>(message.size()),
                                     writable(signature), static_cast<ULONG>(signature.size()), 0) >= 0;
    }
  }

private:
  static constexpr bool p384 = Kind == pk_kind::ecdsa_p384;
  static constexpr std::size_t half = pk_secret_size(Kind); // of a point

  static void put(span<UCHAR> out, ULONG v) noexcept {
    for (std::size_t i = 0; i < 4; ++i) {
      out[i] = static_cast<UCHAR>(v >> (8U * i) & 0xFFU);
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

  BCRYPT_ALG_HANDLE algorithm_{nullptr};
  BCRYPT_KEY_HANDLE key_{nullptr};
};

} // namespace reloco::detail
