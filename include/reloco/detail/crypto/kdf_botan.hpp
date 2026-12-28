// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kdf_botan.hpp
 * @brief Botan 3 behind `password.hpp`. */

#include "../../array.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "kdf_parameters.hpp"

#include <botan/ffi.h>

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class botan_kdf_engine {
public:
  static constexpr const char *name = "Botan";
  static constexpr bool has_scrypt = true;
  static constexpr bool needs_work = false;

  [[nodiscard]] static bool pbkdf2_sha256(span<const std::byte> password, span<const std::byte> salt,
                                          std::uint32_t iterations, span<std::byte> out) noexcept {
    return derive("PBKDF2(SHA-256)", iterations, 0, 0, password, salt, out);
  }
  [[nodiscard]] static bool scrypt(span<const std::byte> password, span<const std::byte> salt,
                                   const scrypt_parameters &p, span<std::byte> out, span<std::byte> /*work*/) noexcept {
    return p.n <= ~std::size_t{0} && derive("Scrypt", static_cast<std::size_t>(p.n), p.r, p.p, password, salt, out);
  }

private:
  [[nodiscard]] static bool derive(const char *algorithm, std::size_t a, std::size_t b, std::size_t c,
                                   span<const std::byte> password, span<const std::byte> salt,
                                   span<std::byte> out) noexcept {
    const array<std::byte, 1> empty{}; // a length of 0 means that the password ends with a zero
    const span<const std::byte> key = password.empty() ? empty.as_span().first(0) : password;
    RELOCO_UNSAFE("each buffer goes with its size, and the name is a literal") {
      return ::botan_pwdhash(algorithm, a, b, c, reinterpret_cast<std::uint8_t *>(out.data()), out.size(),
                             reinterpret_cast<const char *>(key.data()), key.size(),
                             reinterpret_cast<const std::uint8_t *>(salt.data()), salt.size()) == BOTAN_FFI_SUCCESS;
    }
  }
};

} // namespace reloco::detail
