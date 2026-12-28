// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cwt.hpp
 * @brief CBOR Web Tokens (RFC 8392): who somebody is and until when, signed; JWT for small devices.
 *
 * @code
 * reloco::cwt_claims claims;
 * claims.subject = "sensor-7";
 * claims.audience = "coap://hub";
 * claims.expires = now.unix_seconds() + 3600;
 * auto payload = reloco::write_cwt_claims(claims, room.as_span());
 * reloco::cose_options options;
 * options.cwt = true;
 * auto token = reloco::cose_sign1(authority, *payload, out.as_span(), work.as_span(), options);
 *
 * auto m = reloco::cose_message::parse(received);
 * auto signed_by_them = reloco::cose_verify1(*m, authority_key, work.as_span());        // first of all
 * auto got = reloco::cwt_claims::parse(*signed_by_them);
 * if (!got->is_valid_at(now, 60) || !got->is_for("coap://hub")) ...                     // both are up to you
 * @endcode
 *
 * The message around the claims is one of `cose.hpp`, which also says what crypto library to choose: **the code that
 * reloco uses without one is not meant for security**, and neither is a token that relies on it.
 *
 * Whoever has a token can use it, until it expires: send it only over connections that nobody else can read.
 */

#include "cbor_item.hpp"
#include "civil_time.hpp"
#include "cose.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief What a token says; whatever is empty is not in it. */
struct RELOCO_POINTER cwt_claims {
  string_view issuer{};
  string_view subject{};
  string_view audience{};           ///< If the token has a list of them, only the first; see `is_for`.
  optional<std::int64_t> expires{}; ///< In seconds since 1970, as the others.
  optional<std::int64_t> not_before{};
  optional<std::int64_t> issued{};
  span<const std::byte> id{};
  /** @brief To write: more claims, as keys and values one after the other. After reading: all claims, for `cbor_find`.
   */
  span<const std::byte> more{};
  span<const std::byte> audiences{}; ///< After reading: what is in the list.

  /** @brief Reads what is in a token, after its signature was checked. `bad_message` if it is no token,
   * `unsupported_operation` for times with fractions. */
  [[nodiscard]] static result<cwt_claims> parse(span<const std::byte> payload RELOCO_LIFETIMEBOUND) noexcept {
    result<cwt_claims> out{cwt_claims()};
    if (auto ok = out->fill(payload); !ok) {
      out = reloco::unexpected(ok.error());
    }
    return out;
  }

  /** @brief Whether @p now is in the time that the token is for; clocks may differ by @p leeway seconds. A token
   * without times always is. */
  [[nodiscard]] bool is_valid_at(const civil_time &now, std::uint32_t leeway = 0) const noexcept {
    const std::int64_t t = now.unix_seconds();
    return (!expires || *expires > t - std::int64_t{leeway}) &&
           (!not_before || *not_before <= t + std::int64_t{leeway});
  }
  /** @brief Whether the token names @p who as one that it is for. One that names nobody is for nobody. */
  [[nodiscard]] bool is_for(string_view who) const noexcept {
    if (audiences.empty()) {
      return !audience.empty() && audience == who;
    }
    cbor_item_reader r(audiences);
    while (!r.at_end()) {
      const auto one = r.text();
      if (!one) {
        return false;
      }
      if (*one == who) {
        return true;
      }
    }
    return false;
  }

private:
  [[nodiscard]] RELOCO_NOINLINE result<void>
  fill(span<const std::byte> payload RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    cbor_item_reader all(payload);
    auto map = all.map();
    if (!map || !all.at_end()) {
      return reloco::unexpected(map ? error::bad_message : map.error());
    }
    cbor_item_reader &r = *map;
    more = r.rest();
    unsigned seen = 0;
    while (!r.at_end()) {
      const auto n = number_of(r);
      if (!n) {
        return reloco::unexpected(n.error());
      }
      if (*n < 1 || *n > 7) {
        if (const auto v = r.next(); !v) {
          return reloco::unexpected(v.error());
        }
        continue;
      }
      const unsigned bit = 1U << static_cast<unsigned>(*n);
      if ((seen & bit) != 0) {
        return reloco::unexpected(error::bad_message);
      }
      seen |= bit;
      if (auto ok = read(r, static_cast<unsigned>(*n)); !ok) {
        return reloco::unexpected(ok.error());
      }
    }
    return {};
  }
  /** The number of a claim; 0 for one that is not in this file. */
  [[nodiscard]] static result<std::int64_t> number_of(cbor_item_reader &r) noexcept {
    const auto k = r.next();
    if (!k) {
      return reloco::unexpected(k.error());
    }
    return k->as_integer().value_or(0);
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> read(cbor_item_reader &r, unsigned number) noexcept {
    if (number == 7) {
      const auto v = r.bytes();
      if (!v) {
        return reloco::unexpected(v.error());
      }
      id = *v;
      return {};
    }
    if (number >= 4) {
      if (r.next_is(cbor_kind::floating)) {
        return reloco::unexpected(error::unsupported_operation);
      }
      const auto v = r.integer();
      if (!v) {
        return reloco::unexpected(v.error());
      }
      (number == 4 ? expires : number == 5 ? not_before : issued) = *v;
      return {};
    }
    if (number == 3 && r.next_is(cbor_kind::array)) {
      const auto list = r.next();
      if (!list) {
        return reloco::unexpected(list.error());
      }
      audiences = list->content;
      cbor_item_reader names(audiences);
      while (!names.at_end()) {
        const auto one = names.text();
        if (!one) {
          return reloco::unexpected(one.error());
        }
        audience = audience.empty() ? *one : audience;
      }
      return {};
    }
    const auto v = r.text();
    if (!v) {
      return reloco::unexpected(v.error());
    }
    (number == 1 ? issuer : number == 2 ? subject : audience) = *v;
    return {};
  }
};

namespace detail {
inline void cwt_text(cbor_item_writer &w, int label, string_view v) noexcept {
  if (!v.empty()) {
    w.integer(label).text(v);
  }
}
inline void cwt_time(cbor_item_writer &w, int label, const optional<std::int64_t> &v) noexcept {
  if (v) {
    w.integer(label).integer(*v);
  }
}
} // namespace detail

/** @brief Writes @p claims to @p out, as the payload for `cose_sign1`, `cose_mac0` or `cose_encrypt0`. */
[[nodiscard]] inline result<span<const std::byte>> write_cwt_claims(const cwt_claims &claims,
                                                                    span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
  std::uint64_t count = 0;
  cbor_item_reader more(claims.more);
  while (!more.at_end()) {
    if (!more.pair()) {
      return reloco::unexpected(error::invalid_argument);
    }
    ++count;
  }
  for (const bool there :
       {!claims.issuer.empty(), !claims.subject.empty(), !claims.audience.empty(), claims.expires.has_value(),
        claims.not_before.has_value(), claims.issued.has_value(), !claims.id.empty()}) {
    count += there ? 1U : 0U;
  }
  cbor_item_writer w(out);
  w.map(count);
  detail::cwt_text(w, 1, claims.issuer);
  detail::cwt_text(w, 2, claims.subject);
  detail::cwt_text(w, 3, claims.audience);
  detail::cwt_time(w, 4, claims.expires);
  detail::cwt_time(w, 5, claims.not_before);
  detail::cwt_time(w, 6, claims.issued);
  if (!claims.id.empty()) {
    w.integer(7).bytes(claims.id);
  }
  return w.raw(claims.more).finish();
}

} // namespace reloco
