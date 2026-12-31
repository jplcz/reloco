// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file x509.hpp
 * @brief Reads X.509 certificates (RFC 5280) and public keys: views into the DER, no allocation.
 *
 * @code
 * auto c = reloco::x509_certificate::parse(der);           // result; der has to outlive it
 * c->subject().common_name();                              // optional<string_view>
 * c->not_after().to_rfc3339().view();
 * if (!c->matches_host("api.example.com")) ...             // by its alternative names, as browsers do
 * if (!c->is_valid_at(*reloco::civil_time::now())) ...
 * auto key = c->public_key().p256();                       // result: for ecdsa_p256_verifier
 * @endcode
 *
 * @warning Reading a certificate is not trusting it: anybody can write anything into one. Whether to trust it takes a
 * chain of signatures from a root that you know, the time, the name, constraints and revocation. For TLS leave all of
 * that to the TLS library (`io/tls.hpp`). `x509_verify.hpp` has the one step from a certificate to its issuer, for
 * devices with a fixed one.
 *
 * - `parse` checks the form of everything that has a function here, and gives `bad_message` for what is none. An
 *   extension that is marked critical and not known here makes `has_unknown_critical` true: then do not use it.
 * - The names of a subject may be in several alphabets of ASN.1. `x509_name` gives those in UTF-8 or ASCII as text.
 * - PEM is this in Base64 between two lines: `pem.hpp`. `x509_request.hpp` asks for a certificate.
 */

#include "array.hpp"
#include "civil_time.hpp"
#include "der.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "net/address.hpp"
#include "optional.hpp"
#include "rsa_key.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

enum class x509_key_kind : std::uint8_t { unknown, rsa, ec_p256, ec_p384, ec_p521, ed25519, ed448, x25519 };
enum class x509_signature_kind : std::uint8_t {
  unknown,
  rsa_sha256,
  rsa_sha384,
  rsa_sha512,
  rsa_pss_sha256, ///< The same hash everywhere, and a salt as long as the digest.
  rsa_pss_sha384,
  rsa_pss_sha512,
  rsa_pss, ///< With other parameters.
  ecdsa_sha256,
  ecdsa_sha384,
  ecdsa_sha512,
  ed25519,
  ed448,
};
/** @brief What the key of a certificate is for; the numbers are those of the bits. */
enum class x509_usage : std::uint8_t {
  digital_signature = 0,
  content_commitment = 1,
  key_encipherment = 2,
  data_encipherment = 3,
  key_agreement = 4,
  sign_certificates = 5,
  sign_revocations = 6,
};
/** @brief What a certificate is for. */
enum class x509_purpose : std::uint8_t {
  server = 1,
  client = 2,
  code_signing = 3,
  email = 4,
  time_stamping = 8,
  ocsp_signing = 9
};

/** @brief A public key: the SubjectPublicKeyInfo of a certificate, or of a file ("BEGIN PUBLIC KEY"). */
class RELOCO_POINTER x509_public_key {
public:
  constexpr x509_public_key() noexcept = default;
  [[nodiscard]] static RELOCO_API result<x509_public_key> parse(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept;

  [[nodiscard]] constexpr x509_key_kind kind() const noexcept { return kind_; }
  /** @brief All of it, as other libraries take it, and as pins of keys hash it. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> whole() const noexcept { return whole_; }
  /** @brief The key alone: a point, 32 bytes, or for RSA another sequence. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> bits() const noexcept { return bits_; }

  /** @brief The key for `ecdsa_p256_verifier`; `invalid_argument` if it is another kind, or compressed. */
  [[nodiscard]] RELOCO_API result<array<std::byte, 65>> p256() const noexcept;
  /** @brief The key for `ecdsa_p384_verifier`, as `p256`. */
  [[nodiscard]] RELOCO_API result<array<std::byte, 97>> p384() const noexcept;
  /** @brief The key for `rsa_verifier`; `invalid_argument` if it is another kind. */
  [[nodiscard]] RELOCO_LT_RETURN(input) RELOCO_API result<rsa_public_key> rsa() const noexcept;
  /** @brief The key for `ed25519_verifier`; `invalid_argument` if it is another kind. */
  [[nodiscard]] RELOCO_API result<array<std::byte, 32>> ed25519() const noexcept;

private:
  span<const std::byte> whole_ RELOCO_LT(input){};
  span<const std::byte> bits_ RELOCO_LT(input){};
  x509_key_kind kind_{x509_key_kind::unknown};
};

/** @brief One part of a name: which, and what. */
struct RELOCO_POINTER x509_name_part {
  span<const std::byte> oid{};
  der::value value RELOCO_LT(input){};

  /** @brief The text; nothing if it is neither UTF-8 nor ASCII. It may hold anything, line ends and zeros included. */
  [[nodiscard]] RELOCO_LT_RETURN(input) RELOCO_API optional<string_view> text() const noexcept;
};

/** @brief The name of a subject or an issuer. */
class RELOCO_POINTER x509_name {
public:
  constexpr x509_name() noexcept = default;
  /** @brief Of a Name, as `whole` gives it. */
  [[nodiscard]] static RELOCO_API result<x509_name> parse(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept;

  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> whole() const noexcept { return whole_; }
  [[nodiscard]] bool empty() const noexcept { return sets_.at_end(); }
  /** @brief The part 2.5.4.@p attribute: 3 is the common name, 6 the country, 10 the organization, 11 its unit. */
  [[nodiscard]] RELOCO_LT_RETURN(input) RELOCO_API optional<string_view> find(std::uint8_t attribute) const noexcept;
  [[nodiscard]] RELOCO_LT_RETURN(input) optional<string_view> common_name() const noexcept { return find(3); }
  [[nodiscard]] RELOCO_LT_RETURN(input) optional<string_view> organization() const noexcept { return find(10); }

  /** @brief Calls @p f with each `x509_name_part`, in their order. */
  template <typename F> void for_each(F &&f) const noexcept {
    der::reader sets = sets_;
    while (auto parts = sets.enter(der::tag::set)) { // parse has seen that they are good
      while (auto part = next_part(*parts)) {
        f(*part);
      }
    }
  }
  /** @brief Byte by byte, which is how an issuer is found; the same name in another alphabet is another. */
  friend bool operator==(const x509_name &a, const x509_name &b) noexcept { return a.whole_.equals(b.whole_); }
  friend bool operator!=(const x509_name &a, const x509_name &b) noexcept { return !(a == b); }

private:
  [[nodiscard]] static RELOCO_API result<x509_name_part> next_part(der::reader &set) noexcept;

  span<const std::byte> whole_ RELOCO_LT(input){};
  der::reader sets_ RELOCO_LT(input){};
};

struct RELOCO_POINTER x509_extension {
  span<const std::byte> oid{};
  bool critical{false};
  span<const std::byte> value{}; ///< Itself DER.

  /** @brief The next one of a list of extensions. */
  [[nodiscard]] static RELOCO_API result<x509_extension> read(der::reader &list) noexcept;
};

/** @brief A certificate; see the file comment. */
class RELOCO_POINTER x509_certificate {
public:
  /** @brief Reads the certificate that @p in is, all of it. */
  [[nodiscard]] static RELOCO_API result<x509_certificate>
  parse(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept;

  /** @brief All of it, as `parse` took it. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> whole() const noexcept { return whole_; }
  [[nodiscard]] constexpr unsigned version() const noexcept { return version_; } ///< 1 to 3.
  /** @brief The number that its issuer gave it, highest byte first. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> serial() const noexcept { return serial_; }
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr x509_name issuer() const noexcept { return issuer_; }
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr x509_name subject() const noexcept { return subject_; }
  [[nodiscard]] constexpr civil_time not_before() const noexcept { return not_before_; }
  [[nodiscard]] constexpr civil_time not_after() const noexcept { return not_after_; }
  [[nodiscard]] constexpr bool is_valid_at(const civil_time &t) const noexcept {
    return not_before_.unix_seconds() <= t.unix_seconds() && t.unix_seconds() <= not_after_.unix_seconds();
  }
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr x509_public_key public_key() const noexcept { return key_; }

  /** @brief What is signed, and with what. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> signed_part() const noexcept {
    return signed_part_;
  }
  [[nodiscard]] constexpr x509_signature_kind signature_kind() const noexcept { return signature_kind_; }
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> signature() const noexcept {
    return signature_;
  }

  /** @brief Whether it may issue others, by its basic constraints. */
  [[nodiscard]] constexpr bool is_authority() const noexcept { return authority_; }
  /** @brief How many authorities may be between this one and the last certificate; nothing: any number. */
  [[nodiscard]] constexpr optional<std::uint32_t> path_length() const noexcept { return path_length_; }
  /** @brief Whether the key may be used for that. A certificate that does not say allows everything. */
  [[nodiscard]] constexpr bool allows(x509_usage u) const noexcept {
    return !usage_.has_value() || (*usage_ >> static_cast<unsigned>(u) & 1U) != 0;
  }
  /** @brief Whether the certificate is for that. One that does not say is for everything. */
  [[nodiscard]] RELOCO_API bool allows(x509_purpose p) const noexcept;

  /** @brief The GeneralNames of the subject: `der::context(2, false)` is a DNS name, 7 an IP address, 6 an URI. At its
   * end if there are none. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr der::reader alternative_names() const noexcept { return names_; }
  /**
   * @brief Whether it is for @p host, a DNS name or an IP address, by the alternative names (RFC 9525): `*.example.com`
   * is for one label more, and the common name does not count.
   */
  [[nodiscard]] RELOCO_API bool matches_host(string_view host) const noexcept;

  /** @brief The extension with that object identifier (its content). */
  [[nodiscard]] RELOCO_LT_RETURN(input)
      RELOCO_API optional<x509_extension> extension(span<const std::byte> oid) const noexcept;
  /** @brief There is a critical extension that this file does not know: whoever does not either must refuse it. */
  [[nodiscard]] constexpr bool has_unknown_critical() const noexcept { return unknown_critical_; }

private:
  constexpr x509_certificate() noexcept = default;
  // Steps of their own, so that none has much on the stack; each says whether it went well.
  [[nodiscard]] RELOCO_API result<void> read(span<const std::byte> in RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept;
  [[nodiscard]] RELOCO_API bool read_outer(der::reader all RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept;
  [[nodiscard]] RELOCO_API bool read_version() noexcept;
  [[nodiscard]] RELOCO_API bool read_serial() noexcept;
  [[nodiscard]] RELOCO_API bool read_name(bool issuer) noexcept;
  [[nodiscard]] RELOCO_API bool read_times() noexcept;
  [[nodiscard]] RELOCO_API bool read_key() noexcept;
  [[nodiscard]] RELOCO_API result<void> read_rest() noexcept;
  [[nodiscard]] RELOCO_API result<void> read_extensions() noexcept;
  [[nodiscard]] RELOCO_API result<bool> read_known(unsigned number,
                                                   span<const std::byte> in RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept;

  span<const std::byte> whole_ RELOCO_LT(input){};
  span<const std::byte> signed_part_ RELOCO_LT(input){};
  span<const std::byte> signature_ RELOCO_LT(input){};
  span<const std::byte> serial_ RELOCO_LT(input){};
  x509_name issuer_ RELOCO_LT(input){};
  x509_name subject_ RELOCO_LT(input){};
  x509_public_key key_ RELOCO_LT(input){};
  der::reader extensions_ RELOCO_LT(input){}; ///< While reading: what is left of the signed part.
  der::reader names_ RELOCO_LT(input){};
  der::reader purposes_ RELOCO_LT(input){};
  civil_time not_before_{};
  civil_time not_after_{};
  optional<std::uint32_t> path_length_{};
  optional<std::uint32_t> usage_{};
  unsigned version_{1};
  x509_signature_kind signature_kind_{x509_signature_kind::unknown};
  bool authority_{false};
  bool unknown_critical_{false};
};

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "x509.ipp"
#endif

} // namespace reloco
