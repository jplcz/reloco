// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pk_engine.hpp
 * @brief Picks the crypto library behind `signature.hpp` and `key_exchange.hpp`; see `digest.hpp` for the macros. Each
 * engine is a class template
 *
 * @code
 * template <pk_kind Kind> class engine {
 *   static constexpr const char *name = ...;
 *   static constexpr bool verifies = ...;    // false: does not compile if used
 *   static constexpr bool signs = ...;       // and agrees
 *   bool public_key(span<const std::byte> secret, span<std::byte> out) noexcept;    // not for x25519
 *   bool sign(span<const std::byte> secret, span<const std::byte> key, span<const std::byte> message,
 *             span<std::byte> out) noexcept;
 *   bool verify(span<const std::byte> key, span<const std::byte> message, span<const std::byte> signature) noexcept;
 *   bool agree(span<const std::byte> secret, span<const std::byte> key, span<std::byte> out) noexcept; // not ed25519
 * };
 * @endcode
 *
 * whose objects stay where they are made. Sizes are those of `pk_kind.hpp`; the message of ECDSA is a digest
 * (of 32, 48 or 64 bytes to verify; to sign, of the size of the curve), others have at most `pk_max_message` bytes.
 * With the curves of ECDSA, two sides agree on the x of a point (ECDH).
 * Points from outside are checked by the engine. The destructor wipes what is left of secrets. Your own
 * (`RELOCO_CRYPTO_CUSTOM_HEADER`) is `reloco::crypto_custom_pk_engine`.
 */

#include "pk_kind.hpp"

#include <cstddef>

namespace reloco::detail {
inline constexpr std::size_t pk_max_message = std::size_t{1} << 30U; // several libraries count in 31 bits
}

#if defined(RELOCO_CRYPTO_CUSTOM_HEADER)
#include RELOCO_CRYPTO_CUSTOM_HEADER
namespace reloco::detail {
template <pk_kind Kind> using pk_engine = reloco::crypto_custom_pk_engine<Kind>;
}
#elif defined(RELOCO_CRYPTO_OPENSSL)
#include "pk_openssl.hpp"
namespace reloco::detail {
template <pk_kind Kind> using pk_engine = openssl_pk_engine<Kind>;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS)
#include "pk_psa.hpp"
namespace reloco::detail {
template <pk_kind Kind> using pk_engine = psa_pk_engine<Kind>;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS_DIRECT)
#include "pk_mbedtls.hpp"
namespace reloco::detail {
template <pk_kind Kind> using pk_engine = mbedtls_pk_engine<Kind>;
}
#elif defined(RELOCO_CRYPTO_BOTAN)
#include "pk_botan.hpp"
namespace reloco::detail {
template <pk_kind Kind> using pk_engine = botan_pk_engine<Kind>;
}
#elif defined(RELOCO_CRYPTO_WOLFSSL)
#include "pk_wolfssl.hpp"
namespace reloco::detail {
template <pk_kind Kind> using pk_engine = wolfssl_pk_engine<Kind>;
}
#elif defined(RELOCO_CRYPTO_GCRYPT)
#include "pk_gcrypt.hpp"
namespace reloco::detail {
template <pk_kind Kind> using pk_engine = gcrypt_pk_engine<Kind>;
}
#elif defined(RELOCO_CRYPTO_CNG)
#include "pk_cng.hpp"
namespace reloco::detail {
template <pk_kind Kind> using pk_engine = cng_pk_engine<Kind>;
}
#elif defined(RELOCO_CRYPTO_COMMONCRYPTO)
#error "CommonCrypto has no signatures or key exchange for C: choose another library for these headers"
#else // reloco's own, which is NOT meant for security
#include "pk_soft.hpp"
namespace reloco::detail {
template <pk_kind Kind> using pk_engine = soft_pk_engine<Kind>;
}
#endif
