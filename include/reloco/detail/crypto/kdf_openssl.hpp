// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kdf_openssl.hpp
 * @brief OpenSSL 1.1.0 or later behind `password.hpp`. */

#include "../../array.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "kdf_parameters.hpp"

#include <openssl/evp.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class openssl_kdf_engine {
public:
  static constexpr const char *name = "OpenSSL";
  static constexpr bool has_scrypt = true;
  static constexpr bool needs_work = false;

  [[nodiscard]] static bool pbkdf2_sha256(span<const std::byte> password, span<const std::byte> salt,
                                          std::uint32_t iterations, span<std::byte> out) noexcept {
    // A pointer is needed also where the length is 0: otherwise some versions refuse it, or ask for the length again.
    const array<std::byte, 1> empty{};
    const span<const std::byte> key = password.empty() ? empty.as_span().first(0) : password;
    RELOCO_UNSAFE("each buffer goes with its size, which fits an int") {
      return ::PKCS5_PBKDF2_HMAC(reinterpret_cast<const char *>(key.data()), static_cast<int>(key.size()),
                                 reinterpret_cast<const unsigned char *>(salt.data()), static_cast<int>(salt.size()),
                                 static_cast<int>(iterations), ::EVP_sha256(), static_cast<int>(out.size()),
                                 reinterpret_cast<unsigned char *>(out.data())) == 1;
    }
  }
  [[nodiscard]] static bool scrypt(span<const std::byte> password, span<const std::byte> salt,
                                   const scrypt_parameters &p, span<std::byte> out, span<std::byte> /*work*/) noexcept {
    const array<std::byte, 1> empty{};
    const span<const std::byte> key = password.empty() ? empty.as_span().first(0) : password;
    // It wants to know how much memory it may take: what these parameters need, and a little for itself.
    const std::uint64_t memory = std::uint64_t{128} * p.r * (p.n + p.p + 2) + 4096;
    RELOCO_UNSAFE("each buffer goes with its size") {
      return ::EVP_PBE_scrypt(reinterpret_cast<const char *>(key.data()), key.size(),
                              reinterpret_cast<const unsigned char *>(salt.data()), salt.size(), p.n, p.r, p.p, memory,
                              reinterpret_cast<unsigned char *>(out.data()), out.size()) == 1;
    }
  }
};

} // namespace reloco::detail
