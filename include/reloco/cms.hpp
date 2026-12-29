// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cms.hpp
 * @brief Reads signed messages in CMS (RFC 5652), also known as PKCS #7: `.p7s` and `.p7m` files, S/MIME, signed
 * firmware and kernel modules. Views into the DER, no allocation.
 *
 * @code
 * auto message = reloco::cms_signed_data::parse(der);      // result; der has to outlive it
 * auto signer = message->first_signer();                   // result
 * auto who = message->find_certificate(*signer);           // result: if it is in there
 * if (!reloco::x509_check_issued(*who, authority)) ...     // x509_verify.hpp: is it one that you trust?
 * auto content = message->content();                       // optional: none if it is apart, in a file of its own
 * if (!reloco::cms_check_signature(*signer, *content, who->public_key())) ...   // cms_verify.hpp
 * @endcode
 *
 * @warning Reading a message is not trusting it, and neither is a good signature: it only says that the owner of that
 * key signed it. The certificates in a message are whatever its author put there. Know the key, or check that somebody
 * you trust issued the certificate, for this purpose, and that it is still valid.
 *
 * - It has to be DER. `openssl cms -stream` and some mail programs write BER, which is `bad_message`.
 * - Encrypted messages are `unsupported_operation`, as is everything that is not SignedData.
 * - `cms_sign.hpp` makes them. PEM is this in Base64 between two lines: `base64.hpp`.
 */

#include "array.hpp"
#include "civil_time.hpp"
#include "der.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "x509.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

enum class cms_digest_kind : std::uint8_t { unknown, sha256, sha384, sha512 };

/** @brief One who signed a message, and what goes with the signature. */
class RELOCO_POINTER cms_signer {
public:
  /** @brief The certificate of the signer by its issuer and number; or else it goes by `key_identifier`. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr optional<x509_name> issuer() const noexcept { return issuer_; }
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> serial() const noexcept {
    return issuer_.has_value() ? id_ : span<const std::byte>();
  }
  /** @brief The SubjectKeyIdentifier that the certificate has; empty if it goes by its issuer. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> key_identifier() const noexcept {
    return issuer_.has_value() ? span<const std::byte>() : id_;
  }
  [[nodiscard]] RELOCO_API bool has_certificate(const x509_certificate &c) const noexcept;

  /** @brief With what the content is hashed. */
  [[nodiscard]] constexpr cms_digest_kind digest_kind() const noexcept { return digest_kind_; }
  [[nodiscard]] constexpr x509_signature_kind signature_kind() const noexcept { return signature_kind_; }
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> signature() const noexcept {
    return signature_;
  }

  /** @brief Whether the signature is for attributes, one of which is the digest of the content. Without them it is for
   * the content alone, and somebody who has such a message can pass its attributes off as the content of another: if
   * all who sign for you have them, insist on it. */
  [[nodiscard]] constexpr bool has_signed_attributes() const noexcept { return !signed_.empty(); }
  /** @brief The value of the signed attribute with that object identifier (its content). `not_found` if it is not
   * there, and `bad_message` if it is there twice or has not one value. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<der::value> signed_attribute(span<const std::byte> oid) const noexcept {
    return attribute(signed_, oid);
  }
  /** @brief One that anybody could have added, such as a time stamp, which has a signature of its own. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<der::value> unsigned_attribute(
      span<const std::byte> oid) const noexcept {
    return attribute(unsigned_, oid);
  }
  /** @brief When it was signed, as the signer says. */
  [[nodiscard]] RELOCO_API result<civil_time> signing_time() const noexcept;
  /** @brief The digest of the content that the signer saw: `not_found` without signed attributes. */
  [[nodiscard]] RELOCO_LT_RETURN(input) RELOCO_API result<span<const std::byte>> message_digest() const noexcept;

  /** @brief What is signed if there are signed attributes: 0x31, which stands for the first byte, and these. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> signed_part() const noexcept {
    return signed_.empty() ? signed_ : signed_.subspan(1);
  }
  /** @brief Whether the signed attributes name the type that the message has, as they must. */
  [[nodiscard]] RELOCO_API bool has_content_type() const noexcept;
  /** @brief The type of the content, as in the message. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> content_type() const noexcept { return type_; }

private:
  friend class cms_signed_data;
  constexpr cms_signer() noexcept = default;
  [[nodiscard]] RELOCO_API bool read(span<const std::byte> in RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept;
  [[nodiscard]] RELOCO_API bool read_id(der::reader &in) noexcept;
  [[nodiscard]] RELOCO_API bool read_kinds(span<const std::byte> digest, span<const std::byte> signature) noexcept;
  [[nodiscard]] static RELOCO_API result<der::value> attribute(span<const std::byte> in RELOCO_LIFETIMEBOUND,
                                                               span<const std::byte> oid) noexcept;

  optional<x509_name> issuer_ RELOCO_LT(input){};
  span<const std::byte> id_ RELOCO_LT(input){};
  span<const std::byte> signed_ RELOCO_LT(input){}; ///< With tag and length.
  span<const std::byte> unsigned_ RELOCO_LT(input){};
  span<const std::byte> signature_ RELOCO_LT(input){};
  span<const std::byte> type_ RELOCO_LT(input){};
  cms_digest_kind digest_kind_{cms_digest_kind::unknown};
  x509_signature_kind signature_kind_{x509_signature_kind::unknown};
};

/** @brief A signed message; see the file comment. */
class RELOCO_POINTER cms_signed_data {
public:
  /** @brief Reads the message that @p in is, all of it. */
  [[nodiscard]] static RELOCO_API result<cms_signed_data> parse(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept;

  /** @brief The object identifier of what the content is (its content); see `is_data`. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> content_type() const noexcept { return type_; }
  /** @brief Whether the content is just data, 1.2.840.113549.1.7.1. */
  [[nodiscard]] RELOCO_API bool is_data() const noexcept;
  /** @brief What was signed; none if it is apart. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr optional<span<const std::byte>> content() const noexcept {
    return content_;
  }

  /** @brief All certificates that came with it, one value after the other, for `x509_certificate::parse`. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr der::reader certificates() const noexcept { return certificates_; }
  /** @brief All who signed it. There may be none, for a file that only has certificates. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr der::reader signers() const noexcept { return signers_; }

  /** @brief The next of @p signers, as `signers()` gives them; none at the end. */
  [[nodiscard]] RELOCO_LT_RETURN(input)
      RELOCO_API result<optional<cms_signer>> next_signer(der::reader &signers) const noexcept;
  /** @brief The first who signed; `not_found` if there is none. */
  [[nodiscard]] RELOCO_LT_RETURN(input) RELOCO_API result<cms_signer> first_signer() const noexcept;
  /** @brief The certificate of @p signer, if it came with the message; `not_found` if not. */
  [[nodiscard]] RELOCO_LT_RETURN(input)
      RELOCO_API result<x509_certificate> find_certificate(const cms_signer &signer) const noexcept;

private:
  constexpr cms_signed_data() noexcept = default;
  [[nodiscard]] RELOCO_API result<void> read(span<const std::byte> in RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept;
  [[nodiscard]] RELOCO_API bool read_content(der::reader &in) noexcept;

  span<const std::byte> type_ RELOCO_LT(input){};
  optional<span<const std::byte>> content_ RELOCO_LT(input){};
  der::reader certificates_ RELOCO_LT(input){};
  der::reader signers_ RELOCO_LT(input){};
};

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "cms.ipp"
#endif

} // namespace reloco
