// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rsa_engine.hpp
 * @brief Picks the crypto library behind `rsa.hpp`; see `digest.hpp` for the macros. Each engine is a class
 *
 * @code
 * static constexpr const char *name = ...;
 * static constexpr bool verifies = ...;                  // false: does not compile if used
 * bool verify(const rsa_question &question) noexcept;    // whether the signature is right; as often as wanted
 * @endcode
 *
 * whose objects stay where they are made, and may have working memory. Your own (`RELOCO_CRYPTO_CUSTOM_HEADER`) is
 * `reloco::crypto_custom_rsa_engine`.
 */

#include "rsa_kind.hpp"

#if defined(RELOCO_CRYPTO_CUSTOM_HEADER)
#include RELOCO_CRYPTO_CUSTOM_HEADER
namespace reloco::detail {
using rsa_engine = reloco::crypto_custom_rsa_engine;
}
#elif defined(RELOCO_CRYPTO_OPENSSL)
#include "rsa_openssl.hpp"
namespace reloco::detail {
using rsa_engine = openssl_rsa_engine;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS)
#include "rsa_psa.hpp"
namespace reloco::detail {
using rsa_engine = psa_rsa_engine;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS_DIRECT)
#include "rsa_mbedtls.hpp"
namespace reloco::detail {
using rsa_engine = mbedtls_rsa_engine;
}
#elif defined(RELOCO_CRYPTO_BOTAN)
#include "rsa_botan.hpp"
namespace reloco::detail {
using rsa_engine = botan_rsa_engine;
}
#elif defined(RELOCO_CRYPTO_WOLFSSL)
#include "rsa_wolfssl.hpp"
namespace reloco::detail {
using rsa_engine = wolfssl_rsa_engine;
}
#elif defined(RELOCO_CRYPTO_GCRYPT)
#include "rsa_gcrypt.hpp"
namespace reloco::detail {
using rsa_engine = gcrypt_rsa_engine;
}
#elif defined(RELOCO_CRYPTO_CNG)
#include "rsa_cng.hpp"
namespace reloco::detail {
using rsa_engine = cng_rsa_engine;
}
#elif defined(RELOCO_CRYPTO_COMMONCRYPTO)
#error "CommonCrypto has no signatures for C: choose another library for this header"
#else // reloco's own, which is NOT meant for security
#include "rsa_soft.hpp"
namespace reloco::detail {
using rsa_engine = soft_rsa_engine;
}
#endif
