// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xts_cng.hpp
 * @brief Windows CNG (bcrypt.dll) behind `xts.hpp`. Its own XTS came late, and counts sectors its own way: this uses
 * AES-ECB. */

#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"

#include "xts_blocks.hpp"
#include "xts_kind.hpp"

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

class cng_aes_blocks {
public:
  static constexpr const char *name = "Windows CNG";

  cng_aes_blocks() noexcept = default;
  cng_aes_blocks(const cng_aes_blocks &) = delete;
  cng_aes_blocks &operator=(const cng_aes_blocks &) = delete;
  ~cng_aes_blocks() {
    RELOCO_UNSAFE("each is null or what its function opened, closed here only, the keys before their algorithm") {
      if (data_ != nullptr) {
        (void)::BCryptDestroyKey(data_);
      }
      if (tweak_ != nullptr) {
        (void)::BCryptDestroyKey(tweak_);
      }
      if (algorithm_ != nullptr) {
        (void)::BCryptCloseAlgorithmProvider(algorithm_, 0);
      }
    }
  }

  [[nodiscard]] bool begin(span<const std::byte> data_key, span<const std::byte> tweak_key) noexcept {
    RELOCO_UNSAFE("the handles are written on success only; the system allocates the keys' state, and only reads the "
                  "name of the mode and the keys, for their sizes") {
      return ::BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_AES_ALGORITHM, nullptr, 0) >= 0 &&
             ::BCryptSetProperty(algorithm_, BCRYPT_CHAINING_MODE,
                                 reinterpret_cast<PUCHAR>(const_cast<wchar_t *>(BCRYPT_CHAIN_MODE_ECB)),
                                 sizeof(BCRYPT_CHAIN_MODE_ECB), 0) >= 0 &&
             ::BCryptGenerateSymmetricKey(algorithm_, &data_, nullptr, 0, readable(data_key),
                                          static_cast<ULONG>(data_key.size()), 0) >= 0 &&
             ::BCryptGenerateSymmetricKey(algorithm_, &tweak_, nullptr, 0, readable(tweak_key),
                                          static_cast<ULONG>(tweak_key.size()), 0) >= 0;
    }
  }
  [[nodiscard]] bool encrypt_tweak(xts_tweak &tweak) noexcept { return run(tweak_, true, tweak.as_span()); }
  [[nodiscard]] bool blocks(bool encrypting, span<std::byte> data) noexcept { return run(data_, encrypting, data); }

private:
  [[nodiscard]] static bool run(BCRYPT_KEY_HANDLE key, bool encrypting, span<std::byte> data) noexcept {
    RELOCO_UNSAFE("key is open, the size fits in 32 bits, and the system works in place") {
      ULONG written = 0;
      auto *const at = reinterpret_cast<PUCHAR>(data.data());
      const auto size = static_cast<ULONG>(data.size());
      return (encrypting ? ::BCryptEncrypt(key, at, size, nullptr, nullptr, 0, at, size, &written, 0)
                         : ::BCryptDecrypt(key, at, size, nullptr, nullptr, 0, at, size, &written, 0)) >= 0 &&
             written == size;
    }
  }
  RELOCO_UNSAFE("for a function that only reads what it takes by PUCHAR")
  [[nodiscard]] static PUCHAR readable(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("this function's contract") {
      return const_cast<PUCHAR>(reinterpret_cast<const UCHAR *>(data.data()));
    }
  }

  BCRYPT_ALG_HANDLE algorithm_{nullptr};
  BCRYPT_KEY_HANDLE data_{nullptr};
  BCRYPT_KEY_HANDLE tweak_{nullptr};
};
using cng_xts_engine = xts_over_blocks<cng_aes_blocks>;

} // namespace reloco::detail
