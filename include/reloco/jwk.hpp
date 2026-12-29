// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file jwk.hpp
 * @brief JSON Web Keys (RFC 7517): public keys, as identity providers publish them for those who check their tokens.
 *
 * @code
 * // what is at the "jwks_uri" of the provider, fetched over TLS and kept for a while
 * auto key = reloco::find_jwk(json, token->key_id(), room.as_span());   // result<jwk>
 * if (key->kind == reloco::jwk_kind::p256) {
 *   reloco::ecdsa_p256_verifier v(*key->point<65>());
 *   auto payload = reloco::jwt_verify(*token, v);
 * } else if (key->kind == reloco::jwk_kind::rsa) {
 *   auto payload = reloco::jwt_verify(*token, rsa, key->rsa, reloco::jwt_algorithm::rs256);     // the provider's
 * }
 * @endcode
 *
 * - Keys for encryption (`use`) and of kinds that are not here are passed over.
 * - If no key has the id, the provider may have a new one: fetch again, but not for each token that somebody makes up.
 * - Secret keys are not read, and secrets that both sides have (`oct`) are not taken either: they have no business
 * here.
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "json_stream.hpp"
#include "jwt.hpp"
#include "lifetime.hpp"
#include "rsa_key.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

enum class jwk_kind : std::uint8_t { unknown, p256, p384, ed25519, rsa };

/** @brief One public key. Refers to the room given to `find_jwk`. */
struct RELOCO_POINTER jwk {
  jwk_kind kind{jwk_kind::unknown};
  jwt_algorithm algorithm{jwt_algorithm::unknown}; ///< If it says which it is for.
  span<const std::byte> public_key{};              ///< For the verifiers of `signature.hpp`; empty for RSA.
  rsa_public_key rsa{};

  /** @brief `public_key` for a verifier: 65 bytes for P-256, 97 for P-384, 32 for Ed25519. `invalid_argument` if it has
   * another size. */
  template <std::size_t Size> [[nodiscard]] result<array<std::byte, Size>> point() const noexcept {
    if (public_key.size() != Size) {
      return reloco::unexpected(error::invalid_argument);
    }
    array<std::byte, Size> out{};
    out.as_span().copy_from(public_key);
    return out;
  }
};

namespace detail::jwt {

/** @brief What matters in a key; the numbers as they are in the JSON. */
struct RELOCO_POINTER key_facts {
  enum type : std::uint8_t { other, rsa, ec, okp };
  type kty{other};
  jwk_kind curve{jwk_kind::unknown};
  jwt_algorithm algorithm{jwt_algorithm::unknown};
  bool signs{true};
  bool named{false};
  string_view x{};
  string_view y{};
  string_view n{};
  string_view e{};

  [[nodiscard]] jwk_kind kind() const noexcept {
    const bool point = curve == jwk_kind::p256 || curve == jwk_kind::p384;
    return kty == rsa                                 ? jwk_kind::rsa
           : kty == ec && point                       ? curve
           : kty == okp && curve == jwk_kind::ed25519 ? curve
                                                      : jwk_kind::unknown;
  }
  void take(const data_event &name, const data_event &value, string_view key_id) noexcept {
    if (is_text(name, "kty")) {
      kty = is_text(value, "RSA") ? rsa : is_text(value, "EC") ? ec : is_text(value, "OKP") ? okp : other;
    } else if (is_text(name, "crv")) {
      curve = is_text(value, "P-256")     ? jwk_kind::p256
              : is_text(value, "P-384")   ? jwk_kind::p384
              : is_text(value, "Ed25519") ? jwk_kind::ed25519
                                          : jwk_kind::unknown;
    } else if (is_text(name, "use")) {
      signs = is_text(value, "sig");
    } else if (is_text(name, "kid")) {
      named = is_text(value, key_id);
    } else if (is_text(name, "alg")) {
      algorithm = value.kind == data_kind::text ? algorithm_of(value.text()) : jwt_algorithm::unknown;
    } else if (value.kind == data_kind::text) { // an escape in one of these is no digit, and refused later
      if (is_text(name, "x")) {
        x = value.text();
      } else if (is_text(name, "y")) {
        y = value.text();
      } else if (is_text(name, "n")) {
        n = value.text();
      } else if (is_text(name, "e")) {
        e = value.text();
      }
    }
  }
};

/** @brief The key that was looked for, and how many there were. */
struct RELOCO_POINTER key_search {
  explicit key_search(string_view id RELOCO_LIFETIMEBOUND) noexcept : key_id(id) {}
  RELOCO_NOINLINE void look(const key_facts &k) noexcept {
    if (k.kind() != jwk_kind::unknown && k.signs && (key_id.empty() || k.named)) {
      found = k;
      ++matches;
    }
  }
  /** @brief Reads a set of keys, or one key into @p alone. */
  [[nodiscard]] RELOCO_NOINLINE result<void> read(string_view json RELOCO_LIFETIME_CAPTURE_BY(alone),
                                                  key_facts &alone) noexcept {
    member_reader all(json);
    for (;;) {
      const auto more = all.next();
      if (!more) {
        return reloco::unexpected(more.error());
      }
      if (!*more) {
        return {};
      }
      if (all.value.kind == data_kind::begin_array && is_text(all.name, "keys")) {
        RELOCO_RETURN_IF_ERROR(read_all(all.reader));
      } else {
        alone.take(all.name, all.value, key_id);
      }
    }
  }
  /** @brief Reads the objects in the array that has just begun. */
  [[nodiscard]] RELOCO_NOINLINE result<void> read_all(json_reader &r) noexcept {
    const std::size_t depth = r.depth();
    for (;;) {
      const auto e = r.next();
      if (!e || (e->kind != data_kind::begin_object && e->kind != data_kind::end_array)) {
        return reloco::unexpected(error::bad_message);
      }
      if (e->kind == data_kind::end_array) {
        return {};
      }
      key_facts one;
      while (r.depth() > depth) {
        RELOCO_RETURN_IF_ERROR(read_member(r, one, depth + 1));
      }
      look(one);
    }
  }
  /** @brief Reads the next member of an object at @p depth, or its end. */
  [[nodiscard]] RELOCO_NOINLINE result<void> read_member(json_reader &r, key_facts &one, std::size_t depth) noexcept {
    const auto name = r.next();
    if (!name || name->kind == data_kind::end_object) {
      return name ? result<void>() : reloco::unexpected(error::bad_message);
    }
    const auto value = r.next();
    if (!value) {
      return reloco::unexpected(error::bad_message);
    }
    one.take(*name, *value, key_id);
    return leave(r, depth);
  }
  string_view key_id;
  key_facts found{};
  std::size_t matches{0};
};

/** @brief Decodes a number of @p size bytes, or of any if that is 0. */
[[nodiscard]] inline result<span<const std::byte>> number(string_view text, std::size_t size,
                                                          text_room &room) noexcept {
  const auto out = room.decode(text);
  if (!out) {
    return reloco::unexpected(out.error());
  }
  if (out->empty() || (size != 0 && out->size() != size)) {
    return reloco::unexpected(error::bad_message);
  }
  return out->as_bytes();
}
[[nodiscard]] inline result<jwk> make_key(const key_facts &k, span<char> memory RELOCO_LIFETIMEBOUND) noexcept {
  jwk out;
  out.kind = k.kind();
  out.algorithm = k.algorithm;
  text_room room(memory);
  if (out.kind == jwk_kind::rsa) {
    const auto n = number(k.n, 0, room);
    const auto e = number(k.e, 0, room);
    if (!n || !e) {
      return reloco::unexpected(n ? e.error() : n.error());
    }
    out.rsa.modulus = *n;
    out.rsa.exponent = *e;
    return out;
  }
  if (out.kind == jwk_kind::ed25519) {
    const auto x = number(k.x, 32, room);
    if (!x) {
      return reloco::unexpected(x.error());
    }
    out.public_key = *x;
    return out;
  }
  const std::size_t size = out.kind == jwk_kind::p384 ? 48 : 32;
  if (memory.empty()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  memory[0] = '\x04'; // both coordinates follow, as the verifiers have it
  (void)room.take(1);
  const auto x = number(k.x, size, room);
  const auto y = number(k.y, size, room);
  if (!x || !y) {
    return reloco::unexpected(x ? y.error() : x.error());
  }
  out.public_key = memory.first(1 + 2 * size).as_bytes();
  return out;
}

} // namespace detail::jwt

/**
 * @brief The key with the id @p key_id in @p json, which is a set of keys, or one key. If the token has no id, give an
 * empty one: that finds a key only if there is just one that can be used.
 *
 * `not_found` if there is none, or several, `bad_message` if the JSON or that key is damaged, and `capacity_exceeded`
 * if @p room is too small: 97 bytes are enough for all but RSA, which needs as much as the key has, and 3 more.
 */
[[nodiscard]] inline result<jwk> find_jwk(string_view json, string_view key_id,
                                          span<char> room RELOCO_LIFETIMEBOUND) noexcept {
  detail::jwt::key_search search(key_id);
  detail::jwt::key_facts alone;
  RELOCO_RETURN_IF_ERROR(search.read(json, alone));
  search.look(alone);
  if (search.matches != 1) {
    return reloco::unexpected(error::not_found);
  }
  return detail::jwt::make_key(search.found, room);
}

} // namespace reloco
