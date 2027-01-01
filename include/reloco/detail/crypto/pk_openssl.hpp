// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pk_openssl.hpp
 * @brief OpenSSL 1.1.1 or later, LibreSSL, BoringSSL and AWS-LC, behind `signature.hpp` and `key_exchange.hpp`. Keys of
 * P-256 go in as DER, the one way that all of these versions share. */

#include "../../array.hpp"
#include "../../lifetime.hpp"
#include "../../mem.hpp"
#include "../../secure_wipe.hpp"
#include "../../span.hpp"
#include "../assert.hpp"
#include "../compat.hpp"
#include "pk_kind.hpp"

#include <openssl/bn.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/x509.h>

#include <cstddef>

namespace reloco::detail {

template <pk_kind Kind> class openssl_pk_engine {
public:
  static constexpr const char *name = "OpenSSL";
  static constexpr bool verifies = true;
  static constexpr bool signs = true;

  openssl_pk_engine() noexcept = default;
  openssl_pk_engine(const openssl_pk_engine &) = delete;
  openssl_pk_engine &operator=(const openssl_pk_engine &) = delete;
  ~openssl_pk_engine() { drop(); }

  [[nodiscard]] bool public_key(span<const std::byte> secret, span<std::byte> out) noexcept {
    if (!load_secret(secret)) {
      return false;
    }
    if constexpr (is_ecdsa(Kind)) {
      array<std::byte, spki.size() + pk_public_size(Kind)> der{};
      RELOCO_UNSAFE("written for its size, which is asked for first") {
        unsigned char *to = reinterpret_cast<unsigned char *>(der.data());
        if (::i2d_PUBKEY(key_, nullptr) != static_cast<int>(der.size()) ||
            ::i2d_PUBKEY(key_, &to) != static_cast<int>(der.size())) {
          return false;
        }
      }
      out.copy_from(der.as_span().subspan(spki.size()));
      return true;
    } else {
      RELOCO_UNSAFE("key_ is a key, and out is written for its size") {
        std::size_t size = out.size();
        return ::EVP_PKEY_get_raw_public_key(key_, reinterpret_cast<unsigned char *>(out.data()), &size) == 1 &&
               size == out.size();
      }
    }
  }
  [[nodiscard]] bool sign(span<const std::byte> secret, span<const std::byte>, span<const std::byte> message,
                          span<std::byte> out) noexcept {
    if (!load_secret(secret)) {
      return false;
    }
    RELOCO_UNSAFE("key_ is a key; every buffer is used for its size, and what is made is freed by drop") {
      auto *const to = reinterpret_cast<unsigned char *>(out.data());
      if constexpr (is_ecdsa(Kind)) {
        array<unsigned char, 112> der{};
        std::size_t size = der.size();
        context_ = ::EVP_PKEY_CTX_new(key_, nullptr);
        if (context_ == nullptr || ::EVP_PKEY_sign_init(context_) != 1 ||
            ::EVP_PKEY_sign(context_, der.data(), &size, bytes(message), message.size()) != 1) {
          return false;
        }
        const unsigned char *from = der.data();
        signature_ = unsafe_unbound(::d2i_ECDSA_SIG(nullptr, &from, static_cast<long>(size))); // a copy
        if (signature_ == nullptr) {
          return false;
        }
        const ::BIGNUM *r = nullptr;
        const ::BIGNUM *s = nullptr;
        ::ECDSA_SIG_get0(signature_, &r, &s);
        return ::BN_bn2binpad(r, to, half) == half && ::BN_bn2binpad(s, to + half, half) == half;
      } else {
        std::size_t size = out.size();
        digest_ = ::EVP_MD_CTX_new();
        return digest_ != nullptr && ::EVP_DigestSignInit(digest_, nullptr, nullptr, nullptr, key_) == 1 &&
               ::EVP_DigestSign(digest_, to, &size, bytes(message), message.size()) == 1 && size == out.size();
      }
    }
  }
  [[nodiscard]] bool verify(span<const std::byte> key, span<const std::byte> message,
                            span<const std::byte> signature) noexcept {
    if (!load_public(key)) {
      return false;
    }
    RELOCO_UNSAFE("key_ is a key; every buffer is read for its size, and what is made is freed by drop") {
      if constexpr (is_ecdsa(Kind)) {
        signature_ = ::ECDSA_SIG_new();
        ::BIGNUM *const r = ::BN_bin2bn(bytes(signature), half, nullptr);
        ::BIGNUM *const s = ::BN_bin2bn(bytes(signature) + half, half, nullptr);
        if (signature_ == nullptr || r == nullptr || s == nullptr || ::ECDSA_SIG_set0(signature_, r, s) != 1) {
          ::BN_free(r);
          ::BN_free(s);
          return false;
        }
        array<unsigned char, 112> der{};
        const int size = ::i2d_ECDSA_SIG(signature_, nullptr);
        if (size <= 0 || static_cast<std::size_t>(size) > der.size()) {
          return false;
        }
        unsigned char *to = der.data();
        context_ = ::EVP_PKEY_CTX_new(key_, nullptr);
        return ::i2d_ECDSA_SIG(signature_, &to) == size && context_ != nullptr &&
               ::EVP_PKEY_verify_init(context_) == 1 &&
               ::EVP_PKEY_verify(context_, der.data(), static_cast<std::size_t>(size), bytes(message),
                                 message.size()) == 1;
      } else {
        digest_ = ::EVP_MD_CTX_new();
        return digest_ != nullptr && ::EVP_DigestVerifyInit(digest_, nullptr, nullptr, nullptr, key_) == 1 &&
               ::EVP_DigestVerify(digest_, bytes(signature), signature.size(), bytes(message), message.size()) == 1;
      }
    }
  }
  [[nodiscard]] bool agree(span<const std::byte> secret, span<const std::byte> key, span<std::byte> out) noexcept {
    if (!load_secret(secret)) {
      return false;
    }
    RELOCO_UNSAFE("key_ is a key; peer_ is freed by drop, and out is written for its size") {
      std::size_t size = out.size();
      peer_ = make_public(key);
      context_ = ::EVP_PKEY_CTX_new(key_, nullptr);
      return peer_ != nullptr && context_ != nullptr && ::EVP_PKEY_derive_init(context_) == 1 &&
             ::EVP_PKEY_derive_set_peer(context_, peer_) == 1 &&
             ::EVP_PKEY_derive(context_, reinterpret_cast<unsigned char *>(out.data()), &size) == 1 &&
             size == out.size();
    }
  }

private:
  static constexpr int id = Kind == pk_kind::ed25519 ? EVP_PKEY_ED25519 : EVP_PKEY_X25519; // of raw keys
  static constexpr int half = static_cast<int>(pk_secret_size(Kind));                      // of a signature
  /** @brief What comes before a point in a SubjectPublicKeyInfo: "an EC key, of prime256v1", or secp384r1. */
  [[nodiscard]] static constexpr auto make_spki() noexcept {
    if constexpr (Kind == pk_kind::ecdsa_p384) {
      return array<unsigned char, 23>{0x30, 0x76, 0x30, 0x10, 0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02,
                                      0x01, 0x06, 0x05, 0x2B, 0x81, 0x04, 0x00, 0x22, 0x03, 0x62, 0x00};
    } else {
      return array<unsigned char, 26>{0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01,
                                      0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00};
    }
  }
  static constexpr auto spki = make_spki();
  /** @brief What comes before and after the number in an ECPrivateKey without its public key. */
  static constexpr array<unsigned char, 7> sec1_head{0x30, Kind == pk_kind::ecdsa_p384 ? 0x3E : 0x31, 0x02, 0x01, 0x01,
                                                     0x04, static_cast<unsigned char>(half)};
  [[nodiscard]] static constexpr auto make_sec1_tail() noexcept {
    if constexpr (Kind == pk_kind::ecdsa_p384) {
      return array<unsigned char, 9>{0xA0, 0x07, 0x06, 0x05, 0x2B, 0x81, 0x04, 0x00, 0x22};
    } else {
      return array<unsigned char, 12>{0xA0, 0x0A, 0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07};
    }
  }
  static constexpr auto sec1_tail = make_sec1_tail();

  void drop() noexcept {
    RELOCO_UNSAFE("each is null or made here, and freed here only; the library wipes private keys") {
      ::EVP_PKEY_CTX_free(context_);
      ::EVP_MD_CTX_free(digest_);
      ::ECDSA_SIG_free(signature_);
      ::EVP_PKEY_free(peer_);
      ::EVP_PKEY_free(key_);
    }
    context_ = nullptr;
    digest_ = nullptr;
    signature_ = nullptr;
    peer_ = nullptr;
    key_ = nullptr;
  }
  [[nodiscard]] bool load_secret(span<const std::byte> secret) noexcept {
    drop();
    if constexpr (is_ecdsa(Kind)) {
      array<unsigned char, sec1_head.size() + pk_secret_size(Kind) + sec1_tail.size()> der{};
      der.as_span().first(sec1_head.size()).copy_from(sec1_head.as_span());
      for (std::size_t i = 0; i < secret.size(); ++i) {
        der[sec1_head.size() + i] = std::to_integer<unsigned char>(secret[i]);
      }
      der.as_span().subspan(sec1_head.size() + pk_secret_size(Kind)).copy_from(sec1_tail.as_span());
      RELOCO_UNSAFE("der is read for its size; the key is freed by drop") {
        const unsigned char *from = der.data();
        key_ = unsafe_unbound(::d2i_PrivateKey(EVP_PKEY_EC, nullptr, &from, static_cast<long>(der.size()))); // a copy
      }
      secure_wipe(der);
    } else {
      RELOCO_UNSAFE("secret is read for its size; the key is freed by drop") {
        key_ = unsafe_unbound(::EVP_PKEY_new_raw_private_key(id, nullptr, bytes(secret), secret.size())); // a copy
      }
    }
    return key_ != nullptr;
  }
  [[nodiscard]] bool load_public(span<const std::byte> key) noexcept {
    drop();
    key_ = make_public(key);
    return key_ != nullptr;
  }
  /** @brief A public key, which is the caller's to free; null if it is none, such as a point that is not on the curve.
   */
  [[nodiscard]] static ::EVP_PKEY *make_public(span<const std::byte> key) noexcept {
    if constexpr (is_ecdsa(Kind)) {
      array<unsigned char, spki.size() + pk_public_size(Kind)> der{};
      der.as_span().first(spki.size()).copy_from(spki.as_span());
      for (std::size_t i = 0; i < key.size(); ++i) {
        der[spki.size() + i] = std::to_integer<unsigned char>(key[i]);
      }
      RELOCO_UNSAFE("der is read for its size; the library checks the point") {
        const unsigned char *from = der.data();
        return unsafe_unbound(::d2i_PUBKEY(nullptr, &from, static_cast<long>(der.size()))); // a copy
      }
    } else {
      RELOCO_UNSAFE("key is read for its size") {
        return unsafe_unbound(::EVP_PKEY_new_raw_public_key(id, nullptr, bytes(key), key.size())); // a copy
      }
    }
  }
  [[nodiscard]] static const unsigned char *bytes(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("bytes may be read as unsigned char") { return reinterpret_cast<const unsigned char *>(v.data()); }
  }

  ::EVP_PKEY *key_{nullptr};
  ::EVP_PKEY *peer_{nullptr};
  ::EVP_PKEY_CTX *context_{nullptr};
  ::EVP_MD_CTX *digest_{nullptr};
  ::ECDSA_SIG *signature_{nullptr};
};

} // namespace reloco::detail
