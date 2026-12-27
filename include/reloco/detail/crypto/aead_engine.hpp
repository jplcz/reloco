// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file aead_engine.hpp
 * @brief Picks the crypto library behind `aead.hpp`; see `digest.hpp` for the macros. Each engine is a class
 *
 * @code
 * static constexpr const char *name = ...;
 * static constexpr bool supports(aead_kind kind) noexcept;                    // false: does not compile if used
 * bool begin(aead_kind kind, span<const std::byte> key) noexcept;              // once; key has aead_key_size(kind)
 * bytes bool seal(span<const std::byte> nonce, span<const std::byte> with,           // any number of times
 *           span<std::byte> data, span<std::byte> tag) noexcept;
 * bool open(span<const std::byte> nonce, span<const std::byte> with,           // false also for a wrong tag
 *           span<std::byte> data, span<const std::byte> tag) noexcept;
 * @endcode
 *
 * that stays where it is made. `data` and `with` have at most `aead_max_size` bytes, and `data` is changed in place.
 * The destructor wipes the key. Your own (`RELOCO_CRYPTO_CUSTOM_HEADER`) is `reloco::crypto_custom_aead_engine`.
 */

#include "aead_kind.hpp"

#if defined(RELOCO_CRYPTO_CUSTOM_HEADER)
#include RELOCO_CRYPTO_CUSTOM_HEADER
namespace reloco::detail {
using aead_engine = reloco::crypto_custom_aead_engine;
}
#elif defined(RELOCO_CRYPTO_OPENSSL)
#include "aead_openssl.hpp"
namespace reloco::detail {
using aead_engine = openssl_aead_engine;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS)
#include "aead_psa.hpp"
namespace reloco::detail {
using aead_engine = psa_aead_engine;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS_DIRECT)
#include "aead_mbedtls.hpp"
namespace reloco::detail {
using aead_engine = mbedtls_aead_engine;
}
#elif defined(RELOCO_CRYPTO_BOTAN)
#include "aead_botan.hpp"
namespace reloco::detail {
using aead_engine = botan_aead_engine;
}
#elif defined(RELOCO_CRYPTO_WOLFSSL)
#include "aead_wolfssl.hpp"
namespace reloco::detail {
using aead_engine = wolfssl_aead_engine;
}
#elif defined(RELOCO_CRYPTO_GCRYPT)
#include "aead_gcrypt.hpp"
namespace reloco::detail {
using aead_engine = gcrypt_aead_engine;
}
#elif defined(RELOCO_CRYPTO_CNG)
#include "aead_cng.hpp"
namespace reloco::detail {
using aead_engine = cng_aead_engine;
}
#else // CommonCrypto has none of these for C
#include "soft_aead.hpp"
namespace reloco::detail {
using aead_engine = soft_aead_engine;
}
#endif
