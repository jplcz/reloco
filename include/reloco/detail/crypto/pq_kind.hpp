// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

/** @brief The sets of parameters of ML-KEM (FIPS 203). */
enum class kem_kind : std::uint8_t { ml_kem_512, ml_kem_768, ml_kem_1024 };
inline constexpr std::size_t kem_seed_size = 64;
inline constexpr std::size_t kem_random_size = 32;
inline constexpr std::size_t kem_secret_size = 32;
[[nodiscard]] constexpr std::size_t kem_rank(kem_kind k) noexcept { return 2U + static_cast<std::size_t>(k); }
[[nodiscard]] constexpr std::size_t kem_public_size(kem_kind k) noexcept { return 384U * kem_rank(k) + 32U; }
[[nodiscard]] constexpr std::size_t kem_ciphertext_size(kem_kind k) noexcept {
  return k == kem_kind::ml_kem_1024 ? 1568U : 320U * kem_rank(k) + 128U;
}
/** @brief Of the decapsulation key in full, for a library that cannot keep the seed. */
[[nodiscard]] constexpr std::size_t kem_expanded_size(kem_kind k) noexcept { return 768U * kem_rank(k) + 96U; }

/** @brief The sets of parameters of ML-DSA (FIPS 204). */
enum class ml_dsa_kind : std::uint8_t { ml_dsa_44, ml_dsa_65, ml_dsa_87 };
inline constexpr std::size_t ml_dsa_seed_size = 32;
[[nodiscard]] constexpr std::size_t ml_dsa_public_size(ml_dsa_kind k) noexcept {
  return k == ml_dsa_kind::ml_dsa_44 ? 1312U : k == ml_dsa_kind::ml_dsa_65 ? 1952U : 2592U;
}
[[nodiscard]] constexpr std::size_t ml_dsa_signature_size(ml_dsa_kind k) noexcept {
  return k == ml_dsa_kind::ml_dsa_44 ? 2420U : k == ml_dsa_kind::ml_dsa_65 ? 3309U : 4627U;
}

} // namespace reloco::detail
