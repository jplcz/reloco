// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file engine.hpp
 * @brief Picks the crypto library behind `digest.hpp`; see there for the macros. Each engine is a class
 *
 * @code
 * static constexpr const char *name = ...;
 * bool begin(hash_kind kind) noexcept;                                  // once, then
 * bool begin_keyed(hash_kind kind, span<const std::byte> key) noexcept; // or this: HMAC; key is not empty
 * bool update(span<const std::byte> data) noexcept;                     // 1 to max_hash_piece bytes
 * bool finish(span<std::byte> out) noexcept;                            // hash_size(kind) bytes, once
 * @endcode
 *
 * that stays where it is made; a function that gives `false` is not followed by another. The destructor frees and
 * wipes what is left at any stage.
 */

#include "hash_kind.hpp"

#include <cstddef>
#include <type_traits>

namespace reloco::detail {
inline constexpr std::size_t max_hash_piece = std::size_t{1} << 30U; // several libraries count in 32 bits
}

#if defined(RELOCO_CRYPTO_CUSTOM_HEADER)
#include RELOCO_CRYPTO_CUSTOM_HEADER
namespace reloco::detail {
using hash_engine = reloco::crypto_custom_engine;
}
#elif defined(RELOCO_CRYPTO_OPENSSL)
#include "openssl.hpp"
namespace reloco::detail {
using hash_engine = openssl_engine;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS)
#include "psa.hpp"
namespace reloco::detail {
using hash_engine = psa_engine;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS_DIRECT)
#include "mbedtls_md.hpp"
namespace reloco::detail {
using hash_engine = mbedtls_md_engine;
}
#elif defined(RELOCO_CRYPTO_BOTAN)
#include "botan.hpp"
namespace reloco::detail {
using hash_engine = botan_engine;
}
#elif defined(RELOCO_CRYPTO_WOLFSSL)
#include "wolfssl.hpp"
namespace reloco::detail {
using hash_engine = wolfssl_engine;
}
#elif defined(RELOCO_CRYPTO_GCRYPT)
#include "gcrypt.hpp"
namespace reloco::detail {
using hash_engine = gcrypt_engine;
}
#elif defined(RELOCO_CRYPTO_CNG)
#include "cng.hpp"
namespace reloco::detail {
using hash_engine = cng_engine;
}
#elif defined(RELOCO_CRYPTO_COMMONCRYPTO)
#include "common_crypto.hpp"
namespace reloco::detail {
using hash_engine = common_crypto_engine;
}
#else
#include "soft_hash.hpp"
namespace reloco::detail {
using hash_engine = soft_engine;
}
#endif

namespace reloco::detail {
#if defined(RELOCO_CRYPTO_CUSTOM_HEADER) || defined(RELOCO_CRYPTO_OPENSSL) || defined(RELOCO_CRYPTO_MBEDTLS) ||        \
    defined(RELOCO_CRYPTO_MBEDTLS_DIRECT) || defined(RELOCO_CRYPTO_BOTAN) || defined(RELOCO_CRYPTO_WOLFSSL) ||         \
    defined(RELOCO_CRYPTO_GCRYPT) || defined(RELOCO_CRYPTO_CNG) || defined(RELOCO_CRYPTO_COMMONCRYPTO)
template <hash_kind> using hash_engine_for = hash_engine;
#else // reloco's own has a small one for the hashes of 32-bit words
template <hash_kind Kind>
using hash_engine_for = std::conditional_t<hash_size(Kind) <= 32, soft_engine, soft_engine_512>;
#endif
} // namespace reloco::detail
