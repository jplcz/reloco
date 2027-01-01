// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ec_engine.hpp
 * @brief Picks the crypto library that calculates with points of P-256 behind `spake2plus.hpp`; see `digest.hpp` for
 * the macros. An engine is a class
 *
 * @code
 * class engine {
 *   static constexpr bool available = ...;   // false: does not compile if used
 *   bool multiply(span<const std::byte> scalar, span<const std::byte> point, span<std::byte> out) noexcept;
 *   bool add(span<const std::byte> a, span<const std::byte> b, span<std::byte> out) noexcept;
 * };
 * @endcode
 *
 * whose objects stay where they are made. Sizes are those of `ec_sizes.hpp`; a scalar is secret, and from 1 to the
 * order less 1. Both functions are false if a point is not on the curve, or if the result is the point at infinity. The
 * destructor wipes what is left of secrets. Your own (`RELOCO_CRYPTO_CUSTOM_HEADER`) is
 * `reloco::crypto_custom_ec_engine`, which only `spake2plus.hpp` asks for.
 */

#include "ec_sizes.hpp"

namespace reloco::detail {
/** @brief Stands for a library that has no such functions. */
class no_ec_engine {
public:
  static constexpr bool available = false;
};
} // namespace reloco::detail

#if defined(RELOCO_CRYPTO_CUSTOM_HEADER)
#include RELOCO_CRYPTO_CUSTOM_HEADER
namespace reloco::detail {
using ec_engine = reloco::crypto_custom_ec_engine;
}
#elif defined(RELOCO_CRYPTO_OPENSSL)
#include "ec_openssl.hpp"
namespace reloco::detail {
using ec_engine = openssl_ec_engine;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS_DIRECT) ||                                                                         \
    (defined(RELOCO_CRYPTO_MBEDTLS) && __has_include(<mbedtls/hmac_drbg.h>)) // not in Mbed TLS 4, and PSA has none
#include "ec_mbedtls.hpp"
namespace reloco::detail {
using ec_engine = mbedtls_ec_engine;
}
#elif defined(RELOCO_CRYPTO_BOTAN)
#include "ec_botan.hpp"
namespace reloco::detail {
using ec_engine = botan_ec_engine;
}
#elif defined(RELOCO_CRYPTO_WOLFSSL)
#include "ec_wolfssl.hpp"
namespace reloco::detail {
using ec_engine = wolfssl_ec_engine;
}
#elif defined(RELOCO_CRYPTO_GCRYPT)
#include "ec_gcrypt.hpp"
namespace reloco::detail {
using ec_engine = gcrypt_ec_engine;
}
#else
namespace reloco::detail {
using ec_engine = no_ec_engine;
}
#endif
