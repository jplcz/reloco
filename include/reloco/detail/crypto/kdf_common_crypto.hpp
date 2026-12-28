// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kdf_common_crypto.hpp
 * @brief Apple CommonCrypto, which has no scrypt, behind `password.hpp`. */

#include "../../array.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "kdf_parameters.hpp"

#include <CommonCrypto/CommonCryptoError.h>
#include <CommonCrypto/CommonKeyDerivation.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class common_crypto_kdf_engine {
public:
  static constexpr const char *name = "CommonCrypto";
  static constexpr bool has_scrypt = false;
  static constexpr bool needs_work = false;

  [[nodiscard]] static bool pbkdf2_sha256(span<const std::byte> password, span<const std::byte> salt,
                                          std::uint32_t iterations, span<std::byte> out) noexcept {
    const array<std::byte, 1> empty{};
    const span<const std::byte> key = password.empty() ? empty.as_span().first(0) : password;
    RELOCO_UNSAFE("each buffer goes with its size") {
      return ::CCKeyDerivationPBKDF(kCCPBKDF2, reinterpret_cast<const char *>(key.data()), key.size(),
                                    reinterpret_cast<const std::uint8_t *>(salt.data()), salt.size(),
                                    kCCPRFHmacAlgSHA256, iterations, reinterpret_cast<std::uint8_t *>(out.data()),
                                    out.size()) == kCCSuccess;
    }
  }
  [[nodiscard]] static bool scrypt(span<const std::byte> /*password*/, span<const std::byte> /*salt*/,
                                   const scrypt_parameters & /*p*/, span<std::byte> /*out*/,
                                   span<std::byte> /*work*/) noexcept {
    return false;
  }
};

} // namespace reloco::detail
