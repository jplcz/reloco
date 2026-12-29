// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http_auth.hpp
 * @brief Logging in over HTTP with a name and a password: Basic (RFC 7617) and Digest (RFC 7616), for clients and for
 * servers.
 *
 * @code
 * // the client, after a 401; the header is WWW-Authenticate, or Proxy-Authenticate after a 407
 * auto ask = http::digest_challenge::parse(header);                         // result; not_found if it is Basic
 * http::credentials me{"ann", password};
 * auto text = ask ? http::write_digest_answer(room, *ask, me, "GET", "/items?page=2", count, random)
 *                 : http::write_basic(room, me);
 * request.header("Authorization", *text);                                   // or Proxy-Authorization
 *
 * // the server
 * auto who = http::parse_basic(header, room);                               // result<credentials>
 * if (!who || !is_right(who->user, who->password)) answer(401, "WWW-Authenticate", R"(Basic realm="Items")");
 * @endcode
 *
 * - **Basic sends the password as it is.** Use it only over TLS.
 * - Digest does not send it, but whoever listens can try passwords, and a site in the middle can ask for Basic. TLS is
 *   needed there as well. It is here for devices that know nothing better, such as cameras.
 * - A server checks a digest with `digest_answer`, for which it needs the password, or `digest_secret` in its place:
 *   that is as good as the password, so store it as such. Passwords for Basic belong into `password.hpp`.
 * - The algorithm is SHA-256, or MD5 with what is older. If a server offers both, take the header with SHA-256.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code makes the hashes. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback (see `digest.hpp`). MD5 is always reloco's own, and broken by itself.
 */

#include "array.hpp"
#include "base64.hpp"
#include "civil_time.hpp"
#include "constant_time.hpp"
#include "detail/crypto/md5.hpp"
#include "detail/http_parameters.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hex.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "random.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::http {

/** @brief Who somebody says to be. */
struct RELOCO_POINTER credentials {
  string_view user{};
  string_view password{};
};

/** @brief Writes `Basic ...` to @p out. `invalid_argument` if there is a colon in the name, or a control character;
 * `capacity_exceeded`. */
[[nodiscard]] inline result<string_view> write_basic(span<char> out RELOCO_LIFETIMEBOUND,
                                                     const credentials &who) noexcept {
  constexpr string_view scheme = "Basic ";
  for (const string_view s : {who.user, who.password}) {
    for (const char c : s) {
      if (static_cast<unsigned char>(c) < ' ' || c == '\x7F') {
        return reloco::unexpected(error::invalid_argument);
      }
    }
  }
  if (who.user.find(':') != string_view::npos) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (out.size() < scheme.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  out.first(scheme.size()).copy_from(span<const char>(scheme));
  std::size_t n = scheme.size();
  array<std::byte, 48> group{};
  std::size_t held = 0;
  bool full = false;
  const auto flush = [&]() noexcept {
    const auto done = base64_encode(group.as_span().first(held), out.subspan(n));
    n += done.value_or(0);
    full = full || !done;
    held = 0;
  };
  const auto put = [&](string_view s) noexcept {
    for (const std::byte b : s.as_bytes()) {
      group[held++] = b;
      if (held == group.size()) {
        flush();
      }
    }
  };
  put(who.user);
  put(":");
  put(who.password);
  flush();
  secure_wipe(group);
  if (full) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  return string_view(span<const char>(out.first(n)));
}
/** @brief Reads an `Authorization: Basic` header into @p room, which has to be wiped after use. `not_found` for another
 * scheme, `bad_message` if it is damaged, `capacity_exceeded`. */
[[nodiscard]] inline result<credentials> parse_basic(string_view header,
                                                     span<char> room RELOCO_LIFETIMEBOUND) noexcept {
  if (!header.substr(0, 6).eq_ignore_ascii_case(string_view("basic "))) {
    return reloco::unexpected(error::not_found);
  }
  const auto n = base64_decode(header.substr(6).trim_ascii(), room.as_writable_bytes());
  if (!n) {
    return reloco::unexpected(n.error() == error::invalid_argument ? error::bad_message : n.error());
  }
  const string_view text(span<const char>(room.first(*n)));
  const std::size_t colon = text.find(':');
  if (colon == string_view::npos) {
    return reloco::unexpected(error::bad_message);
  }
  return credentials{text.substr(0, colon), text.substr(colon + 1)};
}

enum class digest_algorithm : std::uint8_t { md5, sha256 };

namespace detail {

/** @brief A hash as hexadecimal digits. */
struct hex_digest {
  array<char, 64> text{};
  std::size_t size{0};
  [[nodiscard]] string_view view() const & noexcept RELOCO_LIFETIMEBOUND {
    return string_view(span<const char>(text).first(size));
  }
};
template <typename Hasher>
[[nodiscard]] RELOCO_NOINLINE result<hex_digest> hash_joined_with(span<const string_view> parts) noexcept {
  Hasher h;
  bool first = true;
  for (const string_view p : parts) {
    if (!first) {
      h.update(string_view(":").as_bytes());
    }
    first = false;
    h.update(p.as_bytes());
  }
  const result<typename Hasher::digest_type> d = h.finish();
  if (!d) {
    return reloco::unexpected(d.error());
  }
  hex_digest out;
  out.size = 2 * d->size();
  (void)hex_encode(d->as_span(), out.text.as_span());
  return out;
}
/** @brief The hash of all parts, with colons between them. */
[[nodiscard]] inline result<hex_digest> hash_joined(digest_algorithm a, span<const string_view> parts) noexcept {
  return a == digest_algorithm::md5 ? hash_joined_with<reloco::detail::md5_hasher>(parts)
                                    : hash_joined_with<sha256_hasher>(parts);
}

/** @brief What both headers have. */
struct RELOCO_POINTER digest_values {
  string_view realm{};
  string_view nonce{};
  string_view opaque{};
  digest_algorithm algorithm{digest_algorithm::md5};
  bool session{false}; ///< The algorithm ends with `-sess`.
};
[[nodiscard]] inline bool read_algorithm(string_view name, digest_values &out) noexcept {
  const bool session = name.size() > 5 && name.substr(name.size() - 5).eq_ignore_ascii_case(string_view("-sess"));
  const string_view base = session ? name.substr(0, name.size() - 5) : name;
  const bool sha = base.eq_ignore_ascii_case(string_view("SHA-256"));
  out.session = session;
  out.algorithm = sha ? digest_algorithm::sha256 : digest_algorithm::md5;
  return sha || base.eq_ignore_ascii_case(string_view("MD5"));
}

/** @brief The digits that prove the password. @p secret is what `digest_secret` gives. */
[[nodiscard]] inline result<hex_digest> digest_response(const digest_values &v, string_view secret, string_view method,
                                                        string_view target, string_view count, string_view own_nonce,
                                                        bool with_count) noexcept {
  hex_digest session;
  if (v.session) {
    const array<string_view, 3> parts{secret, v.nonce, own_nonce};
    const auto h = hash_joined(v.algorithm, parts.as_span());
    if (!h) {
      return h;
    }
    session = *h;
  }
  const array<string_view, 2> request{method, target};
  const auto what = hash_joined(v.algorithm, request.as_span());
  if (!what) {
    return what;
  }
  const string_view first = v.session ? session.view() : secret;
  if (!with_count) {
    const array<string_view, 3> parts{first, v.nonce, what->view()};
    return hash_joined(v.algorithm, parts.as_span());
  }
  const array<string_view, 6> parts{first, v.nonce, count, own_nonce, "auth", what->view()};
  return hash_joined(v.algorithm, parts.as_span());
}

struct RELOCO_POINTER header_text {
  explicit header_text(span<char> to RELOCO_LIFETIMEBOUND) noexcept : out(to) {}
  void put(string_view s) noexcept {
    for (const char c : s) {
      if (size < out.size()) {
        out[size] = c;
      }
      ++size;
    }
  }
  /** @brief A value in quotes. Those that came in a header keep their escapes. */
  void quoted(string_view name, string_view value) noexcept {
    put(name);
    put("=\"");
    put(value);
    put("\"");
  }
  [[nodiscard]] result<string_view> finish() const noexcept {
    if (size > out.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return string_view(span<const char>(out.first(size)));
  }
  span<char> out;
  std::size_t size{0};
};
/** @brief Whether @p s, which keeps its escapes, may stand between quotes again. */
[[nodiscard]] constexpr bool is_quoted_text(string_view s) noexcept {
  bool escaped = false;
  for (const char c : s) {
    if (static_cast<unsigned char>(c) < ' ' || c == '\x7F' || (c == '"' && !escaped)) {
      return false;
    }
    escaped = c == '\\' && !escaped;
  }
  return !escaped;
}
/** @brief Whether @p s may stand between quotes as it is. */
[[nodiscard]] constexpr bool is_plain(string_view s) noexcept {
  for (const char c : s) {
    if (static_cast<unsigned char>(c) < ' ' || c == '"' || c == '\\' || c == '\x7F') {
      return false;
    }
  }
  return true;
}

} // namespace detail

/** @brief What stands for a password in a digest: the hash of name, realm and password, as hexadecimal digits. */
[[nodiscard]] inline result<detail::hex_digest>
digest_secret(const credentials &who, string_view realm,
              digest_algorithm algorithm = digest_algorithm::sha256) noexcept {
  const array<string_view, 3> parts{who.user, realm, who.password};
  return detail::hash_joined(algorithm, parts.as_span());
}

/** @brief What a server wants to have hashed. */
struct RELOCO_POINTER digest_challenge {
  detail::digest_values values{};
  bool stale{false};      ///< The password was right, but the number too old: answer again without asking the user.
  bool with_count{false}; ///< `qop="auth"`, as all but very old servers have it.

  /** @brief Reads a `WWW-Authenticate` or `Proxy-Authenticate` header, also with several challenges in it.
   * `not_found` if none is a digest, `unsupported_operation` for an algorithm that is not here, `bad_message`. */
  [[nodiscard]] static result<digest_challenge> parse(string_view header RELOCO_LIFETIMEBOUND) noexcept {
    digest_challenge c;
    bool inside = false;
    bool found = false;
    while (!header.empty()) {
      string_view one = detail::take_element(header, ',');
      // "Digest realm=..." begins a challenge; "realm=..." goes on with it.
      const std::size_t space = one.find(' ');
      const std::size_t equals = one.find('=');
      if (space != string_view::npos && space < equals && detail::is_token(one.substr(0, space)) &&
          !one.substr(space).trim_ascii().starts_with("=")) {
        if (found) {
          break; // the first one it is
        }
        inside = one.substr(0, space).eq_ignore_ascii_case(string_view("digest"));
        found = inside;
        one = one.substr(space).trim_ascii();
      }
      if (inside) {
        const detail::parameter p = detail::split_parameter(one);
        const auto is = [&p](string_view name) noexcept { return p.name.eq_ignore_ascii_case(name); };
        if (is("realm")) {
          c.values.realm = p.value;
        } else if (is("nonce")) {
          c.values.nonce = p.value;
        } else if (is("opaque")) {
          c.values.opaque = p.value;
        } else if (is("stale")) {
          c.stale = p.value.eq_ignore_ascii_case(string_view("true"));
        } else if (is("algorithm")) {
          if (!detail::read_algorithm(p.value, c.values)) {
            return reloco::unexpected(error::unsupported_operation);
          }
        } else if (is("qop")) {
          string_view all = p.value;
          while (!all.empty()) {
            c.with_count = detail::take_element(all, ',').eq_ignore_ascii_case(string_view("auth")) || c.with_count;
          }
          if (!c.with_count) {
            return reloco::unexpected(error::unsupported_operation); // it wants the body in it
          }
        }
      }
    }
    if (!found) {
      return reloco::unexpected(error::not_found);
    }
    if (c.values.nonce.empty() || !detail::is_quoted_text(c.values.nonce) || !detail::is_quoted_text(c.values.realm) ||
        !detail::is_quoted_text(c.values.opaque)) {
      return reloco::unexpected(error::bad_message);
    }
    return c;
  }
};

/**
 * @brief Writes the `Authorization` header that answers @p c to @p out, for a request of @p method and @p target, which
 * are as in its first line. @p count is 1 for the first answer to a challenge, and one more each time it is used again.
 * @p random is a generator as in `random.hpp`, well seeded. `invalid_argument` if the name has a quote; and
 * `capacity_exceeded`.
 */
template <typename Rng>
[[nodiscard]] result<string_view> write_digest_answer(span<char> out RELOCO_LIFETIMEBOUND, const digest_challenge &c,
                                                      const credentials &who, string_view method, string_view target,
                                                      std::uint32_t count, Rng &random) noexcept {
  if (!detail::is_plain(who.user) || !detail::is_plain(target)) {
    return reloco::unexpected(error::invalid_argument);
  }
  constexpr string_view digits = "0123456789abcdef";
  array<char, 16> own{};
  std::uint64_t number = next_u64(random);
  for (char &ch : own) {
    ch = digits[static_cast<std::size_t>(number & 15U)];
    number >>= 4U;
  }
  array<char, 8> times{};
  for (std::size_t i = 0; i < 8; ++i) {
    times[i] = digits[count >> (28U - 4U * i) & 15U];
  }
  const string_view own_nonce{span<const char>(own)};
  const string_view uses{span<const char>(times)};
  const auto secret = digest_secret(who, c.values.realm, c.values.algorithm);
  if (!secret) {
    return reloco::unexpected(secret.error());
  }
  const auto response =
      detail::digest_response(c.values, secret->view(), method, target, uses, own_nonce, c.with_count);
  if (!response) {
    return reloco::unexpected(response.error());
  }
  detail::header_text w(out);
  w.put("Digest ");
  w.quoted("username", who.user);
  w.quoted(", realm", c.values.realm);
  w.quoted(", nonce", c.values.nonce);
  w.quoted(", uri", target);
  w.quoted(", response", response->view());
  w.put(", algorithm=");
  w.put(c.values.algorithm == digest_algorithm::md5 ? string_view("MD5") : string_view("SHA-256"));
  w.put(c.values.session ? string_view("-sess") : string_view());
  if (c.with_count) {
    w.put(", qop=auth, nc=");
    w.put(uses);
  }
  if (c.with_count || c.values.session) {
    w.quoted(", cnonce", own_nonce);
  }
  if (!c.values.opaque.empty()) {
    w.quoted(", opaque", c.values.opaque);
  }
  return w.finish();
}

// ---- the server ---------------------------------------------------------------------------------------------------

/** @brief A number for a challenge, which a server can recognize without having stored it: the time, and proof that it
 * was made with the server's secret. */
class digest_nonce {
public:
  /** @brief @p secret: 32 random bytes that only the server has. */
  [[nodiscard]] static result<digest_nonce> make(span<const std::byte> secret, const civil_time &now) noexcept {
    digest_nonce out;
    const auto t = static_cast<std::uint64_t>(now.unix_seconds());
    array<std::byte, 8> time{};
    for (std::size_t i = 0; i < 8; ++i) {
      time[i] = static_cast<std::byte>(t >> (56U - 8U * i) & 0xFFU);
    }
    const auto tag = hmac_sha256(secret, time.as_span());
    if (!tag) {
      return reloco::unexpected(tag.error());
    }
    (void)hex_encode(time.as_span(), out.text_.as_span().first(16));
    (void)hex_encode(tag->as_span().first(16), out.text_.as_span().subspan(16));
    return out;
  }
  /** @brief Whether @p nonce is one of ours, and at most @p seconds old. If not, send a new one; `stale` if
   * `digest_answer::check` says that the password is right. */
  [[nodiscard]] static bool is_fresh(string_view nonce, span<const std::byte> secret, const civil_time &now,
                                     std::uint32_t seconds = 300) noexcept {
    array<std::byte, 8> time{};
    if (nonce.size() != 48 || !hex_decode(nonce.substr(0, 16), time.as_span())) {
      return false;
    }
    std::uint64_t t = 0;
    for (const std::byte b : time) {
      t = t << 8U | std::to_integer<std::uint64_t>(b);
    }
    const auto age = static_cast<std::uint64_t>(now.unix_seconds()) - t; // huge for one from the future
    const auto made = civil_time::from_unix(static_cast<std::int64_t>(t));
    if (age > seconds || !made) {
      return false;
    }
    const auto right = make(secret, *made);
    return right && ct_eq(right->view().as_bytes(), nonce.as_bytes()).declassify();
  }
  [[nodiscard]] string_view view() const & noexcept RELOCO_LIFETIMEBOUND {
    return string_view(span<const char>(text_));
  }

private:
  array<char, 48> text_{};
};

/** @brief Writes the `WWW-Authenticate` header of a 401. `invalid_argument` if the realm has a quote. */
[[nodiscard]] inline result<string_view>
write_digest_challenge(span<char> out RELOCO_LIFETIMEBOUND, string_view realm, string_view nonce, bool stale = false,
                       digest_algorithm algorithm = digest_algorithm::sha256) noexcept {
  if (!detail::is_plain(realm) || !detail::is_plain(nonce)) {
    return reloco::unexpected(error::invalid_argument);
  }
  detail::header_text w(out);
  w.put("Digest ");
  w.quoted("realm", realm);
  w.quoted(", nonce", nonce);
  w.put(algorithm == digest_algorithm::md5 ? string_view(", algorithm=MD5") : string_view(", algorithm=SHA-256"));
  w.put(", qop=\"auth\"");
  w.put(stale ? string_view(", stale=true") : string_view());
  return w.finish();
}

/** @brief An `Authorization: Digest` header, taken apart. */
struct RELOCO_POINTER digest_answer {
  detail::digest_values values{};
  string_view user{};
  string_view target{};
  string_view response{};
  string_view own_nonce{};
  string_view count{}; ///< 8 hexadecimal digits. If it is no higher than the last with this nonce, it is a copy.

  /** @brief `not_found` for another scheme, `unsupported_operation` for an algorithm that is not here, `bad_message` if
   * something is missing. */
  [[nodiscard]] static result<digest_answer> parse(string_view header RELOCO_LIFETIMEBOUND) noexcept {
    if (!header.substr(0, 7).eq_ignore_ascii_case(string_view("digest "))) {
      return reloco::unexpected(error::not_found);
    }
    header = header.substr(7);
    digest_answer a;
    bool auth = false;
    while (!header.empty()) {
      const detail::parameter p = detail::split_parameter(detail::take_element(header, ','));
      const auto is = [&p](string_view name) noexcept { return p.name.eq_ignore_ascii_case(name); };
      if (is("algorithm") && !detail::read_algorithm(p.value, a.values)) {
        return reloco::unexpected(error::unsupported_operation);
      }
      auth = auth || (is("qop") && p.value.eq_ignore_ascii_case(string_view("auth")));
      a.user = is("username") ? p.value : a.user;
      a.values.realm = is("realm") ? p.value : a.values.realm;
      a.values.nonce = is("nonce") ? p.value : a.values.nonce;
      a.target = is("uri") ? p.value : a.target;
      a.response = is("response") ? p.value : a.response;
      a.own_nonce = is("cnonce") ? p.value : a.own_nonce;
      a.count = is("nc") ? p.value : a.count;
    }
    if (!auth || a.user.empty() || a.values.nonce.empty() || a.target.empty() || a.response.empty() ||
        a.own_nonce.empty() || a.count.size() != 8) {
      return reloco::unexpected(error::bad_message);
    }
    return a;
  }

  /**
   * @brief `security_violation` unless whoever sent this knows the password. @p secret is what `digest_secret` gives
   * for `user`, with the realm and the algorithm that the server asked for; @p method and @p target are those of the
   * request.
   *
   * It does not look at the nonce: `digest_nonce::is_fresh` does.
   */
  [[nodiscard]] result<void> check(string_view secret, string_view method, string_view request_target) const noexcept {
    const std::size_t size = values.algorithm == digest_algorithm::md5 ? 32 : 64;
    if (secret.size() != size || target != request_target) {
      return reloco::unexpected(error::security_violation);
    }
    const auto right = detail::digest_response(values, secret, method, target, count, own_nonce, true);
    if (!right) {
      return reloco::unexpected(right.error());
    }
    if (response.size() != size || !ct_eq(right->view().as_bytes(), response.as_bytes()).declassify()) {
      return reloco::unexpected(error::security_violation);
    }
    return {};
  }
};

} // namespace reloco::http
