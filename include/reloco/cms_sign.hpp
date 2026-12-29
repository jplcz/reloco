// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cms_sign.hpp
 * @brief Makes signed messages in CMS (RFC 5652), which `openssl cms -verify` and mail programs read, in memory of the
 * caller.
 *
 * @code
 * reloco::ecdsa_p256_signer me(secret);                    // signature.hpp; or ecdsa_p384_signer, ed25519_signer
 * reloco::cms_sign_options how;
 * how.detached = true;                                     // the content stays apart, as in a .p7s file
 * how.signing_time = now;
 * auto message = reloco::cms_sign(me, my_certificate, content, room, how);      // result<span>: the end of room
 * @endcode
 *
 * The room is for the certificates, the content unless it is detached, and up to 512 bytes, or 640 with P-384, plus the
 * name of the issuer. The hash is the one that goes with the key: SHA-256 with P-256, SHA-384 with P-384 and SHA-512
 * with Ed25519.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback (see `digest.hpp`).
 */

#include "array.hpp"
#include "civil_time.hpp"
#include "cms.hpp"
#include "der.hpp"
#include "detail/compat.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "signature.hpp"
#include "span.hpp"
#include "x509.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

struct RELOCO_POINTER cms_sign_options {
  bool detached{false};        ///< Leaves the content out of the message.
  bool with_certificate{true}; ///< Puts the signer's certificate in.
  optional<civil_time> signing_time{};
  span<const std::byte>
      more_certificates{};              ///< Such as those between the signer's and the root: DER, one after another.
  span<const std::byte> content_type{}; ///< The content of an object identifier of up to 64 bytes; empty: data.
};

namespace detail::cms {
/** @brief What goes with a kind of signer. */
template <typename Signer> struct signs_with;
template <> struct signs_with<ecdsa_p256_signer> {
  static constexpr hash_kind hash = hash_kind::sha256;
  static constexpr std::uint8_t digest = 1;
  static constexpr array<std::uint8_t, 8> oid{0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02};
};
template <> struct signs_with<ecdsa_p384_signer> {
  static constexpr hash_kind hash = hash_kind::sha384;
  static constexpr std::uint8_t digest = 2;
  static constexpr array<std::uint8_t, 8> oid{0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x03};
};
template <> struct signs_with<ed25519_signer> {
  static constexpr hash_kind hash = hash_kind::sha512;
  static constexpr std::uint8_t digest = 3;
  static constexpr array<std::uint8_t, 3> oid{0x2B, 0x65, 0x70};
};

/** @brief 1.2.840.113549.1.7.@p last, or what the options say. */
inline void write_type(der::writer &w, const cms_sign_options &how) noexcept {
  if (how.content_type.empty()) {
    w.oid(array<std::uint8_t, 9>{0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x07, 0x01});
  } else {
    w.value(der::tag::object_identifier, how.content_type);
  }
}
inline void write_digest_algorithm(der::writer &w, std::uint8_t which) noexcept {
  const std::size_t from = w.size();
  w.oid(array<std::uint8_t, 9>{0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, which});
  w.wrap(der::tag::sequence, from);
}
/** @brief Attribute 1.2.840.113549.1.9.@p which, whose value was written since @p from. */
inline void end_attribute(der::writer &w, std::size_t from, std::uint8_t which) noexcept {
  w.wrap(der::tag::set, from);
  w.oid(array<std::uint8_t, 9>{0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, which});
  w.wrap(der::tag::sequence, from);
}
/** @brief The attributes that are signed, as a SET: those that are longer come later, which is what DER wants, since
 * the lengths are the first bytes that differ. */
RELOCO_NOINLINE inline void write_attributes(der::writer &w, span<const std::byte> digest,
                                             const cms_sign_options &how) noexcept {
  // From the last to the first. The type has 15 bytes and its own, the time 28 or 30, and the digest 15 and its own.
  const std::size_t type = how.content_type.empty() ? 9 : how.content_type.size();
  const int year = how.signing_time.has_value() ? how.signing_time->year() : 0;
  const std::size_t time = !how.signing_time.has_value() ? 0 : year >= 1950 && year < 2050 ? 13 : 15;
  const std::size_t from = w.size();
  const unsigned place = type > digest.size() ? 0 : type > time && time != 0 ? 1 : 2;
  for (unsigned i = 0; i < 3; ++i) {
    if (i == place) {
      const std::size_t at = w.size();
      write_type(w, how);
      end_attribute(w, at, 3);
    }
    const std::size_t at = w.size();
    if (i == 0) {
      w.value(der::tag::octet_string, digest);
      end_attribute(w, at, 4);
    } else if (i == 1 && how.signing_time.has_value()) {
      w.time(*how.signing_time);
      end_attribute(w, at, 5);
    }
  }
  w.wrap(der::tag::set, from);
}

/** @brief The signature as CMS has it: ECDSA in DER. */
inline void write_signature(der::writer &w, const array<std::byte, 64> &s, bool ecdsa) noexcept {
  const std::size_t from = w.size();
  if (ecdsa) {
    w.positive(s.as_span().subspan(32));
    w.positive(s.as_span().first(32));
    w.wrap(der::tag::sequence, from);
  } else {
    w.raw(s.as_span());
  }
  w.wrap(der::tag::octet_string, from);
}
inline void write_signature(der::writer &w, const array<std::byte, 96> &s, bool) noexcept {
  const std::size_t from = w.size();
  w.positive(s.as_span().subspan(48));
  w.positive(s.as_span().first(48));
  w.wrap(der::tag::sequence, from);
  w.wrap(der::tag::octet_string, from);
}

/** @brief The key of the certificate is that of the signer. */
template <typename Signer>
[[nodiscard]] RELOCO_NOINLINE result<void> check_key(Signer &signer, const x509_public_key &key) noexcept {
  const auto mine = signer.public_key();
  if (!mine) {
    return reloco::unexpected(mine.error());
  }
  const x509_key_kind kind = signs_with<Signer>::digest == 1   ? x509_key_kind::ec_p256
                             : signs_with<Signer>::digest == 2 ? x509_key_kind::ec_p384
                                                               : x509_key_kind::ed25519;
  if (key.kind() != kind || !key.bits().equals(mine->as_span())) {
    return reloco::unexpected(error::invalid_argument);
  }
  return {};
}
/** @brief Signs the attributes, for which it takes the end of @p room. */
template <typename Signer>
[[nodiscard]] RELOCO_NOINLINE result<typename Signer::signature_type>
sign_attributes(Signer &signer, span<const std::byte> digest, span<std::byte> room,
                const cms_sign_options &how) noexcept {
  der::writer w(room);
  write_attributes(w, digest, how);
  const auto text = w.finish();
  if (!text) {
    return reloco::unexpected(text.error());
  }
  return signer.sign(*text);
}
/** @brief The digest of the content, on its own stack. */
template <hash_kind Hash>
[[nodiscard]] RELOCO_NOINLINE result<array<std::byte, hash_size(Hash)>>
digest_content(span<const std::byte> content) noexcept {
  hasher<Hash, false> h;
  return h.update(content).finish();
}
/** @brief SignerInfo. */
template <typename Signer>
[[nodiscard]] RELOCO_NOINLINE result<void> write_signer(der::writer &w, Signer &signer, const x509_certificate &who,
                                                        span<const std::byte> digest, span<std::byte> room,
                                                        const cms_sign_options &how) noexcept {
  using with = signs_with<Signer>;
  const auto signature = sign_attributes(signer, digest, room, how);
  if (!signature) {
    return reloco::unexpected(signature.error());
  }
  write_signature(w, *signature, with::digest != 3);
  std::size_t from = w.size();
  w.oid(with::oid);
  w.wrap(der::tag::sequence, from);
  write_attributes(w, digest, how);
  w.retag(der::context(0, true));
  write_digest_algorithm(w, with::digest);
  from = w.size();
  w.value(der::tag::integer, who.serial());
  w.raw(who.issuer().whole());
  w.wrap(der::tag::sequence, from);
  w.integer(1);
  w.wrap(der::tag::sequence);
  w.wrap(der::tag::set);
  return {};
}
} // namespace detail::cms

/**
 * @brief The message with @p content, signed by the owner of @p who, whose key @p signer has. It is at the end of
 * @p room, which must not overlap the others. `invalid_argument` if the certificate is for another key,
 * `capacity_exceeded` if the room is too small.
 */
template <typename Signer>
[[nodiscard]] result<span<const std::byte>>
cms_sign(Signer &signer, const x509_certificate &who, span<const std::byte> content,
         span<std::byte> room RELOCO_LIFETIMEBOUND, const cms_sign_options &how = {}) noexcept {
  using with = detail::cms::signs_with<Signer>;
  if (how.content_type.size() > 64) {
    return reloco::unexpected(error::invalid_argument);
  }
  RELOCO_RETURN_IF_ERROR(detail::cms::check_key(signer, who.public_key()));
  der::writer w(room);
  {
    const auto digest = detail::cms::digest_content<with::hash>(content);
    if (!digest) {
      return reloco::unexpected(digest.error());
    }
    RELOCO_RETURN_IF_ERROR(detail::cms::write_signer(w, signer, who, digest->as_span(), room, how));
  }
  std::size_t from = w.size();
  w.raw(how.more_certificates);
  if (how.with_certificate) {
    w.raw(who.whole());
  }
  if (w.size() != from) {
    w.wrap(der::context(0, true), from);
  }
  from = w.size();
  if (!how.detached) {
    w.value(der::tag::octet_string, content);
    w.wrap(der::context(0, true), from);
  }
  detail::cms::write_type(w, how);
  w.wrap(der::tag::sequence, from);
  from = w.size();
  detail::cms::write_digest_algorithm(w, with::digest);
  w.wrap(der::tag::set, from);
  w.integer(how.content_type.empty() ? 1 : 3);
  w.wrap(der::tag::sequence);
  w.wrap(der::context(0, true));
  w.oid(array<std::uint8_t, 9>{0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x07, 0x02});
  w.wrap(der::tag::sequence);
  const auto done = w.finish();
  if (!done) {
    return reloco::unexpected(done.error());
  }
  return span<const std::byte>(*done);
}

} // namespace reloco
