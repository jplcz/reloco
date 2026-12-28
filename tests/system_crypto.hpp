// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file system_crypto.hpp
 * @brief What the crypto library of the system has, asked without reloco, so that a mistake of reloco's does not look
 * as if the system lacked something.
 */

#include <reloco/aead.hpp>

/** @brief CNG has ChaCha20-Poly1305 since Windows 11 and Server 2022, and Wine 10 has not. Others always have it. */
inline bool system_has_chacha20() noexcept {
#if defined(RELOCO_CRYPTO_CNG)
  RELOCO_UNSAFE("the handle is written on success only, and closed once") {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (::BCryptOpenAlgorithmProvider(&algorithm, L"CHACHA20_POLY1305", nullptr, 0) < 0) {
      return false;
    }
    (void)::BCryptCloseAlgorithmProvider(algorithm, 0);
  }
#endif
  return true;
}
