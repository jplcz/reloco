// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kdf_engine.hpp
 * @brief Picks the crypto library behind `password.hpp`; see `digest.hpp` for the macros. Each engine is a class
 *
 * @code
 * static constexpr const char *name = ...;
 * static constexpr bool has_scrypt = ...;
 * static constexpr bool needs_work = ...;    // scrypt uses the caller's memory instead of its own
 * static bool pbkdf2_sha256(span<const std::byte> password, span<const std::byte> salt, std::uint32_t iterations,
 *                           span<std::byte> out) noexcept;
 * static bool scrypt(span<const std::byte> password, span<const std::byte> salt, const scrypt_parameters &p,
 *                    span<std::byte> out, span<std::byte> work) noexcept;
 * @endcode
 *
 * Passwords and salts have at most `kdf_max_input` bytes, and the salt and the result at least one; an engine gives
 * `false` for what its library refuses. Your own (`RELOCO_CRYPTO_CUSTOM_HEADER`) is
 * `reloco::crypto_custom_kdf_engine`.
 */

#include "kdf_parameters.hpp"

#if defined(RELOCO_CRYPTO_CUSTOM_HEADER)
#include RELOCO_CRYPTO_CUSTOM_HEADER
namespace reloco::detail {
using kdf_engine = reloco::crypto_custom_kdf_engine;
}
#elif defined(RELOCO_CRYPTO_OPENSSL)
#include "kdf_openssl.hpp"
namespace reloco::detail {
using kdf_engine = openssl_kdf_engine;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS)
#include "kdf_psa.hpp"
namespace reloco::detail {
using kdf_engine = psa_kdf_engine;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS_DIRECT)
#include "kdf_mbedtls.hpp"
namespace reloco::detail {
using kdf_engine = mbedtls_kdf_engine;
}
#elif defined(RELOCO_CRYPTO_BOTAN)
#include "kdf_botan.hpp"
namespace reloco::detail {
using kdf_engine = botan_kdf_engine;
}
#elif defined(RELOCO_CRYPTO_WOLFSSL)
#include "kdf_wolfssl.hpp"
namespace reloco::detail {
using kdf_engine = wolfssl_kdf_engine;
}
#elif defined(RELOCO_CRYPTO_GCRYPT)
#include "kdf_gcrypt.hpp"
namespace reloco::detail {
using kdf_engine = gcrypt_kdf_engine;
}
#elif defined(RELOCO_CRYPTO_CNG)
#include "kdf_cng.hpp"
namespace reloco::detail {
using kdf_engine = cng_kdf_engine;
}
#elif defined(RELOCO_CRYPTO_COMMONCRYPTO)
#include "kdf_common_crypto.hpp"
namespace reloco::detail {
using kdf_engine = common_crypto_kdf_engine;
}
#else // reloco's own, which is NOT meant for security
#include "kdf_soft.hpp"
namespace reloco::detail {
using kdf_engine = soft_kdf_engine;
}
#endif
