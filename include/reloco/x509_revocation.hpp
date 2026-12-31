// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file x509_revocation.hpp
 * @brief Lists of the certificates that an authority took back (CRLs, RFC 5280): reads and checks them, without
 * allocating. `ocsp.hpp` asks about one certificate instead.
 *
 * @code
 * auto url = reloco::x509_revocation_list_url(*theirs);          // optional: where to get the list
 * auto list = reloco::x509_revocation_list::parse(downloaded);   // result; downloaded has to outlive it
 * auto state = reloco::x509_check_revoked(*theirs, *list, *issuer, now);   // or with a `rsa_verifier` behind it
 * if (!state) ...                                                // not a list to trust: treat as you treat no answer
 * if (state->what == reloco::x509_revocation::revoked) ...       // since state->when, for state->reason
 * @endcode
 *
 * - The errors of `x509_check_revoked`: `security_violation` if the list is not one of the issuer, `timed_out` if it is
 *   too old, or not valid yet, `unsupported_operation` for what this cannot read: lists of changes only, or about the
 *   certificates of others, and signatures that `x509_verify.hpp` does not know.
 * - A list is searched from its start, as it is not sorted. One of a public authority may have megabytes.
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
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "x509.hpp"
#include "x509_verify.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

enum class x509_revocation : std::uint8_t {
  good,
  revoked,
  unknown, ///< Only from OCSP: whoever was asked does not know the certificate.
};
enum class x509_revocation_reason : std::uint8_t {
  unspecified = 0,
  key_compromise = 1,
  authority_compromise = 2,
  affiliation_changed = 3,
  superseded = 4,
  cessation_of_operation = 5,
  certificate_hold = 6, ///< It may become good again.
  remove_from_list = 8,
  privilege_withdrawn = 9,
  attribute_authority_compromise = 10,
};

/** @brief When and why a certificate was taken back. */
struct x509_revoked {
  civil_time when{};
  x509_revocation_reason reason{x509_revocation_reason::unspecified};
};

namespace detail::x509 {
/** @brief A CRLReason: an ENUMERATED of one byte. */
[[nodiscard]] inline result<x509_revocation_reason> read_revocation_reason(der::reader in) noexcept {
  const auto v = in.next(der::tag::enumerated);
  if (!v || v->content.size() != 1 || !in.at_end() || std::to_integer<unsigned>(v->content[0]) > 10) {
    return reloco::unexpected(error::bad_message);
  }
  return static_cast<x509_revocation_reason>(std::to_integer<std::uint8_t>(v->content[0]));
}
} // namespace detail::x509

/** @brief What is known about a certificate. */
struct x509_revocation_state {
  x509_revocation what{x509_revocation::unknown};
  x509_revoked revoked{};             ///< If it is.
  civil_time as_of{};                 ///< When this was known to be so.
  optional<civil_time> valid_until{}; ///< When there will be something newer.
};

/** @brief A list; see the file comment. */
class RELOCO_POINTER x509_revocation_list {
public:
  [[nodiscard]] static result<x509_revocation_list> parse(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
    x509_revocation_list l;
    if (!l.read_outer(der::reader(in)) || !l.read_head() || !l.read_times() || !l.read_rest()) {
      return reloco::unexpected(error::bad_message);
    }
    return l;
  }

  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr x509_name issuer() const noexcept { return issuer_; }
  [[nodiscard]] constexpr civil_time this_update() const noexcept { return this_update_; }
  /** @brief When the next list comes, at the latest. */
  [[nodiscard]] constexpr optional<civil_time> next_update() const noexcept { return next_update_; }
  /** @brief There is a critical extension: the list has not all, or it has others. Do not use it. */
  [[nodiscard]] constexpr bool has_unknown_critical() const noexcept { return unknown_critical_; }

  /** @brief The entry for the certificate with @p serial, as `x509_certificate::serial` gives it; nothing if there is
   * none. `unsupported_operation` if an entry before it cannot be understood. */
  [[nodiscard]] result<optional<x509_revoked>> find(span<const std::byte> serial) const noexcept {
    for (der::reader left = entries_; !left.at_end();) {
      auto one = left.enter(der::tag::sequence);
      const auto number = one ? one->next(der::tag::integer) : result<der::value>(reloco::unexpected(one.error()));
      if (!number) {
        return reloco::unexpected(error::bad_message);
      }
      const auto reason = read_reason(*one);
      if (!reason) {
        return reloco::unexpected(reason.error());
      }
      if (number->content.equals(serial)) {
        return optional<x509_revoked>(*reason);
      }
    }
    return optional<x509_revoked>();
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
  constexpr x509_revocation_list() noexcept = default;
  // Each says whether it went well.
  [[nodiscard]] RELOCO_NOINLINE bool read_outer(der::reader all RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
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
    entries_ = der::reader(inner->content);
    kind_ = *kind;
    signature_ = s->bytes;
    algorithm_ = a->whole;
    return true;
  }
  [[nodiscard]] RELOCO_NOINLINE bool read_head() noexcept {
    if (entries_.next_is(der::tag::integer)) {
      const auto version = entries_.integer();
      if (!version || *version != 1) {
        return false;
      }
    }
    const auto a = entries_.next(der::tag::sequence);
    const auto v = entries_.next(der::tag::sequence);
    if (!a || !a->whole.equals(algorithm_) || !v) {
      return false;
    }
    const auto name = x509_name::parse(v->whole);
    if (name) {
      issuer_ = *name;
    }
    return name.has_value();
  }
  [[nodiscard]] RELOCO_NOINLINE bool read_times() noexcept {
    const auto from = entries_.time();
    if (!from) {
      return false;
    }
    this_update_ = *from;
    if (entries_.next_is(der::tag::utc_time) || entries_.next_is(der::tag::generalized_time)) {
      const auto next = entries_.time();
      if (!next) {
        return false;
      }
      next_update_ = *next;
    }
    return true;
  }
  [[nodiscard]] RELOCO_NOINLINE bool read_rest() noexcept {
    der::reader rest = entries_;
    entries_ = der::reader();
    if (rest.next_is(der::tag::sequence)) {
      const auto list = rest.enter(der::tag::sequence);
      if (!list) {
        return false;
      }
      entries_ = *list;
    }
    if (!rest.at_end()) {
      auto outer = rest.enter(der::context(0, true));
      auto extensions =
          outer ? outer->enter(der::tag::sequence) : result<der::reader>(reloco::unexpected(outer.error()));
      if (!extensions || !outer->at_end() || !rest.at_end()) {
        return false;
      }
      while (!extensions->at_end()) {
        const auto e = x509_extension::read(*extensions);
        if (!e) {
          return false;
        }
        unknown_critical_ = unknown_critical_ || e->critical; // the number and the key of the issuer are not
      }
    }
    return true;
  }

  /** @brief What follows the number of an entry. */
  [[nodiscard]] RELOCO_NOINLINE static result<x509_revoked> read_reason(der::reader &entry) noexcept {
    x509_revoked out;
    const auto when = entry.time();
    if (!when) {
      return reloco::unexpected(error::bad_message);
    }
    out.when = *when;
    if (entry.at_end()) {
      return out;
    }
    auto extensions = entry.enter(der::tag::sequence);
    if (!extensions || !entry.at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    while (!extensions->at_end()) {
      const auto e = x509_extension::read(*extensions);
      if (!e) {
        return reloco::unexpected(e.error());
      }
      if (der::is_oid(e->oid, array<std::uint8_t, 3>{0x55, 0x1D, 0x15})) {
        const auto reason = detail::x509::read_revocation_reason(der::reader(e->value));
        if (!reason) {
          return reloco::unexpected(reason.error());
        }
        out.reason = *reason;
      } else if (e->critical) { // such as that the certificate is of another issuer
        return reloco::unexpected(error::unsupported_operation);
      }
    }
    return out;
  }

  span<const std::byte> signed_part_ RELOCO_LT(input){};
  span<const std::byte> signature_ RELOCO_LT(input){};
  span<const std::byte> algorithm_ RELOCO_LT(input){};
  x509_name issuer_ RELOCO_LT(input){};
  der::reader entries_ RELOCO_LT(input){}; ///< While reading: what is left of the signed part.
  civil_time this_update_{};
  optional<civil_time> next_update_{};
  x509_signature_kind kind_{x509_signature_kind::unknown};
  bool unknown_critical_{false};
};

namespace detail::x509 {
/** @brief Whether @p now is from @p from to @p until, with five minutes for clocks that differ. */
[[nodiscard]] inline bool is_current(const civil_time &from, const optional<civil_time> &until,
                                     const civil_time &now) noexcept {
  constexpr std::int64_t tolerance = 300;
  return from.unix_seconds() - tolerance <= now.unix_seconds() &&
         (!until.has_value() || now.unix_seconds() - tolerance <= until->unix_seconds());
}

template <typename Rsa>
[[nodiscard]] result<x509_revocation_state> check_revoked(const x509_certificate &c, const x509_revocation_list &list,
                                                          const x509_certificate &issuer, const civil_time &now,
                                                          Rsa &rsa) noexcept {
  if (list.has_unknown_critical()) {
    return reloco::unexpected(error::unsupported_operation);
  }
  if (c.issuer() != issuer.subject() || list.issuer() != issuer.subject() ||
      !issuer.allows(x509_usage::sign_revocations)) {
    return reloco::unexpected(error::security_violation);
  }
  RELOCO_RETURN_IF_ERROR(
      check({list.signed_part(), {}, list.signature(), list.signature_kind()}, issuer.public_key(), rsa));
  if (!is_current(list.this_update(), list.next_update(), now)) {
    return reloco::unexpected(error::timed_out);
  }
  const auto entry = list.find(c.serial());
  if (!entry) {
    return reloco::unexpected(entry.error());
  }
  x509_revocation_state out;
  out.as_of = list.this_update();
  out.valid_until = list.next_update();
  out.what = entry->has_value() ? x509_revocation::revoked : x509_revocation::good;
  out.revoked = entry->value_or(x509_revoked());
  return out;
}
} // namespace detail::x509

/** @brief What @p list, of @p issuer, says about @p c, which @p issuer issued; see the file comment. It does not check
 * that: `x509_check_issued` does. */
[[nodiscard]] inline result<x509_revocation_state> x509_check_revoked(const x509_certificate &c,
                                                                      const x509_revocation_list &list,
                                                                      const x509_certificate &issuer,
                                                                      const civil_time &now) noexcept {
  detail::x509::no_rsa none;
  return detail::x509::check_revoked(c, list, issuer, now, none);
}
/** @brief The same, also for RSA: @p rsa is a `rsa_verifier`. */
template <typename Rsa>
[[nodiscard]] result<x509_revocation_state>
x509_check_revoked(const x509_certificate &c, const x509_revocation_list &list, const x509_certificate &issuer,
                   const civil_time &now, Rsa &rsa) noexcept {
  return detail::x509::check_revoked(c, list, issuer, now, rsa);
}

/** @brief Where the list is that has @p c when it is revoked: the first address in the certificate. */
[[nodiscard]] inline optional<string_view>
x509_revocation_list_url(const x509_certificate &c RELOCO_LIFETIMEBOUND) noexcept {
  constexpr array<std::uint8_t, 3> oid{0x55, 0x1D, 0x1F};
  const auto e = c.extension(as_bytes(oid));
  if (!e.has_value()) {
    return nullopt;
  }
  auto points = der::reader(e->value).enter(der::tag::sequence);
  while (points && !points->at_end()) {
    auto point = points->enter(der::tag::sequence);
    if (!point) {
      break;
    }
    auto name = point->enter(der::context(0, true));
    auto names = name ? name->enter(der::context(0, true)) : result<der::reader>(reloco::unexpected(name.error()));
    while (names && !names->at_end()) {
      const auto v = names->next();
      if (!v) {
        break;
      }
      if (v->kind == der::context(6, false)) {
        return detail::x509::as_text(v->content);
      }
    }
  }
  return nullopt;
}

} // namespace reloco
