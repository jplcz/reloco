// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kdf_mbedtls.hpp
 * @brief The PKCS #5 functions of Mbed TLS 2 and 3, which have no scrypt, behind `password.hpp`. */

#include "../../array.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "kdf_parameters.hpp"

#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/version.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class mbedtls_kdf_engine {
public:
  static constexpr const char *name = "Mbed TLS";
  static constexpr bool has_scrypt = false;
  static constexpr bool needs_work = false;

  [[nodiscard]] static bool pbkdf2_sha256(span<const std::byte> password, span<const std::byte> salt,
                                          std::uint32_t iterations, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("each buffer goes with its size; the context is freed on every way out") {
      const auto *const key = reinterpret_cast<const unsigned char *>(password.data());
      const auto *const with = reinterpret_cast<const unsigned char *>(salt.data());
      auto *const to = reinterpret_cast<unsigned char *>(out.data());
      const auto size = static_cast<std::uint32_t>(out.size());
#if MBEDTLS_VERSION_NUMBER >= 0x03030000
      return ::mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, key, password.size(), with, salt.size(), iterations,
                                             size, to) == 0;
#else
      ::mbedtls_md_context_t context;
      ::mbedtls_md_init(&context);
      const bool ok =
          ::mbedtls_md_setup(&context, ::mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1) == 0 &&
          ::mbedtls_pkcs5_pbkdf2_hmac(&context, key, password.size(), with, salt.size(), iterations, size, to) == 0;
      ::mbedtls_md_free(&context);
      return ok;
#endif
    }
  }
  [[nodiscard]] static bool scrypt(span<const std::byte> /*password*/, span<const std::byte> /*salt*/,
                                   const scrypt_parameters & /*p*/, span<std::byte> /*out*/,
                                   span<std::byte> /*work*/) noexcept {
    return false;
  }
};

} // namespace reloco::detail
