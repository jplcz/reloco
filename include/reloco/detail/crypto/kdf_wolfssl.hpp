// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kdf_wolfssl.hpp
 * @brief wolfSSL (wolfCrypt) behind `password.hpp`. */

#include "../../array.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "kdf_parameters.hpp"

#include <wolfssl/options.h>

#include <wolfssl/wolfcrypt/hash.h>
#include <wolfssl/wolfcrypt/pwdbased.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

#if defined(HAVE_SCRYPT)
inline constexpr bool wolfssl_has_scrypt = true;
#else
inline constexpr bool wolfssl_has_scrypt = false; // it was built without
#endif

class wolfssl_kdf_engine {
public:
  static constexpr const char *name = "wolfSSL";
  static constexpr bool has_scrypt = wolfssl_has_scrypt;
  static constexpr bool needs_work = false;

  [[nodiscard]] static bool pbkdf2_sha256(span<const std::byte> password, span<const std::byte> salt,
                                          std::uint32_t iterations, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("each buffer goes with its size, which fits an int") {
      return ::wc_PBKDF2(reinterpret_cast<byte *>(out.data()), reinterpret_cast<const byte *>(password.data()),
                         static_cast<int>(password.size()), reinterpret_cast<const byte *>(salt.data()),
                         static_cast<int>(salt.size()), static_cast<int>(iterations), static_cast<int>(out.size()),
                         WC_SHA256) == 0;
    }
  }
  [[nodiscard]] static bool scrypt(span<const std::byte> password, span<const std::byte> salt,
                                   const scrypt_parameters &p, span<std::byte> out, span<std::byte> /*work*/) noexcept {
#if defined(HAVE_SCRYPT)
    int cost = 0;
    while ((std::uint64_t{1} << static_cast<unsigned>(cost)) < p.n) {
      ++cost;
    }
    RELOCO_UNSAFE("each buffer goes with its size, which fits an int") {
      return ::wc_scrypt(reinterpret_cast<byte *>(out.data()), reinterpret_cast<const byte *>(password.data()),
                         static_cast<int>(password.size()), reinterpret_cast<const byte *>(salt.data()),
                         static_cast<int>(salt.size()), cost, static_cast<int>(p.r), static_cast<int>(p.p),
                         static_cast<int>(out.size())) == 0;
    }
#else
    (void)password;
    (void)salt;
    (void)p;
    (void)out;
    return false;
#endif
  }
};

} // namespace reloco::detail
