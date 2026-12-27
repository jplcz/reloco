// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file signature.hpp
 * @brief Signatures: Ed25519, and ECDSA with P-256 and SHA-256, by the crypto library of your choice.
 *
 * @code
 * reloco::ed25519_signer me(secret);                    // 32 random bytes; the object stays where it is made
 * auto key = me.public_key();                           // result: what the others need, 32 bytes
 * auto signature = me.sign(message);                    // result: 64 bytes
 *
 * reloco::ed25519_verifier them(*key);
 * if (!them.verify(message, *signature)) { ... }        // security_violation: they did not sign this message
 * @endcode
 *
 * - The secret is 32 bytes from a source fit for keys (`posix/entropy.hpp`, a hardware generator), nothing else. For
 *   ECDSA a few values, which random ones never hit in practice, are not keys: every function then gives
 *   `invalid_argument`.
 * - A public key says who signed only if you know whose it is: have it built in, or signed by one that is.
 * - A signature does not say when. Put a number or a time into the message to notice an old one.
 * - Do not take a signature for the name of a message: whoever has the key can make many for one message, and with
 *   ECDSA anybody can turn one into another.
 * - Ed25519 reads the message twice, so it has to be in memory. ECDSA only needs its digest, which `sha256_hasher` can
 *   make piece by piece: `sign_digest`, `verify_digest`. To sign something large with Ed25519, sign its digest and
 *   whatever says what it is.
 * - A public key for ECDSA has 65 bytes: 4, x and y (SEC 1, not compressed). Signatures are r and s, 64 bytes, as in
 *   JOSE, COSE and PKCS #11, and not the DER of X.509.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback.
 *
 * The library is chosen as for `digest.hpp`, whose table has the macros. What it cannot do does not compile: Mbed TLS
 * and Windows CNG have no Ed25519, `RELOCO_CRYPTO_CNG` can only verify ECDSA, and `RELOCO_CRYPTO_COMMONCRYPTO` has
 * neither. reloco's own code has Ed25519 only, with 1 KiB of working memory in the object.
 */

#include "array.hpp"
#include "constant_time.hpp"
#include "detail/assert.hpp"
#include "detail/crypto/pk_engine.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {
namespace detail {

template <pk_kind Kind> using pk_public_key = array<std::byte, pk_public_size(Kind)>;

/** @brief Whether @p secret is from 1 to the order of P-256 less 1. */
[[nodiscard]] inline bool is_p256_secret(span<const std::byte> secret) noexcept {
  constexpr array<std::uint8_t, 32> order{0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                          0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17,
                                          0x9E, 0x84, 0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x51};
  std::uint64_t any = 0;
  std::uint64_t borrow = 0;
  for (std::size_t i = order.size(); i-- != 0;) {
    const auto v = std::to_integer<std::uint64_t>(secret[i]);
    any |= v;
    borrow = ct_hide((v - order[i] - borrow) >> 63U);
  }
  return ((!ct_bool::is_zero(any)) & ct_bool(borrow != 0)).declassify();
}

/** @brief A secret key that signs; see `signature.hpp`. It stays where it is made. */
template <pk_kind Kind> class signer {
  static_assert(pk_engine<Kind>::signs, "signing with this needs a crypto library that can: define one of the "
                                        "RELOCO_CRYPTO_* macros (see signature.hpp and digest.hpp)");

public:
  static constexpr std::size_t secret_size = pk_secret_size;
  using public_key_type = pk_public_key<Kind>;
  using signature_type = array<std::byte, pk_signature_size>;

  /** @brief With @p secret, of `secret_size` bytes, which is copied, and wiped at the end. */
  explicit signer(span<const std::byte> secret) noexcept {
    RELOCO_ASSERT(secret.size() == secret_size, "signer: wrong size of key");
    secret_.as_span().copy_from(secret);
    if (Kind == pk_kind::ecdsa_p256 && !is_p256_secret(secret)) {
      why_ = error::invalid_argument;
    } else {
      ok_ = engine_.public_key(secret_.as_span(), key_.as_span());
    }
  }
  signer(const signer &) = delete;
  signer &operator=(const signer &) = delete;
  ~signer() { secure_wipe(secret_); }

  /** @brief The key to verify with. `unsupported_operation` if the library refuses, here and below. */
  [[nodiscard]] result<public_key_type> public_key() const noexcept {
    if (!ok_) {
      return reloco::unexpected(why_);
    }
    return key_;
  }
  [[nodiscard]] result<signature_type> sign(span<const std::byte> message) noexcept {
    if constexpr (Kind == pk_kind::ecdsa_p256) {
      const auto digest = sha256(message);
      if (!digest) {
        return reloco::unexpected(digest.error());
      }
      return raw(digest->as_span());
    } else {
      if (message.size() > pk_max_message) {
        return reloco::unexpected(error::message_too_large);
      }
      return raw(message);
    }
  }
  /** @brief Signs the message whose SHA-256 is @p digest. */
  template <pk_kind K = Kind, std::enable_if_t<K == pk_kind::ecdsa_p256, int> = 0>
  [[nodiscard]] result<signature_type> sign_digest(const sha256_digest &digest) noexcept {
    return raw(digest.as_span());
  }

private:
  [[nodiscard]] result<signature_type> raw(span<const std::byte> message) noexcept {
    if (!ok_) {
      return reloco::unexpected(why_);
    }
    signature_type out{};
    if (!engine_.sign(secret_.as_span(), key_.as_span(), message, out.as_span())) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return out;
  }

  pk_engine<Kind> engine_{};
  array<std::byte, secret_size> secret_{};
  public_key_type key_{};
  error why_{error::unsupported_operation};
  bool ok_{false};
};

/** @brief A public key that tells what its owner signed; see `signature.hpp`. It stays where it is made. */
template <pk_kind Kind> class verifier {
  static_assert(
      pk_engine<Kind>::verifies,
      "this kind of signature needs a crypto library: define one of the RELOCO_CRYPTO_* macros (see digest.hpp)");

public:
  using public_key_type = pk_public_key<Kind>;
  using signature_type = array<std::byte, pk_signature_size>;

  explicit verifier(const public_key_type &key) noexcept : key_(key) {}
  verifier(const verifier &) = delete;
  verifier &operator=(const verifier &) = delete;
  ~verifier() = default;

  /** @brief `security_violation` unless @p signature is one of the key's owner for @p message; also if the key is none.
   */
  [[nodiscard]] result<void> verify(span<const std::byte> message, const signature_type &signature) noexcept {
    if constexpr (Kind == pk_kind::ecdsa_p256) {
      const auto digest = sha256(message);
      if (!digest) {
        return reloco::unexpected(digest.error());
      }
      return raw(digest->as_span(), signature);
    } else {
      if (message.size() > pk_max_message) {
        return reloco::unexpected(error::message_too_large);
      }
      return raw(message, signature);
    }
  }
  /** @brief As `verify`, for the message whose SHA-256 is @p digest. */
  template <pk_kind K = Kind, std::enable_if_t<K == pk_kind::ecdsa_p256, int> = 0>
  [[nodiscard]] result<void> verify_digest(const sha256_digest &digest, const signature_type &signature) noexcept {
    return raw(digest.as_span(), signature);
  }

private:
  [[nodiscard]] result<void> raw(span<const std::byte> message, const signature_type &signature) noexcept {
    if (!engine_.verify(key_.as_span(), message, signature.as_span())) {
      return reloco::unexpected(error::security_violation);
    }
    return {};
  }

  pk_engine<Kind> engine_{};
  public_key_type key_;
};

} // namespace detail

using signature = array<std::byte, detail::pk_signature_size>;
using ed25519_public_key = detail::pk_public_key<detail::pk_kind::ed25519>;
using ed25519_signer = detail::signer<detail::pk_kind::ed25519>;
using ed25519_verifier = detail::verifier<detail::pk_kind::ed25519>;
using ecdsa_p256_public_key = detail::pk_public_key<detail::pk_kind::ecdsa_p256>;
using ecdsa_p256_signer = detail::signer<detail::pk_kind::ecdsa_p256>;
using ecdsa_p256_verifier = detail::verifier<detail::pk_kind::ecdsa_p256>;

} // namespace reloco
