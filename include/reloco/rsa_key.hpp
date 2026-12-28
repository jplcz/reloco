// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rsa_key.hpp
 * @brief A public key of RSA as two numbers; `rsa.hpp` checks signatures with it. */

#include "der.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>

namespace reloco {

/** @brief Views of the two numbers, the highest byte first. */
struct RELOCO_POINTER rsa_public_key {
  span<const std::byte> modulus{};
  span<const std::byte> exponent{};

  /** @brief From an RSAPublicKey of PKCS #1, which is also what `x509_public_key::bits` gives. */
  [[nodiscard]] static result<rsa_public_key> parse(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
    der::reader all(in);
    auto parts = all.enter(der::tag::sequence);
    if (!parts || !all.at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    const auto n = parts->positive();
    const auto e = parts->positive();
    if (!n || !e || !parts->at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    rsa_public_key out;
    out.modulus = *n;
    out.exponent = *e;
    return out;
  }
};

} // namespace reloco
