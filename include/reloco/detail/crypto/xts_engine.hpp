// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xts_engine.hpp
 * @brief Picks the crypto library behind `xts.hpp`; see `digest.hpp` for the macros. Each engine is a class
 *
 * @code
 * static constexpr const char *name = ...;
 * static constexpr bool supported = true;                      // false: does not compile if used
 * bool begin(span<const std::byte> key) noexcept;              // once; two AES keys, of 16 or 32 bytes each
 * bool crypt(bool encrypting, const xts_tweak &tweak, span<std::byte> data) noexcept;      // any number of times
 * @endcode
 *
 * that stays where it is made. `data` is changed in place, and has whole AES blocks, `xts_max_size` bytes at most. The
 * destructor wipes the key. Your own (`RELOCO_CRYPTO_CUSTOM_HEADER`) is `reloco::crypto_custom_xts_engine`; one that
 * only knows how to do AES blocks can use `xts_over_blocks` (`xts_blocks.hpp`).
 */

#include "../../span.hpp"
#include "xts_kind.hpp"

#include <cstddef>

#if defined(RELOCO_CRYPTO_CUSTOM_HEADER)
#include RELOCO_CRYPTO_CUSTOM_HEADER
namespace reloco::detail {
using xts_engine = reloco::crypto_custom_xts_engine;
}
#elif defined(RELOCO_CRYPTO_OPENSSL)
#include "xts_openssl.hpp"
namespace reloco::detail {
using xts_engine = openssl_xts_engine;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS)
#include "xts_psa.hpp"
namespace reloco::detail {
using xts_engine = psa_xts_engine;
}
#elif defined(RELOCO_CRYPTO_MBEDTLS_DIRECT)
#include "xts_mbedtls.hpp"
namespace reloco::detail {
using xts_engine = mbedtls_xts_engine;
}
#elif defined(RELOCO_CRYPTO_BOTAN)
#include "xts_botan.hpp"
namespace reloco::detail {
using xts_engine = botan_xts_engine;
}
#elif defined(RELOCO_CRYPTO_WOLFSSL)
#include "xts_wolfssl.hpp"
namespace reloco::detail {
using xts_engine = wolfssl_xts_engine;
}
#elif defined(RELOCO_CRYPTO_GCRYPT)
#include "xts_gcrypt.hpp"
namespace reloco::detail {
using xts_engine = gcrypt_xts_engine;
}
#elif defined(RELOCO_CRYPTO_CNG)
#include "xts_cng.hpp"
namespace reloco::detail {
using xts_engine = cng_xts_engine;
}
#elif defined(RELOCO_CRYPTO_COMMONCRYPTO)
#include "xts_common_crypto.hpp"
namespace reloco::detail {
using xts_engine = common_crypto_xts_engine;
}
#else
namespace reloco::detail {
/** @brief reloco has no AES of its own. */
struct no_xts_engine {
  static constexpr const char *name = "none";
  static constexpr bool supported = false;
  [[nodiscard]] bool begin(span<const std::byte>) noexcept { return false; }
  [[nodiscard]] bool crypt(bool, const xts_tweak &, span<std::byte>) noexcept { return false; }
};
using xts_engine = no_xts_engine;
} // namespace reloco::detail
#endif
