// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file webauthn.hpp
 * @brief Logins with passkeys and security keys (WebAuthn, FIDO2): the server's side, without allocating.
 *
 * @code
 * reloco::webauthn_expected mine;
 * mine.challenge = challenge;                        // 16 to 64 random bytes, sent to this browser, for one use
 * mine.origins = origins;                            // {"https://example.com"}
 * mine.rp_id = "example.com";
 *
 * // navigator.credentials.create(): keep id, public_key and counter with the account.
 * auto made = reloco::webauthn_register(client_data_json, attestation_object, mine);
 *
 * // navigator.credentials.get(): the account that has the credential with this id.
 * auto in = reloco::webauthn_check(client_data_json, authenticator_data, signature, account.public_key, mine);
 * if (!in) ...                                       // security_violation: not that key, page or challenge
 * if (reloco::webauthn_is_copy(account.counter, in->counter)) ...               // perhaps somebody copied the key
 * account.counter = in->counter;
 * @endcode
 *
 * - The browser gives all of these as bytes, `ArrayBuffer`s. How they reach the server is up to the page.
 * - Keys: ES256 (-7), EdDSA (-8), ES384 (-35), and RS256 (-257) with a `rsa_verifier`. Offer the page those that the
 *   chosen crypto library has.
 * - Who made the authenticator (attestation) is not checked: `format` and `statement` have what it says, for those who
 *   must know. Most sites ask for `none`.
 * - The challenge is what makes an answer good for once: forget it as soon as it was used, and after some minutes.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code checks the signature. It is NOT meant for security:
 * nobody reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead
 * of that fallback (see `digest.hpp`).
 */

#include "array.hpp"
#include "base64.hpp"
#include "cbor_item.hpp"
#include "cose.hpp"
#include "der.hpp"
#include "detail/compat.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "jwt.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "rsa_key.hpp"
#include "signature.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "x509_verify.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief What the server knows about a login that it waits for. */
struct RELOCO_POINTER webauthn_expected {
  span<const std::byte> challenge{}; ///< As it was sent.
  span<const string_view> origins{}; ///< Of the pages that may ask: `https://example.com`, with the port if any.
  string_view rp_id{};               ///< The domain that the credentials are for.
  bool user_verified{true};          ///< Asks for a PIN, a finger, a face; not only a touch.
};

/** @brief What the authenticator says about itself and the user. */
struct webauthn_flags {
  bool present{false};  ///< Somebody touched it.
  bool verified{false}; ///< It knows who.
  bool can_sync{false}; ///< The key may be copied to the user's other devices,
  bool synced{false};   ///< and was.
};

/** @brief A new credential, to be kept with the account. */
struct RELOCO_POINTER webauthn_credential {
  span<const std::byte> id{};         ///< Up to 1023 bytes.
  span<const std::byte> public_key{}; ///< A COSE key, as `webauthn_check` takes it.
  span<const std::byte> model{};      ///< Of the authenticator: the 16 bytes of its AAGUID, often zeros.
  std::uint32_t counter{0};
  webauthn_flags flags{};
  string_view format{};              ///< Of the attestation, such as `none` or `packed`,
  span<const std::byte> statement{}; ///< and the content of its CBOR map.
};
/** @brief A good login. */
struct webauthn_login {
  std::uint32_t counter{0};
  webauthn_flags flags{};
};

/** @brief Whether a counter that did not grow means that there are two of an authenticator. Those that do not count,
 * as passkeys that are synced, always say 0. */
[[nodiscard]] constexpr bool webauthn_is_copy(std::uint32_t before, std::uint32_t now) noexcept {
  return (before != 0 || now != 0) && now <= before;
}

namespace detail::webauthn {

/** @brief The fields of the client data that matter. */
struct RELOCO_POINTER client_data {
  data_event type{};
  data_event challenge{};
  data_event origin{};
  unsigned seen{0}; // each once

  [[nodiscard]] RELOCO_NOINLINE result<void> read(span<const std::byte> json RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    jwt::member_reader all(string_view::from_bytes(json));
    for (;;) {
      const auto more = all.next();
      if (!more) {
        return reloco::unexpected(more.error());
      }
      if (!*more) {
        break;
      }
      const unsigned bit = jwt::is_text(all.name, "type")        ? 1U
                           : jwt::is_text(all.name, "challenge") ? 2U
                           : jwt::is_text(all.name, "origin")    ? 4U
                                                                 : 0U;
      if ((seen & bit) != 0) {
        return reloco::unexpected(error::bad_message);
      }
      seen |= bit;
      (bit == 1U ? type : bit == 2U ? challenge : bit == 4U ? origin : ignored) = all.value;
    }
    return seen == 7U ? result<void>() : result<void>(reloco::unexpected(error::bad_message));
  }

private:
  data_event ignored{};
};
[[nodiscard]] inline bool is_challenge(const data_event &text, span<const std::byte> expected) noexcept {
  array<std::byte, 64> bytes{};
  if (text.kind != data_kind::text || text.encoded || expected.empty()) {
    return false;
  }
  const auto n = base64_decode(text.text(), bytes.as_span(), base64_variant::url_unpadded);
  return n && bytes.as_span().first(*n).equals(expected);
}
/** @brief Whether the browser asked for the right thing, with the right challenge, for one of our pages. */
[[nodiscard]] RELOCO_NOINLINE inline result<void> check_client(span<const std::byte> json, string_view type,
                                                               const webauthn_expected &mine) noexcept {
  client_data c;
  RELOCO_RETURN_IF_ERROR(c.read(json));
  bool ours = false;
  for (const string_view origin : mine.origins) {
    ours = ours || jwt::is_text(c.origin, origin);
  }
  if (!ours || !jwt::is_text(c.type, type) || !is_challenge(c.challenge, mine.challenge)) {
    return reloco::unexpected(error::security_violation);
  }
  return {};
}

/** @brief The authenticator data: 37 bytes, and for a new credential that. */
struct RELOCO_POINTER authenticator_data {
  span<const std::byte> relying_party{};
  span<const std::byte> rest{};
  std::uint32_t counter{0};
  unsigned flags{0};

  [[nodiscard]] static result<authenticator_data> parse(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
    if (in.size() < 37) {
      return reloco::unexpected(error::bad_message);
    }
    authenticator_data out;
    out.relying_party = in.first(32);
    out.flags = std::to_integer<unsigned>(in[32]);
    for (std::size_t i = 33; i < 37; ++i) {
      out.counter = out.counter << 8U | std::to_integer<std::uint32_t>(in[i]);
    }
    out.rest = in.subspan(37);
    return out;
  }
  [[nodiscard]] constexpr bool has_credential() const noexcept { return (flags & 0x40U) != 0; }
  [[nodiscard]] constexpr webauthn_flags said() const noexcept {
    return {(flags & 1U) != 0, (flags & 4U) != 0, (flags & 8U) != 0, (flags & 16U) != 0};
  }
  /** @brief For our domain, with the user there. */
  [[nodiscard]] RELOCO_NOINLINE result<void> check(const webauthn_expected &mine) const noexcept {
    const auto hash = sha256(mine.rp_id.as_bytes());
    if (!hash) {
      return reloco::unexpected(hash.error());
    }
    const webauthn_flags f = said();
    if (!relying_party.equals(hash->as_span()) || !f.present || (mine.user_verified && !f.verified)) {
      return reloco::unexpected(error::security_violation);
    }
    return {};
  }
};

/** @brief What is left after the CBOR values that @p in should end with: a key, if there is one, and extensions. */
[[nodiscard]] inline result<span<const std::byte>> first_item(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
  cbor_item_reader r(in);
  const auto map = r.map();
  if (!map) {
    return reloco::unexpected(error::bad_message);
  }
  return in.first(in.size() - r.rest().size());
}

/** @brief The numbers of a COSE key for RSA: `n` is -1 and `e` is -2. */
[[nodiscard]] RELOCO_NOINLINE inline result<rsa_public_key>
rsa_of(span<const std::byte> key RELOCO_LIFETIMEBOUND) noexcept {
  cbor_item_reader all(key);
  const auto map = all.map();
  if (!map || !all.at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  const auto n = cbor_find(map->rest(), -1);
  const auto e = cbor_find(map->rest(), -2);
  if (!n.has_value() || !e.has_value() || n->kind != cbor_kind::bytes || e->kind != cbor_kind::bytes) {
    return reloco::unexpected(error::bad_message);
  }
  rsa_public_key out;
  out.modulus = n->content;
  out.exponent = e->content;
  return out;
}
/** @brief The algorithm (3) of a COSE key, which registration wants. */
[[nodiscard]] RELOCO_NOINLINE inline result<std::int64_t> algorithm_of(span<const std::byte> key) noexcept {
  cbor_item_reader all(key);
  const auto map = all.map();
  const auto a = map ? cbor_find(map->rest(), 3) : optional<cbor_item>();
  if (!a.has_value() || !all.at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  return a->as_integer();
}

/** @brief What is signed: the authenticator data and the hash of the client data, for a hash that is not SHA-256. */
template <hash_kind Hash>
[[nodiscard]] RELOCO_NOINLINE result<array<std::byte, hash_size(Hash)>>
digest_of(span<const std::byte> authenticator, const sha256_digest &client) noexcept {
  hasher<Hash, false> h;
  return h.update(authenticator).update(client.as_span()).finish();
}

template <pk_kind Kind, typename Digest, typename Key>
[[nodiscard]] RELOCO_NOINLINE result<void> check_ecdsa(const Key &key, const result<Digest> &digest,
                                                       span<const std::byte> signature) noexcept {
  if constexpr (pk_engine<Kind>::verifies) {
    if (!key || !digest) {
      return reloco::unexpected(key ? digest.error() : key.error());
    }
    const auto s = [&]() noexcept {
      if constexpr (Kind == pk_kind::ecdsa_p384) {
        return der::read_ecdsa_p384(signature);
      } else {
        return der::read_ecdsa_p256(signature);
      }
    }();
    if (!s) {
      return reloco::unexpected(error::security_violation);
    }
    verifier<Kind> v(*key);
    return v.verify_digest(*digest, *s);
  } else {
    (void)key;
    (void)digest;
    (void)signature;
    return reloco::unexpected(error::unsupported_operation);
  }
}
/** @brief Ed25519 takes the text as a whole: @p Kind is there so that nothing is made if the library cannot. */
template <pk_kind Kind>
[[nodiscard]] RELOCO_NOINLINE result<void>
check_ed25519(const result<ed25519_public_key> &key, span<const std::byte> authenticator, const sha256_digest &client,
              span<const std::byte> signature) noexcept {
  if constexpr (pk_engine<Kind>::verifies) {
    array<std::byte, 192> text{};
    reloco::signature s{};
    if (!key) {
      return reloco::unexpected(key.error());
    }
    if (authenticator.size() > text.size() - client.size()) {
      return reloco::unexpected(error::unsupported_operation); // extensions that nobody asked for
    }
    if (signature.size() != s.size()) {
      return reloco::unexpected(error::security_violation);
    }
    s.as_span().copy_from(signature);
    text.as_span().first(authenticator.size()).copy_from(authenticator);
    text.as_span().subspan(authenticator.size(), client.size()).copy_from(client.as_span());
    verifier<Kind> v(*key);
    return v.verify(text.as_span().first(authenticator.size() + client.size()), s);
  } else {
    (void)key;
    (void)authenticator;
    (void)client;
    (void)signature;
    return reloco::unexpected(error::unsupported_operation);
  }
}
template <typename Rsa>
[[nodiscard]] RELOCO_NOINLINE result<void> check_rsa(span<const std::byte> key, span<const std::byte> authenticator,
                                                     const sha256_digest &client, span<const std::byte> signature,
                                                     Rsa &rsa) noexcept {
  if constexpr (std::is_same_v<Rsa, x509::no_rsa>) {
    (void)key;
    (void)authenticator;
    (void)client;
    (void)signature;
    (void)rsa;
    return reloco::unexpected(error::unsupported_operation);
  } else {
    const auto numbers = rsa_of(key);
    if (!numbers) {
      return reloco::unexpected(numbers.error());
    }
    const auto digest = digest_of<hash_kind::sha256>(authenticator, client);
    if (!digest) {
      return reloco::unexpected(digest.error());
    }
    return rsa.verify_digest(*numbers, rsa_padding::pkcs1, *digest, signature);
  }
}

template <typename Rsa>
[[nodiscard]] RELOCO_NOINLINE result<void>
check_signature(span<const std::byte> public_key, span<const std::byte> authenticator,
                span<const std::byte> client_json, span<const std::byte> signature, Rsa &rsa) noexcept {
  const auto client = sha256(client_json);
  if (!client) {
    return reloco::unexpected(client.error());
  }
  const auto algorithm = algorithm_of(public_key);
  const auto key = cose_key::parse(public_key);
  if (!algorithm || !key) {
    return reloco::unexpected(error::bad_message);
  }
  switch (*algorithm) {
  case -7:
    return check_ecdsa<pk_kind::ecdsa_p256>(key->p256(), digest_of<hash_kind::sha256>(authenticator, *client),
                                            signature);
  case -35:
    return check_ecdsa<pk_kind::ecdsa_p384>(key->p384(), digest_of<hash_kind::sha384>(authenticator, *client),
                                            signature);
  case -8:
    return check_ed25519<pk_kind::ed25519>(key->ed25519(), authenticator, *client, signature);
  case -257:
    return check_rsa(public_key, authenticator, *client, signature, rsa);
  default:
    return reloco::unexpected(error::unsupported_operation);
  }
}

template <typename Rsa>
[[nodiscard]] result<webauthn_login> check(span<const std::byte> client_json, span<const std::byte> authenticator,
                                           span<const std::byte> signature, span<const std::byte> public_key,
                                           const webauthn_expected &mine, Rsa &rsa) noexcept {
  RELOCO_RETURN_IF_ERROR(check_client(client_json, "webauthn.get", mine));
  const auto data = authenticator_data::parse(authenticator);
  if (!data) {
    return reloco::unexpected(data.error());
  }
  RELOCO_RETURN_IF_ERROR(data->check(mine));
  RELOCO_RETURN_IF_ERROR(check_signature(public_key, authenticator, client_json, signature, rsa));
  return webauthn_login{data->counter, data->said()};
}

/** @brief The three parts of an attestation object. */
struct RELOCO_POINTER attestation {
  span<const std::byte> data{};
  string_view format{};
  span<const std::byte> statement{};

  [[nodiscard]] RELOCO_NOINLINE result<void> read(span<const std::byte> in RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    cbor_item_reader all(in);
    auto map = all.map();
    if (!map || !all.at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    unsigned seen = 0;
    while (!map->at_end()) {
      const auto name = map->text();
      const auto value = name ? map->next() : result<cbor_item>(reloco::unexpected(name.error()));
      if (!value) {
        return reloco::unexpected(error::bad_message);
      }
      if (*name == string_view("fmt") && value->kind == cbor_kind::text) {
        format = string_view::from_bytes(value->content);
        seen += 1U;
      } else if (*name == string_view("attStmt") && value->kind == cbor_kind::map) {
        statement = value->content;
        seen += 0x10U;
      } else if (*name == string_view("authData") && value->kind == cbor_kind::bytes) {
        data = value->content;
        seen += 0x100U;
      }
    }
    return seen == 0x111U ? result<void>() : result<void>(reloco::unexpected(error::bad_message));
  }
};

} // namespace detail::webauthn

/**
 * @brief Takes a new credential: what `navigator.credentials.create()` gave. `security_violation` if it is for another
 * challenge, page or domain, or if the user was not verified, and `bad_message` if it is damaged. What it returns
 * refers to @p attestation_object.
 */
[[nodiscard]] inline result<webauthn_credential>
webauthn_register(span<const std::byte> client_data_json, span<const std::byte> attestation_object RELOCO_LIFETIMEBOUND,
                  const webauthn_expected &mine) noexcept {
  RELOCO_RETURN_IF_ERROR(detail::webauthn::check_client(client_data_json, "webauthn.create", mine));
  detail::webauthn::attestation a;
  RELOCO_RETURN_IF_ERROR(a.read(attestation_object));
  const auto data = detail::webauthn::authenticator_data::parse(a.data);
  if (!data) {
    return reloco::unexpected(data.error());
  }
  RELOCO_RETURN_IF_ERROR(data->check(mine));
  const span<const std::byte> rest = data->rest; // the model, the size of the id, the id, the key
  if (!data->has_credential() || rest.size() < 18) {
    return reloco::unexpected(error::bad_message);
  }
  const std::size_t size = std::to_integer<std::size_t>(rest[16]) << 8U | std::to_integer<std::size_t>(rest[17]);
  if (size == 0 || size > 1023 || size > rest.size() - 18U) {
    return reloco::unexpected(error::bad_message);
  }
  const auto key = detail::webauthn::first_item(rest.subspan(18U + size));
  if (!key || !detail::webauthn::algorithm_of(*key)) {
    return reloco::unexpected(error::bad_message);
  }
  webauthn_credential out;
  out.id = rest.subspan(18, size);
  out.public_key = *key;
  out.model = rest.first(16);
  out.counter = data->counter;
  out.flags = data->said();
  out.format = a.format;
  out.statement = a.statement;
  return out;
}

/**
 * @brief Checks a login: what `navigator.credentials.get()` gave, with the @p public_key that `webauthn_register`
 * found for the credential. `security_violation` if it is not good, `unsupported_operation` if the crypto library does
 * not know that kind of key.
 */
[[nodiscard]] inline result<webauthn_login> webauthn_check(span<const std::byte> client_data_json,
                                                           span<const std::byte> authenticator_data,
                                                           span<const std::byte> signature_of_it,
                                                           span<const std::byte> public_key,
                                                           const webauthn_expected &mine) noexcept {
  detail::x509::no_rsa none;
  return detail::webauthn::check(client_data_json, authenticator_data, signature_of_it, public_key, mine, none);
}
/** @brief The same, also for RSA: @p rsa is a `rsa_verifier`. */
template <typename Rsa>
[[nodiscard]] result<webauthn_login>
webauthn_check(span<const std::byte> client_data_json, span<const std::byte> authenticator_data,
               span<const std::byte> signature_of_it, span<const std::byte> public_key, const webauthn_expected &mine,
               Rsa &rsa) noexcept {
  return detail::webauthn::check(client_data_json, authenticator_data, signature_of_it, public_key, mine, rsa);
}

} // namespace reloco
