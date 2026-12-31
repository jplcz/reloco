// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file jwt.hpp
 * @brief JSON Web Tokens (RFC 7519, 7515): who somebody is and until when, signed, as web services pass it around; by
 * the crypto library of your choice. No allocation. For small devices there is `cwt.hpp`.
 *
 * @code
 * reloco::array<char, 1024> room;                                       // as large as the token is enough
 * auto token = reloco::jwt::parse(text, room.as_span());                // result; nothing in it is checked yet
 * reloco::ecdsa_p256_verifier key(*key_named(token->key_id()));
 * auto payload = reloco::jwt_verify(*token, key);                       // security_violation: they did not sign this
 * auto claims = reloco::jwt_claims::parse(*payload, more_room);
 * if (!claims->is_valid_at(now, 60) || !claims->is_for("https://api.example.org")) deny();       // both are up to you
 *
 * // and to make one
 * reloco::jwt_claims c;
 * c.subject = "ann";
 * c.expires = now.unix_seconds() + 600;
 * c.more = R"({"role":"admin"})";
 * auto json = reloco::write_jwt_claims(c, room.as_span());
 * auto made = reloco::jwt_sign(signer, *json, out.as_span());           // or jwt_secret(key) in place of a signer
 * @endcode
 *
 * | Algorithm | Key |
 * |---|---|
 * | `ES256`, `ES384`, `EdDSA` | the signers and verifiers of `signature.hpp`; not with CommonCrypto |
 * | `HS256`, `HS384`, `HS512` | `jwt_secret`: whoever can check these can make them as well |
 * | `RS256` to `RS512`, `PS256` to `PS512` | `rsa_verifier` (`rsa.hpp`), only to check |
 *
 * - The key decides the algorithm, never the token: if that names another, it is a `security_violation`. There is no
 *   `none`.
 * - `key_id` and `unchecked_payload` are what somebody wrote. They may say which key to try, and no more.
 * - A token that demands something that is not here (`crit`) is `unsupported_operation`, and so is one that is
 *   encrypted, with five parts.
 * - `jwk.hpp` reads the keys that identity providers publish.
 * - Whoever has a token can use it, until it expires: send it only over TLS, and keep it out of logs and URLs.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does the cryptography. It is NOT meant for security:
 * nobody reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead
 * of that fallback (see `digest.hpp`).
 */

#include "array.hpp"
#include "base64.hpp"
#include "civil_time.hpp"
#include "constant_time.hpp"
#include "detail/crypto/rsa_kind.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "json_stream.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "rsa_key.hpp"
#include "span.hpp"
#include "string_view.hpp"
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO) // which has no signatures
#include "signature.hpp"
#endif

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

enum class jwt_algorithm : std::uint8_t {
  unknown, ///< The token names one that is not here, or `none`.
  hs256,
  hs384,
  hs512,
  es256,
  es384,
  eddsa,
  rs256,
  rs384,
  rs512,
  ps256,
  ps384,
  ps512,
};

namespace detail::jwt {

/** @brief The names, in the order of the enumeration. */
inline constexpr array<string_view, 13> names{"",      "HS256", "HS384", "HS512", "ES256", "ES384", "EdDSA",
                                              "RS256", "RS384", "RS512", "PS256", "PS384", "PS512"};
[[nodiscard]] constexpr jwt_algorithm algorithm_of(string_view name) noexcept {
  for (std::size_t i = 1; i < names.size(); ++i) {
    if (names[i] == name) {
      return static_cast<jwt_algorithm>(i);
    }
  }
  return jwt_algorithm::unknown;
}

inline constexpr array<string_view, 7> claim_names{"iss", "sub", "aud", "jti", "exp", "nbf", "iat"};

/** @brief Memory of the caller, of which each piece is taken once. */
struct RELOCO_POINTER text_room {
  explicit text_room(span<char> all RELOCO_LIFETIMEBOUND) noexcept : left(all) {}

  /** @brief The bytes that @p in stands for. */
  [[nodiscard]] RELOCO_LT_RETURN(room) result<span<const char>> decode(string_view in) noexcept {
    const auto n = base64_decode(in, left.as_writable_bytes(), base64_variant::url_unpadded);
    if (!n) {
      return reloco::unexpected(n.error() == error::invalid_argument ? error::bad_message : n.error());
    }
    return take(*n);
  }
  /** @brief The text of @p e, which is where it was if there is no escape in it. */
  [[nodiscard]] RELOCO_LT_RETURN(room)
      RELOCO_LT_RETURN(event) result<string_view> text(const data_event &e RELOCO_LT_INNER(event)) noexcept {
    if (e.kind != data_kind::text) {
      return reloco::unexpected(error::bad_message);
    }
    if (!e.encoded) {
      return e.text();
    }
    const auto n = json_reader::decode_string(e, left);
    if (!n) {
      return reloco::unexpected(n.error());
    }
    return string_view(take(*n));
  }
  [[nodiscard]] RELOCO_LT_RETURN(room) span<const char> take(std::size_t n) noexcept {
    const span<const char> out = left.first(n);
    left = left.subspan(n);
    return out;
  }
  span<char> left RELOCO_LT(room);
};

/** @brief Whether the text of @p e is @p other, also if it has escapes. */
[[nodiscard]] inline bool is_text(const data_event &e, string_view other) noexcept {
  if (e.kind != data_kind::text || e.value != other.size()) {
    return false;
  }
  if (!e.encoded) {
    return e.text() == other;
  }
  const string_view raw = e.text();
  std::size_t at = 0;
  for (std::size_t i = 0; i < raw.size();) {
    // One character, or one escape: \n, \u00e9, or two of those for a character beyond 16 bits.
    std::size_t size = 1;
    if (raw[i] == '\\' && i + 1 < raw.size()) {
      const bool number = raw[i + 1] == 'u';
      const bool pair = number && i + 3 < raw.size() && (raw[i + 2] == 'd' || raw[i + 2] == 'D') && raw[i + 3] >= '8';
      size = pair ? 12 : number ? 6 : 2;
    }
    data_event one;
    one.kind = data_kind::text;
    one.raw = raw.substr(i, size).as_bytes();
    array<char, 4> text{};
    const auto n = json_reader::decode_string(one, text.as_span());
    if (!n || *n > other.size() - at || string_view(text.as_span().first(*n)) != other.substr(at, *n)) {
      return false;
    }
    at += *n;
    i += size;
  }
  return at == other.size();
}

/** @brief The next event, without a second copy of it on the stack. */
[[nodiscard]] RELOCO_NOINLINE inline result<void> next_event(json_reader &r, data_event &to) noexcept {
  const auto e = r.next();
  if (!e) {
    return reloco::unexpected(e.error());
  }
  to = *e;
  return {};
}
/** @brief Skips what is left of the arrays and objects deeper than @p depth. Whatever is wrong with the JSON, also that
 * it is too deep, is `bad_message`: more room would not help. */
[[nodiscard]] RELOCO_NOINLINE inline result<void> leave(json_reader &r, std::size_t depth) noexcept {
  while (r.depth() > depth) {
    if (!r.skip()) {
      return reloco::unexpected(error::bad_message);
    }
  }
  return {};
}
/** @brief Goes through the members of a JSON object. */
struct RELOCO_POINTER member_reader {
  explicit member_reader(string_view json RELOCO_LIFETIMEBOUND) noexcept : reader(json) {}
  /** @brief False after the last one, and only if nothing follows the object. Of a value that is an array or an object,
   * what the caller has not read is skipped. */
  [[nodiscard]] RELOCO_NOINLINE result<bool> next() noexcept {
    if (begun) {
      RELOCO_RETURN_IF_ERROR(leave(reader, 1));
    } else {
      const auto first = reader.next();
      if (!first || first->kind != data_kind::begin_object) {
        return reloco::unexpected(error::bad_message);
      }
      begun = true;
    }
    const auto key = reader.next();
    if (!key) {
      return reloco::unexpected(error::bad_message);
    }
    name = *key;
    const auto after = reader.next(); // the value, or the end
    if (!after) {
      return reloco::unexpected(error::bad_message);
    }
    value = *after;
    return name.kind != data_kind::end_object;
  }
  json_reader reader;
  data_event name{};
  data_event value{};
  bool begun{false};
};

/** @brief Writes base64url, piece by piece. */
class RELOCO_POINTER encoder {
public:
  explicit encoder(span<char> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  [[nodiscard]] result<void> operator()(span<const std::byte> piece) noexcept {
    for (const std::byte b : piece) {
      group_[held_++] = b;
      if (held_ == group_.size()) {
        if (auto ok = end(); !ok) {
          return ok;
        }
      }
    }
    return {};
  }
  /** @brief Writes what is left of a part. */
  [[nodiscard]] result<void> end() noexcept {
    const auto n = base64_encode(group_.as_span().first(held_), out_.subspan(size_), base64_variant::url_unpadded);
    if (!n) {
      return reloco::unexpected(n.error());
    }
    size_ += *n;
    held_ = 0;
    return {};
  }
  [[nodiscard]] result<void> dot() noexcept {
    if (auto ok = end(); !ok) {
      return ok;
    }
    if (size_ == out_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    out_[size_++] = '.';
    return {};
  }
  [[nodiscard]] string_view text() const noexcept { return string_view(span<const char>(out_.first(size_))); }

private:
  span<char> out_;
  std::size_t size_{0};
  array<std::byte, 48> group_{};
  std::size_t held_{0};
};

} // namespace detail::jwt

/** @brief What a key type of reloco is in a token. */
template <typename Key> struct jwt_algorithm_of;
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)
template <> struct jwt_algorithm_of<ed25519_signer> {
  static constexpr jwt_algorithm value = jwt_algorithm::eddsa;
};
template <> struct jwt_algorithm_of<ed25519_verifier> : jwt_algorithm_of<ed25519_signer> {};
template <> struct jwt_algorithm_of<ecdsa_p256_signer> {
  static constexpr jwt_algorithm value = jwt_algorithm::es256;
};
template <> struct jwt_algorithm_of<ecdsa_p256_verifier> : jwt_algorithm_of<ecdsa_p256_signer> {};
template <> struct jwt_algorithm_of<ecdsa_p384_signer> {
  static constexpr jwt_algorithm value = jwt_algorithm::es384;
};
template <> struct jwt_algorithm_of<ecdsa_p384_verifier> : jwt_algorithm_of<ecdsa_p384_signer> {};
#endif

/** @brief A key that both sides have, of at least as many bytes as the hash has: 32, 48 or 64, all random. A password
 * is none. */
struct RELOCO_POINTER jwt_secret {
  explicit jwt_secret(span<const std::byte> k RELOCO_LIFETIMEBOUND, jwt_algorithm a = jwt_algorithm::hs256) noexcept
      : key(k), algorithm(a) {}
  span<const std::byte> key;
  jwt_algorithm algorithm; ///< `hs256`, `hs384` or `hs512`.
};

/** @brief A token taken apart; see `jwt.hpp`. Refers to the text and the room given to `parse`. */
class RELOCO_POINTER jwt {
public:
  /** @brief Reads @p text; @p room never needs more than `text.size()` characters. `bad_message` if it is no token,
   * `unsupported_operation` for one that is encrypted, or demands what is not here. */
  [[nodiscard]] static result<jwt> parse(string_view text RELOCO_LIFETIMEBOUND,
                                         span<char> room RELOCO_LIFETIMEBOUND) noexcept {
    result<jwt> out{jwt()};
    detail::jwt::text_room left(room);
    if (auto ok = out->fill(text, left); !ok) {
      out = reloco::unexpected(ok.error());
    }
    return out;
  }

  [[nodiscard]] jwt_algorithm algorithm() const noexcept { return algorithm_; }
  /** @brief Which key it might be; empty if it does not say. */
  [[nodiscard]] string_view key_id() const noexcept { return key_id_; }
  /** @brief What kind of token it is: "JWT", "at+jwt"... Empty if it does not say. */
  [[nodiscard]] string_view type() const noexcept { return type_; }
  /** @brief The payload **before anybody checked it**. Use what `jwt_verify` gives. */
  [[nodiscard]] string_view unchecked_payload() const noexcept { return payload_; }
  [[nodiscard]] span<const std::byte> signature() const noexcept { return signature_; }
  /** @brief The part of the text that is signed. */
  [[nodiscard]] string_view signed_text() const noexcept { return signed_; }

private:
  [[nodiscard]] RELOCO_NOINLINE result<void> fill(string_view text RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                                  detail::jwt::text_room &room) noexcept {
    const std::size_t first = text.find('.');
    const std::size_t second = first == string_view::npos ? first : text.find('.', first + 1);
    if (second == string_view::npos) {
      return reloco::unexpected(error::bad_message);
    }
    if (text.find('.', second + 1) != string_view::npos) {
      return reloco::unexpected(error::unsupported_operation);
    }
    signed_ = text.substr(0, second);
    const auto signature = room.decode(text.substr(second + 1));
    const auto payload = room.decode(text.substr(first).substr(1, second - first - 1));
    if (!signature || !payload) {
      return reloco::unexpected(signature ? payload.error() : signature.error());
    }
    signature_ = signature->as_bytes();
    payload_ = string_view(*payload);
    const auto header = room.decode(text.substr(0, first));
    if (!header) {
      return reloco::unexpected(header.error());
    }
    return read_header(string_view(*header), room);
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> read_header(string_view header RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                                         detail::jwt::text_room &room) noexcept {
    detail::jwt::member_reader all(header);
    unsigned seen = 0;
    for (;;) {
      const auto more = all.next();
      if (!more) {
        return reloco::unexpected(more.error());
      }
      if (!*more) {
        return (seen & 1U) == 0 ? reloco::unexpected(error::bad_message) : result<void>();
      }
      const bool alg = detail::jwt::is_text(all.name, "alg");
      const bool kid = detail::jwt::is_text(all.name, "kid");
      const bool typ = detail::jwt::is_text(all.name, "typ");
      if (detail::jwt::is_text(all.name, "crit")) {
        return reloco::unexpected(error::unsupported_operation);
      }
      const unsigned bit = alg ? 1U : kid ? 2U : typ ? 4U : 0U;
      if ((seen & bit) != 0) {
        return reloco::unexpected(error::bad_message);
      }
      seen |= bit;
      if (bit == 0) {
        continue;
      }
      const auto v = room.text(all.value);
      if (!v) {
        return reloco::unexpected(v.error());
      }
      if (alg) {
        algorithm_ = detail::jwt::algorithm_of(*v);
      } else {
        (kid ? key_id_ : type_) = *v;
      }
    }
  }

  string_view signed_{};
  string_view payload_{};
  string_view key_id_{};
  string_view type_{};
  span<const std::byte> signature_{};
  jwt_algorithm algorithm_{jwt_algorithm::unknown};
};

/** @brief What a token says; whatever is empty is not in it. */
struct RELOCO_POINTER jwt_claims {
  string_view issuer{};
  string_view subject{};
  string_view audience{};           ///< If the token has a list of them, this is empty; see `is_for`.
  optional<std::int64_t> expires{}; ///< In seconds since 1970, as the others; fractions are dropped.
  optional<std::int64_t> not_before{};
  optional<std::int64_t> issued{};
  string_view id{};
  /** @brief To write: an object whose members are added. After reading: all claims, for `json_reader` or `json::parse`.
   */
  string_view more{};
  string_view audiences{}; ///< After reading: the list, as JSON. To write: used if there is no `audience`.

  /** @brief Reads what is in a token, after its signature was checked. @p room is for names that have escapes, such as
   * `https:\/\/example.org`; `capacity_exceeded` if it is too small. `bad_message` if it makes no sense. */
  [[nodiscard]] static result<jwt_claims> parse(string_view payload RELOCO_LIFETIMEBOUND,
                                                span<char> room RELOCO_LIFETIMEBOUND = {}) noexcept {
    result<jwt_claims> out{jwt_claims()};
    if (auto ok = out->fill(payload, room); !ok) {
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
    json_reader r(audiences);
    (void)r.next();
    for (auto e = r.next(); e && e->kind == data_kind::text; e = r.next()) {
      if (detail::jwt::is_text(*e, who)) {
        return true;
      }
    }
    return false;
  }

private:
  [[nodiscard]] RELOCO_NOINLINE result<void> fill(string_view payload RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                                  span<char> memory RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    detail::jwt::text_room room(memory);
    detail::jwt::member_reader all(payload);
    more = payload;
    unsigned seen = 0;
    for (;;) {
      const auto another = all.next();
      if (!another) {
        return reloco::unexpected(another.error());
      }
      if (!*another) {
        return {};
      }
      std::size_t which = 0;
      while (which < detail::jwt::claim_names.size() &&
             !detail::jwt::is_text(all.name, detail::jwt::claim_names[which])) {
        ++which;
      }
      if (which == detail::jwt::claim_names.size()) {
        continue;
      }
      if ((seen >> which & 1U) != 0) {
        return reloco::unexpected(error::bad_message);
      }
      seen |= 1U << which;
      RELOCO_RETURN_IF_ERROR(take(which, payload, all, room));
    }
  }
  /** @brief Takes the value of `claim_names[which]`. */
  [[nodiscard]] RELOCO_NOINLINE result<void> take(std::size_t which,
                                                  string_view payload RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                                  detail::jwt::member_reader &all,
                                                  detail::jwt::text_room &room) noexcept {
    if (which >= 4) {
      const auto t = time_of(all.value);
      (which == 4 ? expires : which == 5 ? not_before : issued) = t;
      return t ? result<void>() : reloco::unexpected(error::bad_message);
    }
    if (which == 2 && all.value.kind == data_kind::begin_array) {
      return read_list(payload, all.reader);
    }
    const auto v = room.text(all.value);
    if (!v) {
      return reloco::unexpected(v.error());
    }
    if (which == 0) {
      issuer = *v;
    } else if (which == 1) {
      subject = *v;
    } else if (which == 2) {
      audience = *v;
    } else {
      id = *v;
    }
    return {};
  }
  [[nodiscard]] result<void> read_list(string_view payload RELOCO_LIFETIME_CAPTURE_BY_THIS, json_reader &r) noexcept {
    const std::size_t begin = r.consumed() - 1; // the bracket
    for (;;) {
      const auto e = r.next();
      if (!e || (e->kind != data_kind::text && e->kind != data_kind::end_array)) {
        return reloco::unexpected(error::bad_message);
      }
      if (e->kind == data_kind::end_array) {
        audiences = payload.substr(begin, r.consumed() - begin);
        return {};
      }
    }
  }
  /** @brief The whole seconds of a number, which may have a fraction. */
  [[nodiscard]] static optional<std::int64_t> time_of(const data_event &e) noexcept {
    if (e.kind == data_kind::integer) {
      return e.as_int64();
    }
    constexpr std::uint64_t most = std::uint64_t{1} << 62U;
    if (e.kind == data_kind::unsigned_integer) {
      return e.value < most ? optional<std::int64_t>(e.as_int64()) : optional<std::int64_t>();
    }
    if (e.kind != data_kind::number_text) {
      return nullopt;
    }
    std::uint64_t v = 0;
    bool fraction = false;
    for (const char c : e.text()) {
      fraction = fraction || c == '.';
      if (c == '-' || c == 'e' || c == 'E' || v > most / 10U) {
        return nullopt;
      }
      v = fraction ? v : v * 10U + static_cast<unsigned>(c - '0');
    }
    return static_cast<std::int64_t>(v);
  }
};

namespace detail::jwt {

/** @brief Whether @p more is an object without a claim that is a member of `jwt_claims`. */
[[nodiscard]] RELOCO_NOINLINE inline bool are_other_claims(string_view more) noexcept {
  member_reader all(more);
  for (;;) {
    const auto another = all.next();
    if (!another || !*another) {
      return another.has_value();
    }
    for (const string_view own : claim_names) {
      if (is_text(all.name, own)) {
        return false;
      }
    }
  }
}
[[nodiscard]] RELOCO_NOINLINE inline bool is_list_of_names(string_view list) noexcept {
  json_reader r(list);
  data_event e;
  if (!next_event(r, e) || e.kind != data_kind::begin_array) {
    return false;
  }
  do {
    if (!next_event(r, e)) {
      return false;
    }
  } while (e.kind == data_kind::text);
  return e.kind == data_kind::end_array && next_event(r, e).has_value();
}
/** @brief The claims that are not copied as they are; how many bytes that took. */
[[nodiscard]] RELOCO_NOINLINE inline result<std::size_t> write_known_claims(const jwt_claims &claims,
                                                                            span<char> out) noexcept {
  buffer_sink to(out.as_writable_bytes());
  json_writer w(to);
  w.begin_object();
  const auto text = [](json_writer &to_writer, string_view name, string_view v) noexcept {
    if (!v.empty()) {
      to_writer.key(name).string(v);
    }
  };
  const auto time = [](json_writer &to_writer, string_view name, const optional<std::int64_t> &v) noexcept {
    if (v) {
      to_writer.key(name).integer(*v);
    }
  };
  text(w, "iss", claims.issuer);
  text(w, "sub", claims.subject);
  text(w, "aud", claims.audience);
  time(w, "exp", claims.expires);
  time(w, "nbf", claims.not_before);
  time(w, "iat", claims.issued);
  text(w, "jti", claims.id);
  w.end_object();
  if (auto ok = w.finish(); !ok) {
    return reloco::unexpected(ok.error());
  }
  return to.size();
}

} // namespace detail::jwt

/** @brief Writes @p claims to @p out as the payload for `jwt_sign`. `invalid_argument` if `more` is no object, or has a
 * claim that is a member of `jwt_claims`, or `audiences` is no list of names. */
[[nodiscard]] inline result<string_view> write_jwt_claims(const jwt_claims &claims,
                                                          span<char> out RELOCO_LIFETIMEBOUND) noexcept {
  // These two are copied as they are, after a look at them.
  const string_view more = claims.more.trim_ascii();
  const string_view list = claims.audience.empty() ? claims.audiences : string_view();
  if ((!more.empty() && !detail::jwt::are_other_claims(more)) ||
      (!list.empty() && !detail::jwt::is_list_of_names(list))) {
    return reloco::unexpected(error::invalid_argument);
  }
  const auto known = detail::jwt::write_known_claims(claims, out);
  if (!known) {
    return reloco::unexpected(known.error());
  }
  std::size_t size = *known;
  auto add = [&out, &size](string_view name, string_view v, string_view last) noexcept {
    // {"iss":"x"} becomes {"iss":"x",name v last, where the brace is in v or last
    const string_view comma = size > 2 ? string_view(",") : string_view();
    --size;
    for (const string_view piece : {comma, name, v, last}) {
      if (piece.size() > out.size() - size) {
        return false;
      }
      out.subspan(size, piece.size()).copy_from(span<const char>(piece));
      size += piece.size();
    }
    return true;
  };
  const string_view inside = more.empty() ? more : more.substr(1);
  if ((!list.empty() && !add("\"aud\":", list, "}")) ||
      (!inside.trim_ascii().empty() && inside.trim_ascii() != "}" && !add("", inside, ""))) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  return string_view(span<const char>(out.first(size)));
}

struct RELOCO_POINTER jwt_options {
  string_view key_id{};
  string_view type{"JWT"};
};

namespace detail::jwt {

/** @brief All but the signature, and the dot before it. */
[[nodiscard]] RELOCO_NOINLINE inline result<void>
write_signed(encoder &to, jwt_algorithm algorithm, string_view payload, const jwt_options &options) noexcept {
  json_writer w(to);
  w.begin_object().key("alg").string(names[static_cast<std::size_t>(algorithm)]);
  if (!options.type.empty()) {
    w.key("typ").string(options.type);
  }
  if (!options.key_id.empty()) {
    w.key("kid").string(options.key_id);
  }
  w.end_object();
  if (auto ok = w.finish(); !ok) {
    return ok;
  }
  if (auto ok = to.dot(); !ok) {
    return ok;
  }
  if (auto ok = to(payload.as_bytes()); !ok) {
    return ok;
  }
  return to.end();
}
[[nodiscard]] RELOCO_NOINLINE inline result<string_view> finish(encoder &to, span<const std::byte> signature) noexcept {
  if (auto ok = to.dot(); !ok) {
    return reloco::unexpected(ok.error());
  }
  if (auto ok = to(signature); !ok) {
    return reloco::unexpected(ok.error());
  }
  if (auto ok = to.end(); !ok) {
    return reloco::unexpected(ok.error());
  }
  return to.text();
}
[[nodiscard]] constexpr std::size_t mac_size(jwt_algorithm a) noexcept {
  return a == jwt_algorithm::hs256 ? 32 : a == jwt_algorithm::hs384 ? 48 : a == jwt_algorithm::hs512 ? 64 : 0;
}
template <typename Hasher>
[[nodiscard]] RELOCO_NOINLINE result<void> mac(span<const std::byte> key, string_view text,
                                               span<std::byte> out) noexcept {
  Hasher h(key);
  const auto tag = h.update(text.as_bytes()).finish();
  if (!tag) {
    return reloco::unexpected(tag.error());
  }
  out.copy_from(tag->as_span());
  return {};
}
[[nodiscard]] inline result<void> mac(const jwt_secret &key, string_view text, span<std::byte> out) noexcept {
  if (out.empty() || key.key.size() < out.size()) {
    return reloco::unexpected(error::invalid_argument);
  }
  return out.size() == 32   ? mac<hmac_sha256_hasher>(key.key, text, out)
         : out.size() == 48 ? mac<hmac_sha384_hasher>(key.key, text, out)
                            : mac<hmac_sha512_hasher>(key.key, text, out);
}
template <typename Signer>
[[nodiscard]] RELOCO_NOINLINE result<string_view> sign_and_finish(Signer &key, encoder &to) noexcept {
  const auto s = key.sign(to.text().as_bytes());
  if (!s) {
    return reloco::unexpected(s.error());
  }
  return finish(to, s->as_span());
}
/** @brief @p hash is one of the functions of `digest.hpp`. */
template <typename Rsa, typename Hash>
[[nodiscard]] RELOCO_NOINLINE result<void> verify_rsa(Rsa &rsa, const rsa_public_key &key, rsa_padding padding,
                                                      Hash hash, string_view text,
                                                      span<const std::byte> signature) noexcept {
  const auto digest = hash(text.as_bytes());
  if (!digest) {
    return reloco::unexpected(digest.error());
  }
  return rsa.verify_digest(key, padding, *digest, signature);
}

} // namespace detail::jwt

/** @brief Signs @p payload, which is JSON, and writes the token to @p out. `capacity_exceeded` if it is too small. */
template <typename Signer>
[[nodiscard]] result<string_view> jwt_sign(Signer &key, string_view payload, span<char> out RELOCO_LIFETIMEBOUND,
                                           const jwt_options &options = {}) noexcept {
  detail::jwt::encoder to(out);
  if (auto ok = detail::jwt::write_signed(to, jwt_algorithm_of<Signer>::value, payload, options); !ok) {
    return reloco::unexpected(ok.error());
  }
  return detail::jwt::sign_and_finish(key, to);
}
/** @brief The same with a key that both sides have. `invalid_argument` if it is too short. */
[[nodiscard]] inline result<string_view> jwt_sign(const jwt_secret &key, string_view payload,
                                                  span<char> out RELOCO_LIFETIMEBOUND,
                                                  const jwt_options &options = {}) noexcept {
  detail::jwt::encoder to(out);
  if (auto ok = detail::jwt::write_signed(to, key.algorithm, payload, options); !ok) {
    return reloco::unexpected(ok.error());
  }
  array<std::byte, 64> tag{};
  const span<std::byte> used = tag.as_span().first(detail::jwt::mac_size(key.algorithm));
  if (auto ok = detail::jwt::mac(key, to.text(), used); !ok) {
    return reloco::unexpected(ok.error());
  }
  return detail::jwt::finish(to, used);
}

/** @brief The payload of @p token, for `jwt_claims::parse`, if the owner of @p key signed it: `security_violation` if
 * not, or if it names another algorithm than that of the key. */
template <typename Verifier> [[nodiscard]] result<string_view> jwt_verify(const jwt &token, Verifier &key) noexcept {
  typename Verifier::signature_type s{};
  if (token.algorithm() != jwt_algorithm_of<Verifier>::value || token.signature().size() != s.size()) {
    return reloco::unexpected(error::security_violation);
  }
  s.as_span().copy_from(token.signature());
  if (auto ok = key.verify(token.signed_text().as_bytes(), s); !ok) {
    return reloco::unexpected(ok.error());
  }
  return token.unchecked_payload();
}
/** @brief The same for a key that both sides have. */
[[nodiscard]] inline result<string_view> jwt_verify(const jwt &token, const jwt_secret &key) noexcept {
  array<std::byte, 64> tag{};
  const span<std::byte> used = tag.as_span().first(detail::jwt::mac_size(key.algorithm));
  if (auto ok = detail::jwt::mac(key, token.signed_text(), used); !ok) {
    return reloco::unexpected(ok.error());
  }
  if (token.algorithm() != key.algorithm || token.signature().size() != used.size() ||
      !ct_eq(token.signature(), used).declassify()) {
    return reloco::unexpected(error::security_violation);
  }
  return token.unchecked_payload();
}
/** @brief The same for RSA: @p rsa is an `rsa_verifier`, and @p algorithm the one that belongs to @p key. */
template <typename Rsa>
[[nodiscard]] result<string_view> jwt_verify(const jwt &token, Rsa &rsa, const rsa_public_key &key,
                                             jwt_algorithm algorithm = jwt_algorithm::rs256) noexcept {
  if (algorithm < jwt_algorithm::rs256) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (token.algorithm() != algorithm) {
    return reloco::unexpected(error::security_violation);
  }
  const bool pss = algorithm >= jwt_algorithm::ps256;
  const rsa_padding padding = pss ? rsa_padding::pss : rsa_padding::pkcs1;
  auto check = [&](auto hash) noexcept {
    return detail::jwt::verify_rsa(rsa, key, padding, hash, token.signed_text(), token.signature());
  };
  const auto ok = algorithm == jwt_algorithm::rs256 || algorithm == jwt_algorithm::ps256
                      ? check([](span<const std::byte> text) noexcept { return sha256(text); })
                  : algorithm == jwt_algorithm::rs384 || algorithm == jwt_algorithm::ps384
                      ? check([](span<const std::byte> text) noexcept { return sha384(text); })
                      : check([](span<const std::byte> text) noexcept { return sha512(text); });
  if (!ok) {
    return reloco::unexpected(ok.error());
  }
  return token.unchecked_payload();
}

} // namespace reloco
