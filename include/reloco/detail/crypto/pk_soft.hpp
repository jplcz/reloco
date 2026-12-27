// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pk_soft.hpp
 * @brief The built-in Ed25519 and X25519 as an engine; see `pk_engine.hpp`. P-256 needs a library.
 *
 * @warning This code is NOT meant for security. Nobody reviewed it, and it is not hardened against side channels or
 * faults. It is there for tests, for bringing up a system, and for uses where nothing depends on it being secure. A
 * product must use a proper crypto library instead of this fallback: define one of the `RELOCO_CRYPTO_*` macros (see
 * `digest.hpp`).
 */

#include "../../span.hpp"
#include "pk_kind.hpp"
#include "soft_curve25519.hpp"

#include <cstddef>
#include <type_traits>

namespace reloco::detail {

template <pk_kind Kind> class soft_pk_engine {
public:
  static constexpr const char *name = "reloco";
  static constexpr bool verifies = Kind != pk_kind::ecdsa_p256;
  static constexpr bool signs = verifies;

  [[nodiscard]] bool public_key(span<const std::byte> secret, span<std::byte> out) noexcept {
    engine_.public_key(secret, out);
    return true;
  }
  [[nodiscard]] bool sign(span<const std::byte> secret, span<const std::byte> key, span<const std::byte> message,
                          span<std::byte> out) noexcept {
    engine_.sign(secret, key, message, out);
    return true;
  }
  [[nodiscard]] bool verify(span<const std::byte> key, span<const std::byte> message,
                            span<const std::byte> signature) noexcept {
    return engine_.verify(key, message, signature);
  }
  [[nodiscard]] bool agree(span<const std::byte> secret, span<const std::byte> key, span<std::byte> out) noexcept {
    engine_.run(secret, key, out);
    return true;
  }

private:
  std::conditional_t<Kind == pk_kind::x25519, soft_x25519, soft_ed25519> engine_{};
};

} // namespace reloco::detail
