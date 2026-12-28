// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kdf_gcrypt.hpp
 * @brief libgcrypt 1.6 or later behind `password.hpp`. */

#include "../../array.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "gcrypt.hpp"
#include "kdf_parameters.hpp"

#include <gcrypt.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class gcrypt_kdf_engine {
public:
  static constexpr const char *name = "libgcrypt";
  static constexpr bool has_scrypt = true;
  static constexpr bool needs_work = false;

  [[nodiscard]] static bool pbkdf2_sha256(span<const std::byte> password, span<const std::byte> salt,
                                          std::uint32_t iterations, span<std::byte> out) noexcept {
    return derive(GCRY_KDF_PBKDF2, GCRY_MD_SHA256, password, salt, iterations, out);
  }
  /** Its interface has no way to say `r`: it is 8. */
  [[nodiscard]] static bool scrypt(span<const std::byte> password, span<const std::byte> salt,
                                   const scrypt_parameters &p, span<std::byte> out, span<std::byte> /*work*/) noexcept {
    return p.r == 8 && p.n <= 0x7FFFFFFFU && derive(GCRY_KDF_SCRYPT, static_cast<int>(p.n), password, salt, p.p, out);
  }

private:
  [[nodiscard]] static bool derive(int algorithm, int detail, span<const std::byte> password,
                                   span<const std::byte> salt, unsigned long iterations, span<std::byte> out) noexcept {
    const array<std::byte, 1> empty{};
    const span<const std::byte> key = password.empty() ? empty.as_span().first(0) : password;
    RELOCO_UNSAFE("each buffer goes with its size") {
      return gcrypt_ready() && ::gcry_kdf_derive(key.data(), key.size(), algorithm, detail, salt.data(), salt.size(),
                                                 iterations, out.size(), out.data()) == 0;
    }
  }
};

} // namespace reloco::detail
