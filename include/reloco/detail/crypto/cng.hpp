// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cng.hpp
 * @brief Windows CNG (bcrypt.dll) behind `digest.hpp`. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "hash_kind.hpp"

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

class cng_engine {
public:
  static constexpr const char *name = "Windows CNG";
  cng_engine() noexcept = default;
  cng_engine(const cng_engine &) = delete;
  cng_engine &operator=(const cng_engine &) = delete;
  ~cng_engine() {
    RELOCO_UNSAFE("each is null or what its function opened, closed here only, the hash before its algorithm") {
      if (hash_ != nullptr) {
        (void)::BCryptDestroyHash(hash_);
      }
      if (algorithm_ != nullptr) {
        (void)::BCryptCloseAlgorithmProvider(algorithm_, 0);
      }
    }
  }

  [[nodiscard]] bool begin(hash_kind kind) noexcept { return open(kind, {}, 0); }
  [[nodiscard]] bool begin_keyed(hash_kind kind, span<const std::byte> key) noexcept {
    return open(kind, key, BCRYPT_ALG_HANDLE_HMAC_FLAG);
  }
  [[nodiscard]] bool update(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("hash_ is open, and data, which fits in 32 bits, is only read, for its size") {
      return ::BCryptHashData(hash_, writable(data), static_cast<ULONG>(data.size()), 0) >= 0;
    }
  }
  [[nodiscard]] bool finish(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("hash_ is open, and out has the size of its hash") {
      return ::BCryptFinishHash(hash_, reinterpret_cast<PUCHAR>(out.data()), static_cast<ULONG>(out.size()), 0) >= 0;
    }
  }

private:
  [[nodiscard]] bool open(hash_kind kind, span<const std::byte> key, ULONG flags) noexcept {
    RELOCO_UNSAFE("the handles are written on success only; the system allocates the hash's state, and only reads "
                  "key, for its size") {
      return ::BCryptOpenAlgorithmProvider(&algorithm_,
                                           hash_choice<LPCWSTR>(kind, BCRYPT_SHA1_ALGORITHM, BCRYPT_SHA256_ALGORITHM,
                                                                BCRYPT_SHA384_ALGORITHM, BCRYPT_SHA512_ALGORITHM),
                                           nullptr, flags) >= 0 &&
             ::BCryptCreateHash(algorithm_, &hash_, nullptr, 0, writable(key), static_cast<ULONG>(key.size()), 0) >= 0;
    }
  }
  RELOCO_UNSAFE("for functions that only read what they take by PUCHAR")
  [[nodiscard]] static PUCHAR writable(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("this function's contract") {
      return const_cast<PUCHAR>(reinterpret_cast<const UCHAR *>(data.data()));
    }
  }

  BCRYPT_ALG_HANDLE algorithm_{nullptr};
  BCRYPT_HASH_HANDLE hash_{nullptr};
};

} // namespace reloco::detail
