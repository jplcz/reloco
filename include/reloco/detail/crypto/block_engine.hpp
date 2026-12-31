// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file block_engine.hpp
 * @brief Single AES-128 blocks by the chosen crypto library, for protocols that make a mask of one (`quic_packet.hpp`).
 * It is no way to encrypt anything: that is `aead.hpp`. See `digest.hpp` for the macros. Each engine is a class
 *
 * @code
 * static constexpr bool supported = true;                      // false: does not compile if used
 * bool begin(span<const std::byte> key) noexcept;              // once; 16 bytes
 * bool encrypt(span<std::byte> block) noexcept;                // 16 bytes in place, any number of times
 * @endcode
 *
 * that stays where it is made, and wipes the key in the end. Your own (`RELOCO_CRYPTO_CUSTOM_HEADER`) is
 * `reloco::crypto_custom_block_engine`.
 */

#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "../compat.hpp"

#include <cstddef>

#if defined(RELOCO_CRYPTO_CUSTOM_HEADER)
#include RELOCO_CRYPTO_CUSTOM_HEADER
#elif defined(RELOCO_CRYPTO_OPENSSL)
#include <openssl/evp.h>
#elif defined(RELOCO_CRYPTO_MBEDTLS)
#include "xts_psa.hpp"
#elif defined(RELOCO_CRYPTO_MBEDTLS_DIRECT)
#include <mbedtls/aes.h>
#elif defined(RELOCO_CRYPTO_BOTAN)
#include <botan/ffi.h>
#elif defined(RELOCO_CRYPTO_WOLFSSL)
#include <wolfssl/options.h>

#include <wolfssl/wolfcrypt/aes.h>
#elif defined(RELOCO_CRYPTO_GCRYPT)
#include "gcrypt.hpp"
#elif defined(RELOCO_CRYPTO_CNG)
#include "xts_cng.hpp"
#elif defined(RELOCO_CRYPTO_COMMONCRYPTO)
#include "xts_common_crypto.hpp"
#endif

namespace reloco::detail {

/** @brief From what does the blocks of XTS, which has a second key. */
template <typename Blocks> class one_key_blocks {
public:
  static constexpr bool supported = true;
  [[nodiscard]] bool begin(span<const std::byte> key) noexcept { return blocks_.begin(key, key); }
  [[nodiscard]] bool encrypt(span<std::byte> block) noexcept { return blocks_.blocks(true, block); }

private:
  Blocks blocks_{};
};

#if defined(RELOCO_CRYPTO_CUSTOM_HEADER)
using block_engine = reloco::crypto_custom_block_engine;
#elif defined(RELOCO_CRYPTO_OPENSSL)
class openssl_block_engine {
public:
  static constexpr bool supported = true;

  openssl_block_engine() noexcept = default;
  openssl_block_engine(const openssl_block_engine &) = delete;
  openssl_block_engine &operator=(const openssl_block_engine &) = delete;
  ~openssl_block_engine() {
    RELOCO_UNSAFE("null or what EVP_CIPHER_CTX_new gave, freed and wiped here only") {
      ::EVP_CIPHER_CTX_free(context_);
    }
  }

  [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
    RELOCO_UNSAFE("the context is new, a null one is not used, and key has 16 bytes") {
      context_ = ::EVP_CIPHER_CTX_new();
      return context_ != nullptr &&
             ::EVP_CipherInit_ex(context_, ::EVP_aes_128_ecb(), nullptr,
                                 reinterpret_cast<const unsigned char *>(key.data()), nullptr, 1) == 1 &&
             ::EVP_CIPHER_CTX_set_padding(context_, 0) == 1;
    }
  }
  [[nodiscard]] bool encrypt(span<std::byte> block) noexcept {
    RELOCO_UNSAFE("a context with its key; a whole block gives one, in the same place") {
      int written = 0;
      auto *const at = reinterpret_cast<unsigned char *>(block.data());
      return ::EVP_CipherUpdate(context_, at, &written, at, 16) == 1 && written == 16;
    }
  }

private:
  ::EVP_CIPHER_CTX *context_{nullptr};
};
using block_engine = openssl_block_engine;
#elif defined(RELOCO_CRYPTO_MBEDTLS)
using block_engine = one_key_blocks<psa_aes_blocks>;
#elif defined(RELOCO_CRYPTO_MBEDTLS_DIRECT)
class mbedtls_block_engine {
public:
  static constexpr bool supported = true;

  mbedtls_block_engine() noexcept {
    RELOCO_UNSAFE("this object's own") { ::mbedtls_aes_init(&context_); }
  }
  mbedtls_block_engine(const mbedtls_block_engine &) = delete;
  mbedtls_block_engine &operator=(const mbedtls_block_engine &) = delete;
  ~mbedtls_block_engine() {
    RELOCO_UNSAFE("initialized by the constructor; wipes the key") { ::mbedtls_aes_free(&context_); }
  }

  [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
    RELOCO_UNSAFE("an initialized context, and key has 16 bytes") {
      return ::mbedtls_aes_setkey_enc(&context_, reinterpret_cast<const unsigned char *>(key.data()), 128) == 0;
    }
  }
  [[nodiscard]] bool encrypt(span<std::byte> block) noexcept {
    RELOCO_UNSAFE("a context with its key; a block may be encrypted in place") {
      auto *const at = reinterpret_cast<unsigned char *>(block.data());
      return ::mbedtls_aes_crypt_ecb(&context_, MBEDTLS_AES_ENCRYPT, at, at) == 0;
    }
  }

private:
  ::mbedtls_aes_context context_{};
};
using block_engine = mbedtls_block_engine;
#elif defined(RELOCO_CRYPTO_BOTAN)
class botan_block_engine {
public:
  static constexpr bool supported = true;

  botan_block_engine() noexcept = default;
  botan_block_engine(const botan_block_engine &) = delete;
  botan_block_engine &operator=(const botan_block_engine &) = delete;
  ~botan_block_engine() {
    RELOCO_UNSAFE("null or what botan_block_cipher_init gave, freed and wiped here only") {
      (void)::botan_block_cipher_destroy(cipher_);
    }
  }

  [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
    RELOCO_UNSAFE("the object is written on success only, and key is read for its size") {
      return ::botan_block_cipher_init(&cipher_, "AES-128") == 0 &&
             ::botan_block_cipher_set_key(cipher_, reinterpret_cast<const std::uint8_t *>(key.data()), key.size()) == 0;
    }
  }
  [[nodiscard]] bool encrypt(span<std::byte> block) noexcept {
    RELOCO_UNSAFE("a cipher with its key; a block may be encrypted in place") {
      auto *const at = reinterpret_cast<std::uint8_t *>(block.data());
      return ::botan_block_cipher_encrypt_blocks(cipher_, at, at, 1) == 0;
    }
  }

private:
  ::botan_block_cipher_t cipher_{nullptr};
};
using block_engine = botan_block_engine;
#elif defined(RELOCO_CRYPTO_WOLFSSL) && defined(HAVE_AES_ECB)
class wolfssl_block_engine {
public:
  static constexpr bool supported = true;

  wolfssl_block_engine() noexcept = default;
  wolfssl_block_engine(const wolfssl_block_engine &) = delete;
  wolfssl_block_engine &operator=(const wolfssl_block_engine &) = delete;
  ~wolfssl_block_engine() {
    RELOCO_UNSAFE("freed and wiped here only, if it was initialized") {
      if (begun_) {
        ::wc_AesFree(&aes_);
      }
    }
  }

  [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
    RELOCO_UNSAFE("a member, which does not move; key has 16 bytes") {
      begun_ = ::wc_AesInit(&aes_, nullptr, INVALID_DEVID) == 0;
      return begun_ && ::wc_AesSetKey(&aes_, reinterpret_cast<const unsigned char *>(key.data()), 16, nullptr,
                                      AES_ENCRYPTION) == 0;
    }
  }
  [[nodiscard]] bool encrypt(span<std::byte> block) noexcept {
    RELOCO_UNSAFE("a context with its key; a block may be encrypted in place") {
      auto *const at = reinterpret_cast<unsigned char *>(block.data());
      return ::wc_AesEcbEncrypt(&aes_, at, at, 16) == 0;
    }
  }

private:
  ::Aes aes_{};
  bool begun_{false};
};
using block_engine = wolfssl_block_engine;
#elif defined(RELOCO_CRYPTO_GCRYPT)
class gcrypt_block_engine {
public:
  static constexpr bool supported = true;

  gcrypt_block_engine() noexcept = default;
  gcrypt_block_engine(const gcrypt_block_engine &) = delete;
  gcrypt_block_engine &operator=(const gcrypt_block_engine &) = delete;
  ~gcrypt_block_engine() {
    RELOCO_UNSAFE("null or what gcry_cipher_open gave, closed and wiped here only") { ::gcry_cipher_close(cipher_); }
  }

  [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
    RELOCO_UNSAFE("cipher_ is null on failure, and key is read for its size") {
      return gcrypt_ready() && ::gcry_cipher_open(&cipher_, ::GCRY_CIPHER_AES128, ::GCRY_CIPHER_MODE_ECB, 0) == 0 &&
             ::gcry_cipher_setkey(cipher_, key.data(), key.size()) == 0;
    }
  }
  [[nodiscard]] bool encrypt(span<std::byte> block) noexcept {
    RELOCO_UNSAFE("cipher_ is open and has its key; with no input given, the block is changed in place") {
      return ::gcry_cipher_encrypt(cipher_, block.data(), block.size(), nullptr, 0) == 0;
    }
  }

private:
  ::gcry_cipher_hd_t cipher_{nullptr};
};
using block_engine = gcrypt_block_engine;
#elif defined(RELOCO_CRYPTO_CNG)
using block_engine = one_key_blocks<cng_aes_blocks>;
#elif defined(RELOCO_CRYPTO_COMMONCRYPTO)
using block_engine = one_key_blocks<common_crypto_aes_blocks>;
#else
/** @brief reloco has no AES of its own, and a library may be built without this. */
struct no_block_engine {
  static constexpr bool supported = false;
  [[nodiscard]] bool begin(span<const std::byte>) noexcept { return false; }
  [[nodiscard]] bool encrypt(span<std::byte>) noexcept { return false; }
};
using block_engine = no_block_engine;
#endif

} // namespace reloco::detail
