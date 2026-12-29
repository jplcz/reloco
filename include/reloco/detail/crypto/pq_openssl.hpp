// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pq_openssl.hpp
 * @brief OpenSSL 3.5 or later behind `ml_kem.hpp` and `ml_dsa.hpp`. LibreSSL, BoringSSL and AWS-LC have other functions
 * for these, which are not used here. */

#include "../../lifetime.hpp"
#include "../../mem.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "pq_kind.hpp"

#include <openssl/opensslv.h>
#if OPENSSL_VERSION_NUMBER >= 0x30500000L && !defined(LIBRESSL_VERSION_NUMBER) && !defined(OPENSSL_IS_BORINGSSL)
#define RELOCO_DETAIL_OPENSSL_HAS_PQ 1
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/params.h>
#else
#define RELOCO_DETAIL_OPENSSL_HAS_PQ 0
#endif

#include <cstddef>

namespace reloco::detail {
#if RELOCO_DETAIL_OPENSSL_HAS_PQ

/** @brief A key by the name of its algorithm, and what works with it. */
class openssl_pq_key {
public:
  openssl_pq_key() noexcept = default;
  openssl_pq_key(const openssl_pq_key &) = delete;
  openssl_pq_key &operator=(const openssl_pq_key &) = delete;
  ~openssl_pq_key() { drop(); }

  [[nodiscard]] bool load_seed(const char *algorithm, span<const std::byte> seed) noexcept {
    drop();
    RELOCO_UNSAFE("objects of ours, freed by drop; the seed is only read") {
      context_ = unsafe_unbound(::EVP_PKEY_CTX_new_from_name(nullptr, algorithm, nullptr)); // keeps no name
      if (context_ == nullptr || ::EVP_PKEY_fromdata_init(context_) != 1) {
        return false;
      }
      ::OSSL_PARAM parameters[2] = {
          ::OSSL_PARAM_construct_octet_string("seed", const_cast<unsigned char *>(bytes(seed)), seed.size()),
          ::OSSL_PARAM_construct_end()};
      return ::EVP_PKEY_fromdata(context_, &key_, EVP_PKEY_KEYPAIR, parameters) == 1;
    }
  }
  [[nodiscard]] bool load_public(const char *algorithm, span<const std::byte> key) noexcept {
    drop();
    RELOCO_UNSAFE("the key is read for its size; what is made is freed by drop") {
      key_ = unsafe_unbound(
          ::EVP_PKEY_new_raw_public_key_ex(nullptr, algorithm, nullptr, bytes(key), key.size())); // a copy
      return key_ != nullptr;
    }
  }
  [[nodiscard]] bool public_key(span<std::byte> out) noexcept {
    RELOCO_UNSAFE("key_ is a key, and out is written for its size") {
      std::size_t size = out.size();
      return ::EVP_PKEY_get_raw_public_key(key_, writable(out), &size) == 1 && size == out.size();
    }
  }
  [[nodiscard]] bool encapsulate(span<const std::byte> random, span<std::byte> ciphertext,
                                 span<std::byte> secret) noexcept {
    RELOCO_UNSAFE("key_ is a key; every buffer is used for its size") {
      if (!begin()) {
        return false;
      }
      ::OSSL_PARAM parameters[2] = {
          ::OSSL_PARAM_construct_octet_string("ikme", const_cast<unsigned char *>(bytes(random)), random.size()),
          ::OSSL_PARAM_construct_end()};
      std::size_t size = ciphertext.size();
      std::size_t secret_size = secret.size();
      return ::EVP_PKEY_encapsulate_init(context_, parameters) == 1 &&
             ::EVP_PKEY_encapsulate(context_, writable(ciphertext), &size, writable(secret), &secret_size) == 1 &&
             size == ciphertext.size() && secret_size == secret.size();
    }
  }
  [[nodiscard]] bool decapsulate(span<const std::byte> ciphertext, span<std::byte> secret) noexcept {
    RELOCO_UNSAFE("key_ is a key; every buffer is used for its size") {
      std::size_t size = secret.size();
      return begin() && ::EVP_PKEY_decapsulate_init(context_, nullptr) == 1 &&
             ::EVP_PKEY_decapsulate(context_, writable(secret), &size, bytes(ciphertext), ciphertext.size()) == 1 &&
             size == secret.size();
    }
  }
  [[nodiscard]] bool sign(span<const std::byte> message, span<std::byte> out) noexcept {
    RELOCO_UNSAFE("key_ is a key; every buffer is used for its size") {
      std::size_t size = out.size();
      digest_ = ::EVP_MD_CTX_new();
      return digest_ != nullptr && ::EVP_DigestSignInit(digest_, nullptr, nullptr, nullptr, key_) == 1 &&
             ::EVP_DigestSign(digest_, writable(out), &size, bytes(message), message.size()) == 1 && size == out.size();
    }
  }
  [[nodiscard]] bool verify(span<const std::byte> message, span<const std::byte> signature) noexcept {
    RELOCO_UNSAFE("key_ is a key; every buffer is read for its size") {
      digest_ = ::EVP_MD_CTX_new();
      return digest_ != nullptr && ::EVP_DigestVerifyInit(digest_, nullptr, nullptr, nullptr, key_) == 1 &&
             ::EVP_DigestVerify(digest_, bytes(signature), signature.size(), bytes(message), message.size()) == 1;
    }
  }

private:
  void drop() noexcept {
    RELOCO_UNSAFE("each is null or made here, and freed here only; the library wipes private keys") {
      ::EVP_PKEY_CTX_free(context_);
      ::EVP_MD_CTX_free(digest_);
      ::EVP_PKEY_free(key_);
    }
    context_ = nullptr;
    digest_ = nullptr;
    key_ = nullptr;
  }
  [[nodiscard]] bool begin() noexcept {
    RELOCO_UNSAFE("context_ is null or ours, and key_ is a key") {
      ::EVP_PKEY_CTX_free(context_);
      context_ = ::EVP_PKEY_CTX_new_from_pkey(nullptr, key_, nullptr);
    }
    return context_ != nullptr;
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }
  [[nodiscard]] static unsigned char *writable(span<std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be written as unsigned char") { return reinterpret_cast<unsigned char *>(v.data()); }
  }

  ::EVP_PKEY *key_{nullptr};
  ::EVP_PKEY_CTX *context_{nullptr};
  ::EVP_MD_CTX *digest_{nullptr};
};

template <kem_kind Kind> class kem_engine {
public:
  static constexpr const char *name = "OpenSSL";
  static constexpr bool available = true;

  [[nodiscard]] bool public_key(span<const std::byte> seed, span<std::byte> out) noexcept {
    return key_.load_seed(algorithm, seed) && key_.public_key(out);
  }
  [[nodiscard]] bool encapsulate(span<const std::byte> key, span<const std::byte> random, span<std::byte> ciphertext,
                                 span<std::byte> secret) noexcept {
    return key_.load_public(algorithm, key) && key_.encapsulate(random, ciphertext, secret);
  }
  [[nodiscard]] bool decapsulate(span<const std::byte> seed, span<const std::byte> ciphertext,
                                 span<std::byte> secret) noexcept {
    return key_.load_seed(algorithm, seed) && key_.decapsulate(ciphertext, secret);
  }

private:
  static constexpr const char *algorithm = Kind == kem_kind::ml_kem_512   ? "ML-KEM-512"
                                           : Kind == kem_kind::ml_kem_768 ? "ML-KEM-768"
                                                                          : "ML-KEM-1024";
  openssl_pq_key key_{};
};
template <ml_dsa_kind Kind> class ml_dsa_engine {
public:
  static constexpr const char *name = "OpenSSL";
  static constexpr bool available = true;

  [[nodiscard]] bool public_key(span<const std::byte> seed, span<std::byte> out) noexcept {
    return key_.load_seed(algorithm, seed) && key_.public_key(out);
  }
  [[nodiscard]] bool sign(span<const std::byte> seed, span<const std::byte> message, span<std::byte> out) noexcept {
    return key_.load_seed(algorithm, seed) && key_.sign(message, out);
  }
  [[nodiscard]] bool verify(span<const std::byte> key, span<const std::byte> message,
                            span<const std::byte> signature) noexcept {
    return key_.load_public(algorithm, key) && key_.verify(message, signature);
  }

private:
  static constexpr const char *algorithm = Kind == ml_dsa_kind::ml_dsa_44   ? "ML-DSA-44"
                                           : Kind == ml_dsa_kind::ml_dsa_65 ? "ML-DSA-65"
                                                                            : "ML-DSA-87";
  openssl_pq_key key_{};
};

#else
template <kem_kind Kind> using kem_engine = no_pq_engine<Kind>;
template <ml_dsa_kind Kind> using ml_dsa_engine = no_pq_engine<Kind>;
#endif
} // namespace reloco::detail
