// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file x509_request.hpp
 * @brief Requests for certificates (PKCS #10, RFC 2986): a device makes its own key, which never leaves it, and asks an
 * authority to certify it. Without allocating.
 *
 * @code
 * reloco::ecdsa_p256_signer me(secret);                     // signature.hpp; or ecdsa_p384_signer, ed25519_signer
 * const reloco::array<reloco::string_view, 2> hosts{"pump-7.example.com", "192.168.1.7"};
 * reloco::x509_request_options what;
 * what.common_name = "pump-7";
 * what.organization = "Example";
 * what.hosts = hosts;
 * auto der = reloco::x509_make_request(me, what, room);     // result<span>: the end of room
 * auto n = reloco::pem_write("CERTIFICATE REQUEST", *der, text);                 // pem.hpp
 *
 * auto asked = reloco::x509_request::parse(received);       // and what an authority does
 * if (!reloco::x509_check_request(*asked)) ...              // security_violation: whoever sent it has not the key
 * @endcode
 *
 * Without hosts a request has 200 to 300 bytes and its names; the room is used twice, so it need not be larger.
 *
 * A good signature says that the sender has the secret key, and nothing about who it is: that is for the authority to
 * find out, before it certifies any of the names.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code signs and checks. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback (see `digest.hpp`).
 */

#include "array.hpp"
#include "der.hpp"
#include "detail/compat.hpp"
#include "detail/crypto/signs_with.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "net/address.hpp"
#include "optional.hpp"
#include "signature.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "x509.hpp"
#include "x509_verify.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief What a certificate should say. Each text of the name has up to 64 bytes of UTF-8, or is empty and left out.
 */
struct RELOCO_POINTER x509_request_options {
  string_view common_name{};
  string_view organization{};
  string_view unit{};
  string_view country{};           ///< Two letters.
  string_view serial_number{};     ///< Of the device: letters, digits, and some signs. Not that of the certificate.
  span<const string_view> hosts{}; ///< DNS names and IP addresses that it is for.
  span<const x509_purpose> purposes{};
};

/** @brief A request that somebody sent. */
class RELOCO_POINTER x509_request {
public:
  [[nodiscard]] static result<x509_request> parse(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
    x509_request r;
    if (!r.read_outer(der::reader(in)) || !r.read_version() || !r.read_subject() || !r.read_key() ||
        !r.read_attributes()) {
      return reloco::unexpected(error::bad_message);
    }
    return r;
  }

  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr x509_name subject() const noexcept { return subject_; }
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr x509_public_key public_key() const noexcept { return key_; }
  /** @brief The GeneralNames that it asks for, as `x509_certificate::alternative_names`. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr der::reader alternative_names() const noexcept { return names_; }
  /** @brief All extensions that it asks for: each is a sequence of an object identifier, perhaps `critical`, and an
   * octet string. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr der::reader extensions() const noexcept { return extensions_; }

  /** @brief What is signed, and with what. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> signed_part() const noexcept {
    return signed_part_;
  }
  [[nodiscard]] constexpr x509_signature_kind signature_kind() const noexcept { return kind_; }
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> signature() const noexcept {
    return signature_;
  }

private:
  constexpr x509_request() noexcept = default;
  // Each says whether it went well.
  [[nodiscard]] bool read_outer(der::reader all RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    auto parts = all.enter(der::tag::sequence);
    if (!parts || !all.at_end()) {
      return false;
    }
    const auto inner = parts->next(der::tag::sequence);
    const auto a = parts->next(der::tag::sequence);
    const auto s = parts->bits();
    if (!inner || !a || !s || s->unused != 0 || !parts->at_end()) {
      return false;
    }
    const auto kind = detail::x509::read_signature_kind(a->whole);
    if (!kind) {
      return false;
    }
    signed_part_ = inner->whole;
    extensions_ = der::reader(inner->content);
    kind_ = *kind;
    signature_ = s->bytes;
    return true;
  }
  [[nodiscard]] bool read_version() noexcept {
    const auto version = extensions_.integer();
    return version && *version == 0;
  }
  [[nodiscard]] RELOCO_NOINLINE bool read_subject() noexcept {
    const auto v = extensions_.next(der::tag::sequence);
    const auto name = v ? x509_name::parse(v->whole) : result<x509_name>(reloco::unexpected(v.error()));
    if (name) {
      subject_ = *name;
    }
    return name.has_value();
  }
  [[nodiscard]] RELOCO_NOINLINE bool read_key() noexcept {
    const auto v = extensions_.next(der::tag::sequence);
    const auto key = v ? x509_public_key::parse(v->whole) : result<x509_public_key>(reloco::unexpected(v.error()));
    if (key) {
      key_ = *key;
    }
    return key.has_value();
  }
  [[nodiscard]] RELOCO_NOINLINE bool read_attributes() noexcept {
    const auto all = extensions_.enter(der::context(0, true));
    if (!all || !extensions_.at_end()) {
      return false;
    }
    extensions_ = der::reader();
    bool seen = false;
    for (der::reader left = *all; !left.at_end();) {
      auto one = left.enter(der::tag::sequence);
      const auto oid = one ? one->oid() : result<span<const std::byte>>(reloco::unexpected(one.error()));
      auto values = oid ? one->enter(der::tag::set) : result<der::reader>(reloco::unexpected(oid.error()));
      if (!values || !one->at_end()) {
        return false;
      }
      if (der::is_oid(*oid, array<std::uint8_t, 9>{0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, 0x0E})) {
        const auto list = values->enter(der::tag::sequence);
        if (seen || !list || !values->at_end()) { // two could be read in two ways
          return false;
        }
        seen = true;
        extensions_ = *list;
      }
    }
    return read_extensions();
  }
  [[nodiscard]] RELOCO_NOINLINE bool read_extensions() noexcept {
    bool named = false;
    for (der::reader left = extensions_; !left.at_end();) {
      auto one = left.enter(der::tag::sequence);
      const auto oid = one ? one->oid() : result<span<const std::byte>>(reloco::unexpected(one.error()));
      if (!oid || (one->next_is(der::tag::boolean) && !one->boolean())) {
        return false;
      }
      const auto value = one->octets();
      if (!value || !one->at_end()) {
        return false;
      }
      if (der::is_oid(*oid, array<std::uint8_t, 3>{0x55, 0x1D, 0x11})) {
        der::reader in(*value);
        const auto names = in.enter(der::tag::sequence);
        if (named || !names || !in.at_end()) {
          return false;
        }
        for (der::reader rest = *names; !rest.at_end();) {
          if (!rest.next()) {
            return false;
          }
        }
        named = true;
        names_ = *names;
      }
    }
    return true;
  }

  span<const std::byte> signed_part_ RELOCO_LT(input){};
  span<const std::byte> signature_ RELOCO_LT(input){};
  x509_name subject_ RELOCO_LT(input){};
  x509_public_key key_ RELOCO_LT(input){};
  der::reader extensions_ RELOCO_LT(input){}; ///< While reading: what is left of the signed part.
  der::reader names_ RELOCO_LT(input){};
  x509_signature_kind kind_{x509_signature_kind::unknown};
};

namespace detail::x509 {

/** @brief Part 2.5.4.@p which of a name; nothing for an empty text. */
inline void write_name_part(der::writer &w, std::uint8_t which, string_view text) noexcept {
  if (text.empty()) {
    return;
  }
  const std::size_t from = w.size();
  // Countries and serial numbers are PrintableStrings by definition.
  w.value(which == 5 || which == 6 ? der::tag::printable_string : der::tag::utf8_string, text.as_bytes());
  w.oid(array<std::uint8_t, 3>{0x55, 0x04, which});
  w.wrap(der::tag::sequence, from);
  w.wrap(der::tag::set, from);
}
inline void write_subject(der::writer &w, const x509_request_options &o) noexcept {
  const std::size_t from = w.size();
  write_name_part(w, 5, o.serial_number);
  write_name_part(w, 3, o.common_name);
  write_name_part(w, 11, o.unit);
  write_name_part(w, 10, o.organization);
  write_name_part(w, 6, o.country);
  w.wrap(der::tag::sequence, from);
}
template <std::size_t N> void write_address(der::writer &w, const array<std::uint8_t, N> &address) noexcept {
  const std::size_t from = w.size();
  for (std::size_t i = N; i-- != 0;) {
    w.byte(address[i]);
  }
  w.wrap(der::context(7, false), from);
}
inline void write_host(der::writer &w, string_view host) noexcept {
  if (const auto v4 = net::detail::parse_ipv4(host); v4) {
    write_address(w, *v4);
  } else if (const auto v6 = net::detail::parse_ipv6(host); v6) {
    write_address(w, *v6);
  } else {
    w.value(der::context(2, false), host.as_bytes());
  }
}
/** @brief Extension 2.5.29.@p which, whose value was written since @p from. */
inline void end_extension(der::writer &w, std::size_t from, std::uint8_t which) noexcept {
  w.wrap(der::tag::sequence, from);
  w.wrap(der::tag::octet_string, from);
  w.oid(array<std::uint8_t, 3>{0x55, 0x1D, which});
  w.wrap(der::tag::sequence, from);
}
/** @brief The attributes, with one that asks for extensions if there are any. */
RELOCO_NOINLINE inline void write_attributes(der::writer &w, const x509_request_options &o) noexcept {
  const std::size_t all = w.size();
  if (!o.purposes.empty()) {
    const std::size_t from = w.size();
    for (std::size_t i = o.purposes.size(); i-- != 0;) {
      w.oid(array<std::uint8_t, 8>{0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, static_cast<std::uint8_t>(o.purposes[i])});
    }
    end_extension(w, from, 37);
  }
  if (!o.hosts.empty()) {
    const std::size_t from = w.size();
    for (std::size_t i = o.hosts.size(); i-- != 0;) {
      write_host(w, o.hosts[i]);
    }
    end_extension(w, from, 17);
  }
  if (w.size() != all) {
    w.wrap(der::tag::sequence, all);
    w.wrap(der::tag::set, all);
    w.oid(array<std::uint8_t, 9>{0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, 0x0E});
    w.wrap(der::tag::sequence, all);
  }
  w.wrap(der::context(0, true), all);
}
/** @brief What is signed: CertificationRequestInfo. */
template <typename Signer>
void write_request_info(der::writer &w, span<const std::byte> key, const x509_request_options &o) noexcept {
  const std::size_t from = w.size();
  write_attributes(w, o);
  write_public_key<Signer>(w, key);
  write_subject(w, o);
  w.integer(0);
  w.wrap(der::tag::sequence, from);
}

[[nodiscard]] constexpr bool is_printable(char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
         string_view(" '()+,-./:=?").find(c) != string_view::npos;
}
[[nodiscard]] inline bool all_printable(string_view text) noexcept {
  for (const char c : text) {
    if (!is_printable(c)) {
      return false;
    }
  }
  return true;
}
[[nodiscard]] inline bool is_host(string_view host) noexcept {
  for (const char c : host) {
    if (c <= ' ' || c > '~') { // a name in another alphabet is written as `xn--...`
      return false;
    }
  }
  return !host.empty() && host.size() <= 253;
}
[[nodiscard]] inline bool is_good(const x509_request_options &o) noexcept {
  for (const string_view host : o.hosts) {
    if (!is_host(host)) {
      return false;
    }
  }
  for (const string_view text : {o.common_name, o.organization, o.unit}) {
    if (text.size() > 64 || !text.is_valid_utf8()) {
      return false;
    }
  }
  return (o.country.empty() || o.country.size() == 2) && all_printable(o.country) && o.serial_number.size() <= 64 &&
         all_printable(o.serial_number);
}

template <typename Signer>
[[nodiscard]] RELOCO_NOINLINE result<typename Signer::signature_type>
sign_request(Signer &signer, span<const std::byte> key, const x509_request_options &o, span<std::byte> room) noexcept {
  der::writer w(room);
  write_request_info<Signer>(w, key, o);
  const auto text = w.finish();
  if (!text) {
    return reloco::unexpected(text.error());
  }
  return signer.sign(*text);
}

} // namespace detail::x509

/**
 * @brief Asks for a certificate for the key of @p signer. The request is at the end of @p room. `invalid_argument` if
 * something in @p what cannot be in a certificate, `capacity_exceeded` if the room is too small.
 */
template <typename Signer>
[[nodiscard]] result<span<const std::byte>> x509_make_request(Signer &signer, const x509_request_options &what,
                                                              span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept {
  if (!detail::x509::is_good(what)) {
    return reloco::unexpected(error::invalid_argument);
  }
  const auto key = signer.public_key();
  if (!key) {
    return reloco::unexpected(key.error());
  }
  const auto made = detail::x509::sign_request(signer, key->as_span(), what, room);
  if (!made) {
    return reloco::unexpected(made.error());
  }
  der::writer w(room);
  detail::x509::write_signature<Signer>(w, made->as_span());
  detail::x509::end_bits(w, 0);
  detail::x509::write_algorithm<Signer>(w);
  detail::x509::write_request_info<Signer>(w, key->as_span(), what);
  w.wrap(der::tag::sequence);
  const auto done = w.finish();
  if (!done) {
    return reloco::unexpected(done.error());
  }
  return span<const std::byte>(*done);
}

/** @brief Whether the sender of @p r has the secret key that belongs to it: `security_violation` if not,
 * `unsupported_operation` if this cannot tell (see `x509_verify.hpp`). */
[[nodiscard]] inline result<void> x509_check_request(const x509_request &r) noexcept {
  detail::x509::no_rsa none;
  return detail::x509::check({r.signed_part(), {}, r.signature(), r.signature_kind()}, r.public_key(), none);
}
/** @brief The same, also for RSA: @p rsa is a `rsa_verifier`. */
template <typename Rsa> [[nodiscard]] result<void> x509_check_request(const x509_request &r, Rsa &rsa) noexcept {
  return detail::x509::check({r.signed_part(), {}, r.signature(), r.signature_kind()}, r.public_key(), rsa);
}

} // namespace reloco
