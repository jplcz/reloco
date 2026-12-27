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
 * ECDSA with P-256 and SHA-256, and Ed25519, as far as the crypto library chosen for `signature.hpp` has them;
 * everything else is `unsupported_operation`.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback.
 */

#include "der.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "signature.hpp"
#include "x509.hpp"

#include <cstddef>

namespace reloco {

namespace detail::x509 {
/** @brief With the crypto library, if it can do that. */
template <pk_kind Kind>
[[nodiscard]] RELOCO_NOINLINE result<void> check(const pk_public_key<Kind> &key, span<const std::byte> message,
                                                 const reloco::signature &s) noexcept {
  if constexpr (pk_engine<Kind>::verifies) {
    verifier<Kind> v(key);
    return v.verify(message, s);
  } else {
    (void)key;
    (void)message;
    (void)s;
    return reloco::unexpected(error::unsupported_operation);
  }
}
} // namespace detail::x509

/** @brief Whether the owner of @p key signed @p c: `security_violation` if not, `unsupported_operation` if this cannot
 * tell. */
[[nodiscard]] inline result<void> x509_check_signature(const x509_certificate &c, const x509_public_key &key) noexcept {
  if (c.signature_kind() == x509_signature_kind::ecdsa_sha256 && key.kind() == x509_key_kind::ec_p256) {
    const auto point = key.p256();
    const auto s = der::read_ecdsa_p256(c.signature());
    if (!point || !s) {
      return reloco::unexpected(error::security_violation);
    }
    return detail::x509::check<detail::pk_kind::ecdsa_p256>(*point, c.signed_part(), *s);
  }
  if (c.signature_kind() == x509_signature_kind::ed25519 && key.kind() == x509_key_kind::ed25519) {
    const auto point = key.ed25519();
    signature s{};
    if (!point || c.signature().size() != s.size()) {
      return reloco::unexpected(error::security_violation);
    }
    s.as_span().copy_from(c.signature());
    return detail::x509::check<detail::pk_kind::ed25519>(*point, c.signed_part(), s);
  }
  return reloco::unexpected(error::unsupported_operation);
}

/** @brief Whether @p issuer issued @p c: it has that name, it may issue certificates, and the signature is by its key.
 */
[[nodiscard]] inline result<void> x509_check_issued(const x509_certificate &c,
                                                    const x509_certificate &issuer) noexcept {
  if (c.issuer() != issuer.subject() || !issuer.is_authority() || !issuer.allows(x509_usage::sign_certificates)) {
    return reloco::unexpected(error::security_violation);
  }
  return x509_check_signature(c, issuer.public_key());
}

} // namespace reloco
