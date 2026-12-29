// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pq_engine.hpp
 * @brief Picks the crypto library behind `ml_kem.hpp` and `ml_dsa.hpp`; see `digest.hpp` for the macros. The engines
 * are two class templates
 *
 * @code
 * template <kem_kind Kind> class kem_engine {
 *   static constexpr const char *name = ...;
 *   static constexpr bool available = ...;    // false: does not compile if used
 *   bool public_key(span<const std::byte> seed, span<std::byte> out) noexcept;
 *   bool encapsulate(span<const std::byte> key, span<const std::byte> random, span<std::byte> ciphertext,
 *                    span<std::byte> secret) noexcept;                                 // false: `key` is none
 *   bool decapsulate(span<const std::byte> seed, span<const std::byte> ciphertext, span<std::byte> secret) noexcept;
 * };
 * template <ml_dsa_kind Kind> class ml_dsa_engine {
 *   static constexpr const char *name = ...;
 *   static constexpr bool available = ...;
 *   bool public_key(span<const std::byte> seed, span<std::byte> out) noexcept;
 *   bool sign(span<const std::byte> seed, span<const std::byte> message, span<std::byte> out) noexcept;
 *   bool verify(span<const std::byte> key, span<const std::byte> message, span<const std::byte> signature) noexcept;
 * };
 * @endcode
 *
 * whose objects stay where they are made. Sizes are those of `pq_kind.hpp`; a message has at most `pq_max_message`
 * bytes, and an empty context. The destructor wipes what is left of secrets. Your own (`RELOCO_CRYPTO_CUSTOM_HEADER`)
 * are `reloco::crypto_custom_kem_engine` and `crypto_custom_ml_dsa_engine`. reloco has none itself.
 */

#include "pq_kind.hpp"

#include <cstddef>

namespace reloco::detail {
inline constexpr std::size_t pq_max_message = std::size_t{1} << 30U; // some libraries count in 31 bits
template <auto Kind> struct no_pq_engine {
  static constexpr const char *name = "none";
  static constexpr bool available = false;
};
} // namespace reloco::detail

#if defined(RELOCO_CRYPTO_CUSTOM_HEADER)
#include RELOCO_CRYPTO_CUSTOM_HEADER
namespace reloco::detail {
template <kem_kind Kind> using kem_engine = reloco::crypto_custom_kem_engine<Kind>;
template <ml_dsa_kind Kind> using ml_dsa_engine = reloco::crypto_custom_ml_dsa_engine<Kind>;
} // namespace reloco::detail
#elif defined(RELOCO_CRYPTO_OPENSSL)
#include "pq_openssl.hpp"
#elif defined(RELOCO_CRYPTO_BOTAN)
#include "pq_botan.hpp"
#elif defined(RELOCO_CRYPTO_WOLFSSL)
#include "pq_wolfssl.hpp"
#elif defined(RELOCO_CRYPTO_GCRYPT)
#include "pq_gcrypt.hpp"
#else // a library that has neither, or none
namespace reloco::detail {
template <kem_kind Kind> using kem_engine = no_pq_engine<Kind>;
template <ml_dsa_kind Kind> using ml_dsa_engine = no_pq_engine<Kind>;
} // namespace reloco::detail
#endif
