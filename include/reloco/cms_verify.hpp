// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cms_verify.hpp
 * @brief Whether somebody signed a message in CMS or PKCS #7 (`cms.hpp`).
 *
 * @code
 * auto message = reloco::cms_signed_data::parse(der);
 * auto signer = message->first_signer();
 * if (!reloco::cms_check_signature(*signer, content, key)) ...       // security_violation; key: a x509_public_key
 *
 * reloco::sha256_hasher h;                                           // or for content that comes in pieces
 * h.update(first).update(second);                                    // with the hash that signer->digest_kind() says
 * if (!reloco::cms_check_digest(*signer, *h.finish(), key)) ...
 *
 * static reloco::rsa_verifier rsa;                                   // rsa.hpp: also for keys of RSA
 * auto ok = reloco::cms_check_signature(*signer, content, key, rsa);
 * @endcode
 *
 * Whose key it is, is up to you: see the warning in `cms.hpp`. What can be checked is what `x509_verify.hpp` can:
 * ECDSA, Ed25519 and RSA with SHA-256, SHA-384 and SHA-512. Everything else is `unsupported_operation`. Ed25519 needs
 * what is signed in one piece: give some hundred bytes of @p room for a copy of the signed attributes, or it is
 * `capacity_exceeded`.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback (see `digest.hpp`).
 */

#include "array.hpp"
#include "cms.hpp"
#include "detail/compat.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "span.hpp"
#include "x509.hpp"
#include "x509_verify.hpp"

#include <cstddef>
#include <type_traits>

namespace reloco {

namespace detail::cms {
inline constexpr array<std::byte, 1> set_tag{std::byte{0x31}};

/** @brief Whether the signature is for the attributes, which say that @p digest is that of the content. */
template <typename Rsa>
[[nodiscard]] result<void> check_attributes(const cms_signer &signer, span<const std::byte> digest,
                                            const x509_public_key &key, Rsa &rsa, span<std::byte> room) noexcept {
  const auto expected = signer.message_digest();
  if (!expected || !signer.has_content_type()) {
    return reloco::unexpected(error::bad_message);
  }
  if (!expected->equals(digest)) {
    return reloco::unexpected(error::security_violation);
  }
  const span<const std::byte> part = signer.signed_part();
  detail::x509::signed_text t{set_tag.as_span(), part, signer.signature(), signer.signature_kind()};
  if (t.kind == x509_signature_kind::ed25519) {
    if (room.size() <= part.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    room[0] = set_tag[0];
    room.subspan(1, part.size()).copy_from(part);
    t.first = room.first(part.size() + 1);
    t.rest = {};
  }
  return detail::x509::check(t, key, rsa);
}
template <hash_kind Hash, typename Rsa>
[[nodiscard]] RELOCO_NOINLINE result<void> check_content(const cms_signer &signer, span<const std::byte> content,
                                                         const x509_public_key &key, Rsa &rsa,
                                                         span<std::byte> room) noexcept {
  const auto digest = detail::x509::digest_of<Hash>({content, {}, {}, x509_signature_kind::unknown});
  if (!digest) {
    return reloco::unexpected(digest.error());
  }
  return check_attributes(signer, digest->as_span(), key, rsa, room);
}

template <typename Rsa>
[[nodiscard]] result<void> check(const cms_signer &signer, span<const std::byte> content, const x509_public_key &key,
                                 Rsa &rsa, span<std::byte> room) noexcept {
  if (!signer.has_signed_attributes()) {
    return detail::x509::check({content, {}, signer.signature(), signer.signature_kind()}, key, rsa);
  }
  switch (signer.digest_kind()) {
  case cms_digest_kind::sha256:
    return check_content<hash_kind::sha256>(signer, content, key, rsa, room);
  case cms_digest_kind::sha384:
    return check_content<hash_kind::sha384>(signer, content, key, rsa, room);
  case cms_digest_kind::sha512:
    return check_content<hash_kind::sha512>(signer, content, key, rsa, room);
  case cms_digest_kind::unknown:
    break;
  }
  return reloco::unexpected(error::unsupported_operation);
}
template <std::size_t N, typename Rsa>
[[nodiscard]] result<void> check_digest(const cms_signer &signer, const array<std::byte, N> &digest,
                                        const x509_public_key &key, Rsa &rsa, span<std::byte> room) noexcept {
  static_assert(N == 32 || N == 48 || N == 64, "a digest of SHA-256, SHA-384 or SHA-512");
  if (signer.digest_kind() == cms_digest_kind::unknown) {
    return reloco::unexpected(error::unsupported_operation);
  }
  if (N != 16 + 16 * static_cast<std::size_t>(signer.digest_kind())) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (signer.has_signed_attributes()) {
    return check_attributes(signer, digest.as_span(), key, rsa, room);
  }
  if (detail::x509::digest_size<Rsa>(signer.signature_kind(), key) != N) {
    return reloco::unexpected(error::unsupported_operation);
  }
  return detail::x509::check_digest(detail::x509::signed_text{{}, {}, signer.signature(), signer.signature_kind()}, key,
                                    digest, rsa);
}
} // namespace detail::cms

/** @brief Whether the owner of @p key signed @p content as @p signer: `security_violation` if not, `bad_message` if the
 * signed attributes are not as they must be, `unsupported_operation` if this cannot tell. */
[[nodiscard]] inline result<void> cms_check_signature(const cms_signer &signer, span<const std::byte> content,
                                                      const x509_public_key &key, span<std::byte> room = {}) noexcept {
  detail::x509::no_rsa none;
  return detail::cms::check(signer, content, key, none, room);
}
/** @brief The same, also for RSA: @p rsa is a `rsa_verifier`. */
template <typename Rsa, std::enable_if_t<!std::is_convertible_v<Rsa &, span<std::byte>>, int> = 0>
[[nodiscard]] result<void> cms_check_signature(const cms_signer &signer, span<const std::byte> content,
                                               const x509_public_key &key, Rsa &rsa,
                                               span<std::byte> room = {}) noexcept {
  return detail::cms::check(signer, content, key, rsa, room);
}

/** @brief `cms_check_signature` for content whose digest is @p digest, by the hash that `signer.digest_kind()` says;
 * `invalid_argument` if it has another size. */
template <std::size_t N>
[[nodiscard]] result<void> cms_check_digest(const cms_signer &signer, const array<std::byte, N> &digest,
                                            const x509_public_key &key, span<std::byte> room = {}) noexcept {
  detail::x509::no_rsa none;
  return detail::cms::check_digest(signer, digest, key, none, room);
}
/** @brief The same, also for RSA: @p rsa is a `rsa_verifier`. */
template <std::size_t N, typename Rsa, std::enable_if_t<!std::is_convertible_v<Rsa &, span<std::byte>>, int> = 0>
[[nodiscard]] result<void> cms_check_digest(const cms_signer &signer, const array<std::byte, N> &digest,
                                            const x509_public_key &key, Rsa &rsa, span<std::byte> room = {}) noexcept {
  return detail::cms::check_digest(signer, digest, key, rsa, room);
}

} // namespace reloco
