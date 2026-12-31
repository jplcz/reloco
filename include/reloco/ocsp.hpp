// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ocsp.hpp
 * @brief Asks whether a certificate was revoked (OCSP, RFC 6960), and checks the answer, without allocating. The
 * messages travel in HTTP POST requests, or stapled to a TLS handshake; that is up to the caller.
 *
 * @code
 * auto url = reloco::ocsp_url(*theirs);                             // optional
 * auto ask = reloco::ocsp_make_request(*theirs, *issuer, nonce, room);        // POST it as application/ocsp-request
 * auto answer = reloco::ocsp_response::parse(received);             // result; try_again if the server is too busy
 * auto state = reloco::ocsp_check(*answer, *theirs, *issuer, now, nonce);     // or with a `rsa_verifier` behind it
 * if (state && state->what == reloco::x509_revocation::good) ...
 * @endcode
 *
 * - An answer is signed by the issuer, or by a certificate in the answer that the issuer made for this.
 * - The nonce, up to 32 random bytes, shows that an answer is not an old one. Many servers leave it out, as they sign
 *   answers in advance: `ocsp_response::nonce` is empty then. If there is another one, the check fails.
 * - The errors of `ocsp_check`: `security_violation` if the answer is not by the right one, or has another nonce,
 *   `not_found` if it is about other certificates, `timed_out` if it is too old, `unsupported_operation` if the
 *   signature is of a kind that `x509_verify.hpp` does not know.
 * - Requests name the issuer by SHA-1 hashes, as servers expect. Nothing depends on the strength of these.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code checks the signature. It is NOT meant for security:
 * nobody reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead
 * of that fallback.
 */

#include "array.hpp"
#include "as_ref.hpp"
#include "civil_time.hpp"
#include "der.hpp"
#include "detail/compat.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "x509.hpp"
#include "x509_revocation.hpp"
#include "x509_verify.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief What a server says about one certificate. */
struct RELOCO_POINTER ocsp_answer {
  span<const std::byte> hash{};        ///< The object identifier of the hash of the next two.
  span<const std::byte> issuer_name{}; ///< Hash of the issuer's name.
  span<const std::byte> issuer_key{};  ///< And of its key.
  span<const std::byte> serial{};
  x509_revocation_state state{};
};

/** @brief What a server sent; see the file comment. */
class RELOCO_POINTER ocsp_response {
public:
  /** @brief Reads it. `try_again` if the server says that it cannot answer now, `permission_denied` if it does not want
   * to, `invalid_argument` if it did not understand the request. */
  [[nodiscard]] static result<ocsp_response> parse(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
    ocsp_response r;
    if (const auto ok = r.read_status(der::reader(in)); !ok) {
      return reloco::unexpected(ok.error());
    }
    if (!r.read_signature() || !r.read_head() || !r.read_answers()) {
      return reloco::unexpected(error::bad_message);
    }
    return r;
  }

  [[nodiscard]] constexpr civil_time produced_at() const noexcept { return produced_at_; }
  /** @brief The nonce of the request that this answers; empty if the server does not say. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> nonce() const noexcept { return nonce_; }
  /** @brief Who signed it: a name, if that is what the server gives, */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr optional<x509_name> signer_name() const noexcept { return name_; }
  /** @brief or else the SHA-1 of the key. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> signer_key() const noexcept { return key_; }
  /** @brief The certificates that came with it, one after the other. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr der::reader certificates() const noexcept { return certificates_; }

  /** @brief Calls @p f with each `ocsp_answer` until it returns true. @return Whether it did. */
  template <typename F> [[nodiscard]] result<bool> find(F &&f) const noexcept {
    for (der::reader left = answers_; !left.at_end();) {
      const auto a = read_answer(left);
      if (!a) {
        return reloco::unexpected(a.error());
      }
      if (f(*a)) {
        return true;
      }
    }
    return false;
  }

  /** @brief What is signed, and with what. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> signed_part() const noexcept {
    return signed_part_;
  }
  [[nodiscard]] constexpr x509_signature_kind signature_kind() const noexcept { return kind_; }
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> signature() const noexcept {
    return signature_;
  }

private:
  constexpr ocsp_response() noexcept = default;

  [[nodiscard]] RELOCO_NOINLINE result<void> read_status(der::reader all RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    const auto bad = []() noexcept { return reloco::unexpected(error::bad_message); };
    auto parts = all.enter(der::tag::sequence);
    const auto status = parts ? parts->next(der::tag::enumerated) : result<der::value>(bad());
    if (!status || status->content.size() != 1 || !all.at_end()) {
      return bad();
    }
    switch (std::to_integer<unsigned>(status->content[0])) {
    case 0:
      break;
    case 1:
      return reloco::unexpected(error::invalid_argument);
    case 2: // an error inside of the server
    case 3:
      return reloco::unexpected(error::try_again);
    case 5: // the request should be signed
    case 6:
      return reloco::unexpected(error::permission_denied);
    default:
      return bad();
    }
    auto outer = parts->enter(der::context(0, true));
    auto bytes = outer ? outer->enter(der::tag::sequence) : result<der::reader>(bad());
    const auto kind = bytes ? bytes->oid() : result<span<const std::byte>>(bad());
    const auto text = kind ? bytes->octets() : result<span<const std::byte>>(bad());
    if (!text || !bytes->at_end() || !outer->at_end() || !parts->at_end() ||
        !der::is_oid(*kind, array<std::uint8_t, 9>{0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x30, 0x01, 0x01})) {
      return bad();
    }
    answers_ = der::reader(*text);
    return {};
  }
  [[nodiscard]] RELOCO_NOINLINE bool read_signature() noexcept {
    auto parts = answers_.enter(der::tag::sequence);
    if (!parts || !answers_.at_end()) {
      return false;
    }
    const auto inner = parts->next(der::tag::sequence);
    const auto a = parts->next(der::tag::sequence);
    const auto s = parts->bits();
    if (!inner || !a || !s || s->unused != 0) {
      return false;
    }
    if (!parts->at_end()) {
      auto outer = parts->enter(der::context(0, true));
      const auto list =
          outer ? outer->enter(der::tag::sequence) : result<der::reader>(reloco::unexpected(outer.error()));
      if (!list || !outer->at_end() || !parts->at_end()) {
        return false;
      }
      certificates_ = *list;
    }
    const auto kind = detail::x509::read_signature_kind(a->whole);
    if (!kind) {
      return false;
    }
    signed_part_ = inner->whole;
    answers_ = der::reader(inner->content);
    kind_ = *kind;
    signature_ = s->bytes;
    return true;
  }
  [[nodiscard]] RELOCO_NOINLINE bool read_head() noexcept {
    // The version may be there, but the only one is the default, which DER leaves out.
    if (answers_.next_is(der::context(1, true))) {
      auto v = answers_.enter(der::context(1, true));
      const auto name = v ? v->next() : result<der::value>(reloco::unexpected(v.error()));
      const auto read = name ? x509_name::parse(name->whole) : result<x509_name>(reloco::unexpected(name.error()));
      if (!read || !v->at_end()) {
        return false;
      }
      name_ = *read;
    } else {
      auto v = answers_.enter(der::context(2, true));
      const auto key = v ? v->octets() : result<span<const std::byte>>(reloco::unexpected(v.error()));
      if (!key || key->size() != sha1_digest{}.size() || !v->at_end()) {
        return false;
      }
      key_ = *key;
    }
    const auto when = answers_.time();
    if (!when) {
      return false;
    }
    produced_at_ = *when;
    return true;
  }
  [[nodiscard]] RELOCO_NOINLINE bool read_answers() noexcept {
    const auto list = answers_.enter(der::tag::sequence);
    if (!list) {
      return false;
    }
    der::reader rest = answers_;
    answers_ = *list;
    if (rest.at_end()) {
      return true;
    }
    auto outer = rest.enter(der::context(1, true));
    auto extensions = outer ? outer->enter(der::tag::sequence) : result<der::reader>(reloco::unexpected(outer.error()));
    if (!extensions || !outer->at_end() || !rest.at_end()) {
      return false;
    }
    while (!extensions->at_end()) {
      const auto e = x509_extension::read(*extensions);
      if (!e) {
        return false;
      }
      if (der::is_oid(e->oid, nonce_oid)) {
        der::reader in(e->value);
        const auto n = in.octets();
        if (!n || !in.at_end() || !nonce_.empty()) {
          return false;
        }
        nonce_ = *n;
      } else if (e->critical) {
        return false;
      }
    }
    return true;
  }

  /** @brief A CertID. */
  [[nodiscard]] RELOCO_NOINLINE static bool read_id(der::reader &in, ocsp_answer &out) noexcept {
    auto id = in.enter(der::tag::sequence);
    auto algorithm = id ? id->enter(der::tag::sequence) : result<der::reader>(reloco::unexpected(id.error()));
    if (!algorithm) {
      return false;
    }
    const auto hash = algorithm->oid();
    const auto name = id->octets();
    const auto key = id->octets();
    const auto serial = id->next(der::tag::integer);
    if (!hash || !name || !key || !serial || !id->at_end()) {
      return false;
    }
    out.hash = *hash;
    out.issuer_name = *name;
    out.issuer_key = *key;
    out.serial = serial->content;
    return true;
  }
  /** @brief The CertStatus. */
  [[nodiscard]] RELOCO_NOINLINE static bool read_state(der::reader &in, x509_revocation_state &out) noexcept {
    if (in.next_is(der::context(1, true))) {
      auto info = in.enter(der::context(1, true));
      const auto when = info ? info->time() : result<civil_time>(reloco::unexpected(info.error()));
      if (!when) {
        return false;
      }
      out.what = x509_revocation::revoked;
      out.revoked.when = *when;
      if (!info->at_end()) {
        const auto v = info->enter(der::context(0, true));
        const auto reason = v ? detail::x509::read_revocation_reason(*v)
                              : result<x509_revocation_reason>(reloco::unexpected(v.error()));
        if (!reason || !info->at_end()) {
          return false;
        }
        out.revoked.reason = *reason;
      }
      return true;
    }
    const auto v = in.next();
    if (!v || !v->content.empty() || (v->kind != der::context(0, false) && v->kind != der::context(2, false))) {
      return false;
    }
    out.what = v->kind == der::context(0, false) ? x509_revocation::good : x509_revocation::unknown;
    return true;
  }
  [[nodiscard]] RELOCO_NOINLINE static bool read_validity(der::reader &in, x509_revocation_state &out) noexcept {
    const auto from = in.time();
    if (!from) {
      return false;
    }
    out.as_of = *from;
    if (in.next_is(der::context(0, true))) {
      auto v = in.enter(der::context(0, true));
      const auto until = v ? v->time() : result<civil_time>(reloco::unexpected(v.error()));
      if (!until || !v->at_end()) {
        return false;
      }
      out.valid_until = *until;
    }
    return true;
  }
  [[nodiscard]] static result<ocsp_answer> read_answer(der::reader &list) noexcept {
    const auto bad = []() noexcept { return reloco::unexpected(error::bad_message); };
    auto one = list.enter(der::tag::sequence);
    ocsp_answer out;
    if (!one || !read_id(*one, out) || !read_state(*one, out.state) || !read_validity(*one, out.state)) {
      return bad();
    }
    if (!one->at_end()) {
      auto outer = one->enter(der::context(1, true));
      auto extensions = outer ? outer->enter(der::tag::sequence) : result<der::reader>(bad());
      if (!extensions || !outer->at_end() || !one->at_end()) {
        return bad();
      }
      while (!extensions->at_end()) {
        if (const auto e = x509_extension::read(*extensions); !e || e->critical) {
          return bad();
        }
      }
    }
    return out;
  }

  static constexpr array<std::uint8_t, 9> nonce_oid{0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x30, 0x01, 0x02};

  span<const std::byte> signed_part_ RELOCO_LT(input){};
  span<const std::byte> signature_ RELOCO_LT(input){};
  span<const std::byte> nonce_ RELOCO_LT(input){};
  span<const std::byte> key_ RELOCO_LT(input){};
  optional<x509_name> name_ RELOCO_LT(input){};
  der::reader answers_ RELOCO_LT(input){}; ///< While reading: what is left.
  der::reader certificates_ RELOCO_LT(input){};
  civil_time produced_at_{};
  x509_signature_kind kind_{x509_signature_kind::unknown};
};

namespace detail::ocsp {

inline constexpr array<std::uint8_t, 5> sha1_oid{0x2B, 0x0E, 0x03, 0x02, 0x1A};
inline constexpr array<std::uint8_t, 9> sha256_oid{0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01};

/** @brief Whether @p expected is the hash of @p text with the algorithm @p oid, SHA-1 or SHA-256. */
[[nodiscard]] RELOCO_NOINLINE inline result<bool> is_hash(span<const std::byte> oid, span<const std::byte> text,
                                                          span<const std::byte> expected) noexcept {
  if (der::is_oid(oid, sha1_oid)) {
    const auto h = sha1(text);
    return h ? result<bool>(expected.equals(h->as_span())) : result<bool>(reloco::unexpected(h.error()));
  }
  if (der::is_oid(oid, sha256_oid)) {
    const auto h = sha256(text);
    return h ? result<bool>(expected.equals(h->as_span())) : result<bool>(reloco::unexpected(h.error()));
  }
  return false;
}
[[nodiscard]] inline result<bool> is_about(const ocsp_answer &a, const x509_certificate &c,
                                           const x509_certificate &issuer) noexcept {
  if (!a.serial.equals(c.serial())) {
    return false;
  }
  const auto name = is_hash(a.hash, issuer.subject().whole(), a.issuer_name);
  return !name || !*name ? name : is_hash(a.hash, issuer.public_key().bits(), a.issuer_key);
}

/** @brief Whether @p c is who signed @p r, by what @p r says. */
[[nodiscard]] inline result<bool> is_signer(const ocsp_response &r, const x509_certificate &c) noexcept {
  if (const auto name = r.signer_name(); name.has_value()) {
    return *name == c.subject();
  }
  return is_hash(as_bytes(sha1_oid), c.public_key().bits(), r.signer_key());
}
/** @brief Whether @p c says of itself that it signs such answers. */
[[nodiscard]] inline bool signs_answers(const x509_certificate &c) noexcept {
  constexpr array<std::uint8_t, 3> usage{0x55, 0x1D, 0x25};
  const auto e = c.extension(as_bytes(usage));
  if (!e.has_value()) {
    return false;
  }
  auto list = der::reader(e->value).enter(der::tag::sequence);
  while (list) {
    const auto oid = list->oid();
    if (!oid) {
      return false;
    }
    if (der::is_oid(*oid, array<std::uint8_t, 8>{0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x09})) {
      return true;
    }
  }
  return false;
}

template <typename Rsa>
[[nodiscard]] result<void> check_by(const ocsp_response &r, const x509_public_key &key, Rsa &rsa) noexcept {
  return x509::check({r.signed_part(), {}, r.signature(), r.signature_kind()}, key, rsa);
}
/** @brief The same for a certificate of the answer, @p one. */
template <typename Rsa>
[[nodiscard]] RELOCO_NOINLINE result<void> check_delegate(const ocsp_response &r, span<const std::byte> one,
                                                          const x509_certificate &issuer, const civil_time &now,
                                                          Rsa &rsa) noexcept {
  const auto c = x509_certificate::parse(one);
  if (!c) {
    return reloco::unexpected(c.error());
  }
  const auto signer = is_signer(r, *c);
  if (!signer) {
    return reloco::unexpected(signer.error());
  }
  if (!*signer || !signs_answers(*c) || !c->is_valid_at(now) || c->has_unknown_critical() ||
      !x509::may_issue(*c, issuer)) {
    return reloco::unexpected(error::security_violation);
  }
  RELOCO_RETURN_IF_ERROR(x509::check(x509::text_of(*c), issuer.public_key(), rsa));
  return check_by(r, c->public_key(), rsa);
}
template <typename Rsa>
[[nodiscard]] RELOCO_NOINLINE result<void> check_signature(const ocsp_response &r, const x509_certificate &issuer,
                                                           const civil_time &now, Rsa &rsa) noexcept {
  const auto by_issuer = is_signer(r, issuer);
  if (!by_issuer) {
    return reloco::unexpected(by_issuer.error());
  }
  if (*by_issuer) {
    return check_by(r, issuer.public_key(), rsa);
  }
  error why = error::security_violation;
  der::reader left = r.certificates();
  while (const auto one = left.next()) {
    const auto ok = check_delegate(r, one->whole, issuer, now, rsa);
    if (ok) {
      return {};
    }
    why = ok.error() == error::unsupported_operation ? ok.error() : why;
  }
  return reloco::unexpected(why);
}

template <typename Rsa>
[[nodiscard]] result<x509_revocation_state> check(const ocsp_response &r, const x509_certificate &c,
                                                  const x509_certificate &issuer, const civil_time &now,
                                                  span<const std::byte> nonce, Rsa &rsa) noexcept {
  if (c.issuer() != issuer.subject() || (!nonce.empty() && !r.nonce().empty() && !r.nonce().equals(nonce))) {
    return reloco::unexpected(error::security_violation);
  }
  RELOCO_RETURN_IF_ERROR(check_signature(r, issuer, now, rsa));
  x509_revocation_state out;
  error why = error::not_found;
  const auto found = r.find([&](const ocsp_answer &a) noexcept {
    const auto same = is_about(a, c, issuer);
    if (!same || !*same) {
      why = same ? why : same.error();
      return false;
    }
    out = a.state;
    return true;
  });
  if (!found) {
    return reloco::unexpected(found.error());
  }
  if (!*found) {
    return reloco::unexpected(why);
  }
  if (!x509::is_current(out.as_of, out.valid_until, now)) {
    return reloco::unexpected(error::timed_out);
  }
  return out;
}

/** @brief The hash of @p text as an octet string. */
[[nodiscard]] RELOCO_NOINLINE inline result<void> write_hash(der::writer &w, span<const std::byte> text) noexcept {
  const auto h = sha1(text);
  if (!h) {
    return reloco::unexpected(h.error());
  }
  w.value(der::tag::octet_string, h->as_span());
  return {};
}

} // namespace detail::ocsp

/**
 * @brief Asks about @p c, which @p issuer issued: a request at the end of @p room, for which 256 bytes are plenty.
 * @p nonce may be empty, and has up to 32 bytes.
 */
[[nodiscard]] inline result<span<const std::byte>>
ocsp_make_request(const x509_certificate &c, const x509_certificate &issuer, span<const std::byte> nonce,
                  span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept {
  if (nonce.size() > 32) {
    return reloco::unexpected(error::invalid_argument);
  }
  der::writer w(room);
  if (!nonce.empty()) {
    w.value(der::tag::octet_string, nonce);
    w.wrap(der::tag::octet_string);
    w.oid(array<std::uint8_t, 9>{0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x30, 0x01, 0x02});
    w.wrap(der::tag::sequence);
    w.wrap(der::tag::sequence);
    w.wrap(der::context(2, true));
  }
  const std::size_t from = w.size();
  w.value(der::tag::integer, c.serial());
  RELOCO_RETURN_IF_ERROR(detail::ocsp::write_hash(w, issuer.public_key().bits()));
  RELOCO_RETURN_IF_ERROR(detail::ocsp::write_hash(w, issuer.subject().whole()));
  const std::size_t algorithm = w.size();
  w.null();
  w.oid(detail::ocsp::sha1_oid);
  w.wrap(der::tag::sequence, algorithm);
  w.wrap(der::tag::sequence, from); // CertID
  w.wrap(der::tag::sequence, from); // Request
  w.wrap(der::tag::sequence, from); // the list of them
  w.wrap(der::tag::sequence);
  w.wrap(der::tag::sequence);
  const auto done = w.finish();
  if (!done) {
    return reloco::unexpected(done.error());
  }
  return span<const std::byte>(*done);
}

/** @brief What @p r says about @p c, which @p issuer issued; see the file comment. @p nonce is that of the request, or
 * empty. */
[[nodiscard]] inline result<x509_revocation_state> ocsp_check(const ocsp_response &r, const x509_certificate &c,
                                                              const x509_certificate &issuer, const civil_time &now,
                                                              span<const std::byte> nonce = {}) noexcept {
  detail::x509::no_rsa none;
  return detail::ocsp::check(r, c, issuer, now, nonce, none);
}
/** @brief The same, also for RSA: @p rsa is a `rsa_verifier`. */
template <typename Rsa>
[[nodiscard]] result<x509_revocation_state> ocsp_check(const ocsp_response &r, const x509_certificate &c,
                                                       const x509_certificate &issuer, const civil_time &now,
                                                       span<const std::byte> nonce, Rsa &rsa) noexcept {
  return detail::ocsp::check(r, c, issuer, now, nonce, rsa);
}

/** @brief Whom to ask about @p c: the first address in the certificate. */
[[nodiscard]] inline optional<string_view> ocsp_url(const x509_certificate &c RELOCO_LIFETIMEBOUND) noexcept {
  constexpr array<std::uint8_t, 8> access{0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x01, 0x01};
  const auto e = c.extension(as_bytes(access));
  if (!e.has_value()) {
    return nullopt;
  }
  auto list = der::reader(e->value).enter(der::tag::sequence);
  while (list && !list->at_end()) {
    auto one = list->enter(der::tag::sequence);
    const auto how = one ? one->oid() : result<span<const std::byte>>(reloco::unexpected(one.error()));
    const auto where = how ? one->next() : result<der::value>(reloco::unexpected(how.error()));
    if (!where) {
      break;
    }
    if (where->kind == der::context(6, false) &&
        der::is_oid(*how, array<std::uint8_t, 8>{0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x30, 0x01})) {
      return detail::x509::as_text(where->content);
    }
  }
  return nullopt;
}

} // namespace reloco
