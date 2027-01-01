// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pk_secret.hpp
 * @brief Which numbers are secret keys of the curves of `signature.hpp` and `key_exchange.hpp`. */

#include "../../array.hpp"
#include "../../constant_time.hpp"
#include "../../span.hpp"
#include "pk_kind.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

inline constexpr array<std::uint8_t, 48> p384_order{
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC7, 0x63, 0x4D, 0x81, 0xF4, 0x37, 0x2D, 0xDF,
    0x58, 0x1A, 0x0D, 0xB2, 0x48, 0xB0, 0xA7, 0x7A, 0xEC, 0xEC, 0x19, 0x6A, 0xCC, 0xC5, 0x29, 0x73};
inline constexpr array<std::uint8_t, 32> p256_order{0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                                    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17,
                                                    0x9E, 0x84, 0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x51};
/** @brief Whether @p secret is from 1 to @p order less 1. */
template <std::size_t N>
[[nodiscard]] bool is_ecdsa_secret(span<const std::byte> secret, const array<std::uint8_t, N> &order) noexcept {
  std::uint64_t any = 0;
  std::uint64_t borrow = 0;
  for (std::size_t i = order.size(); i-- != 0;) {
    const auto v = std::to_integer<std::uint64_t>(secret[i]);
    any |= v;
    borrow = ct_hide((v - order[i] - borrow) >> 63U);
  }
  return ((!ct_bool::is_zero(any)) & ct_bool(borrow != 0)).declassify();
}

/** @brief Whether @p secret is a key for @p Kind: any number is for the curves that are not of ECDSA. */
template <pk_kind Kind> [[nodiscard]] bool is_pk_secret([[maybe_unused]] span<const std::byte> secret) noexcept {
  if constexpr (Kind == pk_kind::ecdsa_p256) {
    return is_ecdsa_secret(secret, p256_order);
  } else if constexpr (Kind == pk_kind::ecdsa_p384) {
    return is_ecdsa_secret(secret, p384_order);
  } else {
    return true;
  }
}

} // namespace reloco::detail
