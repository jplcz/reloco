// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file x509_verify.hpp
 * @brief Whether a certificate was signed by a key, or issued by another certificate: one step, for devices that know
 * their issuer.
 *
 * @code
 * auto ours = reloco::x509_certificate::parse(built_in);   // the authority that this device trusts
 * auto theirs = reloco::x509_certificate::parse(received);
 * if (!reloco::x509_check_issued(*theirs, *ours)) ...      // security_violation: not by them
 * if (theirs->has_unknown_critical() || !theirs->is_valid_at(now)) ...
 * @endcode
 *
 * This is one step and not all: it does not look at the time, the name, critical extensions, or whether the certificate
 * was revoked, and it does not go on to the issuer of the issuer. For TLS use the TLS library.
 *
 * It knows ECDSA with P-256 and P-384 and Ed25519, as far as the crypto library chosen for `signature.hpp` has them,
 * and RSA with keys of 2048 to 4096 bits if you give it a `rsa_verifier`, which may be some KiB large:
 *
 * @code
 * static reloco::rsa_verifier rsa;                         // rsa.hpp
 * auto ok = reloco::x509_check_issued(*theirs, *ours, rsa);
 * @endcode
 *
 * The hash is SHA-256, SHA-384 or SHA-512; for RSA with PSS the same everywhere, and the salt as long as the digest.
 * Everything else is `unsupported_operation`.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback.
 */

#include "der.hpp"
#include "detail/compat.hpp"
#include "detail/crypto/rsa_kind.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "signature.hpp"
#include "span.hpp"
#include "x509.hpp"

#include <cstddef>
#include <type_traits>

namespace reloco {

namespace detail::x509 {
/** @brief What was signed, in two pieces, and the signature. */
struct RELOCO_POINTER signed_text {
  span<const std::byte> first{};
  span<const std::byte> rest{};
  span<const std::byte> signature{};
  x509_signature_kind kind{x509_signature_kind::unknown};
};
[[nodiscard]] inline signed_text text_of(const x509_certificate &c RELOCO_LIFETIMEBOUND) noexcept {
  return {c.signed_part(), {}, c.signature(), c.signature_kind()};
}

/** @brief ECDSA with the crypto library, if it can do that. */
template <pk_kind Kind, typename Digest>
[[nodiscard]] RELOCO_NOINLINE result<void> check_ecdsa(span<const std::byte> signature, const x509_public_key &key,
                                                       const Digest &digest) noexcept {
  if constexpr (pk_engine<Kind>::verifies) {
    constexpr bool p384 = Kind == pk_kind::ecdsa_p384;
    result<pk_public_key<Kind>> point = reloco::unexpected(error::security_violation);
    result<array<std::byte, pk_signature_size(Kind)>> s = reloco::unexpected(error::security_violation);
    if constexpr (p384) {
      point = key.p384();
      s = der::read_ecdsa_p384(signature);
    } else {
      point = key.p256();
      s = der::read_ecdsa_p256(signature);
    }
    if (!point || !s) {
      return reloco::unexpected(error::security_violation);
    }
    verifier<Kind> v(*point);
    return v.verify_digest(digest, *s);
  } else {
    (void)signature;
    (void)key;
    (void)digest;
    return reloco::unexpected(error::unsupported_operation);
  }
}
/** @brief The text has to be in one piece, in `first`. */
template <pk_kind Kind>
[[nodiscard]] RELOCO_NOINLINE result<void> check_ed25519(const signed_text &t, const x509_public_key &key) noexcept {
  if constexpr (pk_engine<Kind>::verifies) {
    const auto point = key.ed25519();
    reloco::signature s{};
    if (!point || t.signature.size() != s.size()) {
      return reloco::unexpected(error::security_violation);
    }
    s.as_span().copy_from(t.signature);
    verifier<Kind> v(*point);
    return v.verify(t.first, s);
  } else {
    (void)t;
    (void)key;
    return reloco::unexpected(error::unsupported_operation);
  }
}

/** @brief The digest of what was signed, on its own stack. */
template <hash_kind Kind>
[[nodiscard]] RELOCO_NOINLINE result<array<std::byte, hash_size(Kind)>> digest_of(const signed_text &t) noexcept {
  hasher<Kind, false> h;
  return h.update(t.first).update(t.rest).finish();
}

/** @brief Stands for no `rsa_verifier`. */
struct no_rsa {};

/** @brief Whether the signature is for @p digest, whose hash goes with it. */
template <typename Digest, typename Rsa>
[[nodiscard]] result<void> check_digest(const signed_text &t, const x509_public_key &key, const Digest &digest,
                                        Rsa &rsa) noexcept {
  using kind = x509_signature_kind;
  if (key.kind() == x509_key_kind::ec_p256) {
    return check_ecdsa<pk_kind::ecdsa_p256>(t.signature, key, digest);
  }
  if (key.kind() == x509_key_kind::ec_p384) {
    return check_ecdsa<pk_kind::ecdsa_p384>(t.signature, key, digest);
  }
  if constexpr (std::is_same_v<Rsa, no_rsa>) {
    (void)rsa;
    return reloco::unexpected(error::unsupported_operation);
  } else {
    const auto numbers = key.rsa();
    if (!numbers) {
      return reloco::unexpected(error::security_violation);
    }
    const bool pss = t.kind == kind::rsa_pss_sha256 || t.kind == kind::rsa_pss_sha384 || t.kind == kind::rsa_pss_sha512;
    const auto ok = rsa.verify_digest(*numbers, pss ? rsa_padding::pss : rsa_padding::pkcs1, digest, t.signature);
    return !ok && ok.error() == error::invalid_argument ? reloco::unexpected(error::unsupported_operation) : ok;
  }
}
template <hash_kind Hash, typename Rsa>
[[nodiscard]] RELOCO_NOINLINE result<void> check_text(const signed_text &t, const x509_public_key &key,
                                                      Rsa &rsa) noexcept {
  const auto digest = digest_of<Hash>(t);
  if (!digest) {
    return reloco::unexpected(digest.error());
  }
  return check_digest(t, key, *digest, rsa);
}

/** @brief How long the digest is that a signature of @p k with @p key is for; 0 if this cannot check it. */
template <typename Rsa>
[[nodiscard]] constexpr std::size_t digest_size(x509_signature_kind k, const x509_public_key &key) noexcept {
  using kind = x509_signature_kind;
  const bool ecdsa = key.kind() == x509_key_kind::ec_p256 || key.kind() == x509_key_kind::ec_p384;
  const bool is_rsa = key.kind() == x509_key_kind::rsa && !std::is_same_v<Rsa, no_rsa>;
  if ((ecdsa && k == kind::ecdsa_sha256) || (is_rsa && (k == kind::rsa_sha256 || k == kind::rsa_pss_sha256))) {
    return 32;
  }
  if ((ecdsa && k == kind::ecdsa_sha384) || (is_rsa && (k == kind::rsa_sha384 || k == kind::rsa_pss_sha384))) {
    return 48;
  }
  if ((ecdsa && k == kind::ecdsa_sha512) || (is_rsa && (k == kind::rsa_sha512 || k == kind::rsa_pss_sha512))) {
    return 64;
  }
  return 0;
}

template <typename Rsa>
[[nodiscard]] result<void> check(const signed_text &t, const x509_public_key &key, Rsa &rsa) noexcept {
  if (t.kind == x509_signature_kind::ed25519 && key.kind() == x509_key_kind::ed25519) {
    return check_ed25519<pk_kind::ed25519>(t, key);
  }
  switch (digest_size<Rsa>(t.kind, key)) {
  case 32:
    return check_text<hash_kind::sha256>(t, key, rsa);
  case 48:
    return check_text<hash_kind::sha384>(t, key, rsa);
  case 64:
    return check_text<hash_kind::sha512>(t, key, rsa);
  default:
    return reloco::unexpected(error::unsupported_operation);
  }
}

[[nodiscard]] inline bool may_issue(const x509_certificate &c, const x509_certificate &issuer) noexcept {
  return c.issuer() == issuer.subject() && issuer.is_authority() && issuer.allows(x509_usage::sign_certificates);
}
} // namespace detail::x509

/** @brief Whether the owner of @p key signed @p c: `security_violation` if not, `unsupported_operation` if this cannot
 * tell. */
[[nodiscard]] inline result<void> x509_check_signature(const x509_certificate &c, const x509_public_key &key) noexcept {
  detail::x509::no_rsa none;
  return detail::x509::check(detail::x509::text_of(c), key, none);
}
/** @brief The same, also for RSA: @p rsa is a `rsa_verifier`. */
template <typename Rsa>
[[nodiscard]] result<void> x509_check_signature(const x509_certificate &c, const x509_public_key &key,
                                                Rsa &rsa) noexcept {
  return detail::x509::check(detail::x509::text_of(c), key, rsa);
}

/** @brief Whether @p issuer issued @p c: it has that name, it may issue certificates, and the signature is by its key.
 */
[[nodiscard]] inline result<void> x509_check_issued(const x509_certificate &c,
                                                    const x509_certificate &issuer) noexcept {
  if (!detail::x509::may_issue(c, issuer)) {
    return reloco::unexpected(error::security_violation);
  }
  return x509_check_signature(c, issuer.public_key());
}
/** @brief The same, also for RSA: @p rsa is a `rsa_verifier`. */
template <typename Rsa>
[[nodiscard]] result<void> x509_check_issued(const x509_certificate &c, const x509_certificate &issuer,
                                             Rsa &rsa) noexcept {
  if (!detail::x509::may_issue(c, issuer)) {
    return reloco::unexpected(error::security_violation);
  }
  return x509_check_signature(c, issuer.public_key(), rsa);
}

} // namespace reloco
