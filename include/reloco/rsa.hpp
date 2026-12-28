// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rsa.hpp
 * @brief Checks signatures of RSA, by the crypto library of your choice: PKCS #1 v1.5 and PSS, with SHA-256, SHA-384 or
 * SHA-512, and keys of 2048 to 4096 bits.
 *
 * @code
 * static reloco::rsa_verifier rsa;                                   // it may have some KiB of working memory
 * const auto key = reloco::rsa_public_key::parse(der);               // or {modulus, exponent}
 * const auto digest = reloco::sha256(message);
 * if (!rsa.verify_digest(*key, reloco::rsa_padding::pkcs1, *digest, signature)) ...    // security_violation
 * @endcode
 *
 * This is for what others signed: certificates (`x509_verify.hpp`), tokens, updates. For something new take Ed25519 or
 * ECDSA (`signature.hpp`), whose keys and signatures are much shorter; so reloco does not sign with RSA.
 *
 * - Which padding and which hash it is has to come with the key, and not from the message: an attacker writes the
 *   message.
 * - PSS has the same hash everywhere and a salt as long as the digest, as in TLS and JOSE.
 *
 * | Library | The object |
 * |---|---|
 * | OpenSSL, Mbed TLS (with PSA or without), wolfSSL, Windows CNG | about 550 bytes, or what the library's key has |
 * | Botan, libgcrypt | some pointers |
 * | reloco's own | 3.7 KiB |
 *
 * CommonCrypto has no signatures, and the PSA of Mbed TLS takes only keys whose bits are a multiple of 8, as all in use
 * have. The library is chosen as for `digest.hpp`.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback.
 */

#include "detail/crypto/rsa_engine.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "rsa_key.hpp"
#include "span.hpp"

#include <cstddef>

namespace reloco {

/** @brief Checks signatures of RSA; see `rsa.hpp`. It keeps nothing from one to the next, and stays where it is made.
 */
class rsa_verifier {
  static_assert(detail::rsa_engine::verifies, "the crypto library was built without RSA");

public:
  static constexpr std::size_t min_bits = 2048;
  static constexpr std::size_t max_bits = 8 * detail::rsa_max_bytes;

  rsa_verifier() noexcept = default;
  rsa_verifier(const rsa_verifier &) = delete;
  rsa_verifier &operator=(const rsa_verifier &) = delete;
  ~rsa_verifier() = default;

  /** @brief `security_violation` unless @p signature is one of the key's owner for the message with this @p digest;
   * `invalid_argument` if the key has another size, or is none: the modulus is odd, the exponent too, from 3 on, and
   * shorter than 5 bytes. */
  [[nodiscard]] result<void> verify_digest(const rsa_public_key &key, rsa_padding padding, const sha256_digest &digest,
                                           span<const std::byte> signature) noexcept {
    return check(key, padding, detail::hash_kind::sha256, digest.as_span(), signature);
  }
  [[nodiscard]] result<void> verify_digest(const rsa_public_key &key, rsa_padding padding, const sha384_digest &digest,
                                           span<const std::byte> signature) noexcept {
    return check(key, padding, detail::hash_kind::sha384, digest.as_span(), signature);
  }
  [[nodiscard]] result<void> verify_digest(const rsa_public_key &key, rsa_padding padding, const sha512_digest &digest,
                                           span<const std::byte> signature) noexcept {
    return check(key, padding, detail::hash_kind::sha512, digest.as_span(), signature);
  }

private:
  [[nodiscard]] static span<const std::byte> without_zeros(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    while (!v.empty() && v[0] == std::byte{0}) {
      v = v.subspan(1);
    }
    return v;
  }
  [[nodiscard]] static bool is_odd(span<const std::byte> v) noexcept {
    return !v.empty() && (v[v.size() - 1] & std::byte{1}) != std::byte{0};
  }
  [[nodiscard]] result<void> check(const rsa_public_key &key, rsa_padding padding, detail::hash_kind hash,
                                   span<const std::byte> digest, span<const std::byte> signature) noexcept {
    detail::rsa_question q;
    q.modulus = without_zeros(key.modulus);
    q.exponent = without_zeros(key.exponent);
    q.padding = padding;
    q.hash = hash;
    q.digest = digest;
    q.signature = signature;
    if (!is_odd(q.modulus) || !is_odd(q.exponent) || q.modulus.size() < min_bits / 8 ||
        (q.modulus.size() == min_bits / 8 && (q.modulus[0] & std::byte{0x80}) == std::byte{0}) ||
        q.modulus.size() > max_bits / 8 || q.exponent.size() > 4 ||
        (q.exponent.size() == 1 && q.exponent[0] == std::byte{1})) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (signature.size() != q.modulus.size() || !engine_.verify(q)) {
      return reloco::unexpected(error::security_violation);
    }
    return {};
  }

  detail::rsa_engine engine_{};
};

/** @brief Whether the chosen library was built with RSA, for code that can do without. */
inline constexpr bool can_verify_rsa = detail::rsa_engine::verifies;

} // namespace reloco
