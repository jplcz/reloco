// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kdf_cng.hpp
 * @brief Windows CNG (bcrypt.dll), which has no scrypt, behind `password.hpp`. */

#include "../../array.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "kdf_parameters.hpp"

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

class cng_kdf_engine {
public:
  static constexpr const char *name = "Windows CNG";
  static constexpr bool has_scrypt = false;
  static constexpr bool needs_work = false;

  [[nodiscard]] static bool pbkdf2_sha256(span<const std::byte> password, span<const std::byte> salt,
                                          std::uint32_t iterations, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("each buffer goes with its size, and what is opened is closed; the inputs are only read") {
      ::BCRYPT_ALG_HANDLE hmac = nullptr;
      if (::BCryptOpenAlgorithmProvider(&hmac, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0) {
        return false;
      }
      const auto bytes = [](span<const std::byte> s) {
        return const_cast<PUCHAR>(reinterpret_cast<const UCHAR *>(s.data()));
      };
      const bool ok =
          ::BCryptDeriveKeyPBKDF2(hmac, bytes(password), static_cast<ULONG>(password.size()), bytes(salt),
                                  static_cast<ULONG>(salt.size()), iterations, reinterpret_cast<PUCHAR>(out.data()),
                                  static_cast<ULONG>(out.size()), 0) >= 0;
      (void)::BCryptCloseAlgorithmProvider(hmac, 0);
      return ok;
    }
  }
  [[nodiscard]] static bool scrypt(span<const std::byte> /*password*/, span<const std::byte> /*salt*/,
                                   const scrypt_parameters & /*p*/, span<std::byte> /*out*/,
                                   span<std::byte> /*work*/) noexcept {
    return false;
  }
};

} // namespace reloco::detail
