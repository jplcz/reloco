// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cose.hpp
 * @brief COSE (RFC 9052): signed, authenticated and encrypted messages in CBOR, by the crypto library of your choice.
 *
 * @code
 * reloco::array<std::byte, 256> out{};
 * reloco::array<std::byte, 256> work{};
 * reloco::ed25519_signer me(secret);
 * auto sent = reloco::cose_sign1(me, payload, out.as_span(), work.as_span());   // result<span<const std::byte>>
 *
 * auto m = reloco::cose_message::parse(received);                 // result; nothing in it is checked yet
 * reloco::ed25519_verifier them(*key_named(m->key_id()));
 * auto payload = reloco::cose_verify1(*m, them, work.as_span());  // security_violation: they did not sign this
 * @endcode
 *
 * | Message | Make | Check | With |
 * |---|---|---|---|
 * | `COSE_Sign1` | `cose_sign1` | `cose_verify1` | Ed25519 (`EdDSA`), ECDSA (`ES256`, `ES384`): `signature.hpp` |
 * | `COSE_Mac0` | `cose_mac0` | `cose_verify_mac0` | HMAC with SHA-256, whole or 64 bits of it: `digest.hpp` |
 * | `COSE_Encrypt0` | `cose_encrypt0` | `cose_decrypt0` | AES-GCM, ChaCha20-Poly1305: `aead.hpp` |
 *
 * - One key for one message each: messages with several signers or recipients are `unsupported_operation`.
 * - The key decides the algorithm, never the message: if that names another, it is a `security_violation`.
 * - `work` is for what is signed as a whole: `cose_work_size(...)` bytes. ECDSA and HMAC do not need it.
 * - `cose_options::aad` is data that both sides know and that is not sent, but has to be the same.
 * - A payload may also travel on its own (`detached`); `cose_verify1` then needs it.
 * - `kid` says which key it might be, `cose_key` is how keys are sent. Neither proves whose key it is.
 * - Old messages are as good as new ones to all this: put a number or a time into the payload (`cwt.hpp`).
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does the cryptography. It is NOT meant for security:
 * nobody reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead
 * of that fallback (see `digest.hpp`).
 */

#include "aead.hpp"
#include "cbor_item.hpp"
#include "constant_time.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "signature.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief The numbers that IANA gave them. */
enum class cose_algorithm : std::int64_t {
  none = 0, ///< The message names none, or not where it is protected.
  a128gcm = 1,
  a256gcm = 3,
  hmac_256_64 = 4, ///< Only the first 8 bytes of it.
  hmac_256 = 5,
  chacha20 = 24, ///< With Poly1305.
  es256 = -7,
  es384 = -35,
  eddsa = -8,
};

/** @brief The tag of the message. */
enum class cose_kind : std::uint8_t { encrypt0 = 16, mac0 = 17, sign1 = 18 };

/** @brief What a key type of reloco is in COSE: `value`, and `hasher` for signatures of a digest, otherwise `void`. */
template <typename Key> struct cose_algorithm_of;
template <> struct cose_algorithm_of<ed25519_signer> {
  static constexpr cose_algorithm value = cose_algorithm::eddsa;
  using hasher = void;
};
template <> struct cose_algorithm_of<ed25519_verifier> : cose_algorithm_of<ed25519_signer> {};
template <> struct cose_algorithm_of<ecdsa_p256_signer> {
  static constexpr cose_algorithm value = cose_algorithm::es256;
  using hasher = sha256_hasher;
};
template <> struct cose_algorithm_of<ecdsa_p256_verifier> : cose_algorithm_of<ecdsa_p256_signer> {};
template <> struct cose_algorithm_of<ecdsa_p384_signer> {
  static constexpr cose_algorithm value = cose_algorithm::es384;
  using hasher = sha384_hasher;
};
template <> struct cose_algorithm_of<ecdsa_p384_verifier> : cose_algorithm_of<ecdsa_p384_signer> {};
template <> struct cose_algorithm_of<aes_128_gcm> {
  static constexpr cose_algorithm value = cose_algorithm::a128gcm;
};
template <> struct cose_algorithm_of<aes_256_gcm> {
  static constexpr cose_algorithm value = cose_algorithm::a256gcm;
};
template <> struct cose_algorithm_of<chacha20_poly1305> {
  static constexpr cose_algorithm value = cose_algorithm::chacha20;
};

/** @brief What goes with a message; all of it may stay as it is. */
struct RELOCO_POINTER cose_options {
  span<const std::byte> key_id{}; ///< Tells the receiver which key to try; not protected.
  span<const std::byte> aad{};    ///< Not sent; the receiver has to give the same.
  std::int32_t content_type{-1};  ///< A number of CoAP's content formats, protected; -1 for none.
  bool detached{false};           ///< The payload is not in the message.
  bool cwt{false};                ///< With the tag of a token (`cwt.hpp`) in front.
};

/** @brief A message taken apart; see `cose.hpp`. Refers to the bytes that it was read from. */
class RELOCO_POINTER cose_message {
public:
  /** @brief Reads @p bytes, which are one message with its tag. `bad_message` if it is none, `unsupported_operation` if
   * it is one of a kind that is not here. */
  [[nodiscard]] static result<cose_message> parse(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
    return parse(bytes, nullopt);
  }
  /** @brief As above; if there is no tag, it is a @p kind. With another tag, it is `bad_message`. */
  [[nodiscard]] static result<cose_message> parse(span<const std::byte> bytes RELOCO_LIFETIMEBOUND,
                                                  optional<cose_kind> kind) noexcept {
    result<cose_message> out{cose_message()};
    if (auto ok = out->fill(bytes, kind); !ok) {
      out = reloco::unexpected(ok.error());
    }
    return out;
  }

  [[nodiscard]] cose_kind kind() const noexcept { return kind_; }
  /** @brief As the protected header has it. */
  [[nodiscard]] cose_algorithm algorithm() const noexcept { return algorithm_; }
  /** @brief Empty if there is none. Anybody may have changed it, which is no harm: it only says which key to try. */
  [[nodiscard]] span<const std::byte> key_id() const noexcept { return key_id_; }
  /** @brief The nonce of an encrypted message. */
  [[nodiscard]] span<const std::byte> iv() const noexcept { return iv_; }
  /** @brief -1 if there is none, or it is a text. */
  [[nodiscard]] std::int32_t content_type() const noexcept { return content_type_; }
  /** @brief The payload is not in it. */
  [[nodiscard]] bool is_detached() const noexcept { return detached_; }
  /** @brief It has the tag of a token in front (`cwt.hpp`). */
  [[nodiscard]] bool is_cwt() const noexcept { return cwt_; }
  /** @brief Its sender demands that the receiver knows a header which this file does not: it cannot be checked then. */
  [[nodiscard]] bool has_unknown_critical() const noexcept { return unknown_critical_; }
  /** @brief The payload **before anybody checked it**, or what is encrypted. Use what `cose_verify1` gives. */
  [[nodiscard]] span<const std::byte> unchecked_payload() const noexcept { return payload_; }
  /** @brief The signature, or the tag of HMAC. */
  [[nodiscard]] span<const std::byte> signature() const noexcept { return signature_; }
  /** @brief The headers as they are in the message, for `cbor_find`; the protected ones are what is signed. */
  [[nodiscard]] span<const std::byte> protected_header() const noexcept { return protected_; }
  [[nodiscard]] span<const std::byte> unprotected_header() const noexcept { return unprotected_; }

  static constexpr std::uint64_t cwt_tag = 61;

private:
  [[nodiscard]] RELOCO_NOINLINE result<void> fill(span<const std::byte> bytes RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                                  optional<cose_kind> kind) noexcept {
    cbor_item_reader all(bytes);
    if (all.next_is(cbor_kind::tag)) {
      auto tag = all.tag();
      if (tag && *tag == cwt_tag) {
        cwt_ = true;
        tag = all.tag();
      }
      if (!tag) {
        return reloco::unexpected(error::bad_message);
      }
      if (*tag < 16 || *tag > 18) {
        return reloco::unexpected(error::unsupported_operation);
      }
      kind_ = static_cast<cose_kind>(*tag);
      if (kind && *kind != kind_) {
        return reloco::unexpected(error::bad_message);
      }
    } else if (kind) {
      kind_ = *kind;
    } else {
      return reloco::unexpected(error::bad_message);
    }
    auto body = all.array();
    if (!body) {
      return reloco::unexpected(body.error());
    }
    if (!all.at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    if (auto ok = read_headers(*body); !ok) {
      return ok;
    }
    return read_body(*body);
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> read_headers(cbor_item_reader &body) noexcept {
    const auto wrapped = body.bytes();
    if (!wrapped) {
      return reloco::unexpected(wrapped.error());
    }
    protected_ = *wrapped;
    span<const std::byte> inner;
    if (!protected_.empty()) {
      cbor_item_reader r(protected_);
      const auto map = r.map();
      if (!map || !r.at_end()) {
        return reloco::unexpected(map ? error::bad_message : map.error());
      }
      inner = map->rest();
    }
    const auto outer = body.map();
    if (!outer) {
      return reloco::unexpected(outer.error());
    }
    unprotected_ = outer->rest();
    if (!labels_are_unique(inner, {}) || !labels_are_unique(unprotected_, inner)) {
      return reloco::unexpected(error::bad_message);
    }
    if (auto ok = read_header(inner, true); !ok) {
      return ok;
    }
    return read_header(unprotected_, false);
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> read_body(cbor_item_reader &body) noexcept {
    detached_ = body.next_is_null();
    if (detached_) {
      (void)body.next();
    } else {
      const auto p = body.bytes();
      if (!p) {
        return reloco::unexpected(p.error());
      }
      payload_ = *p;
    }
    if (kind_ != cose_kind::encrypt0) {
      const auto s = body.bytes();
      if (!s) {
        return reloco::unexpected(s.error());
      }
      signature_ = *s;
    }
    return body.finish();
  }

  [[nodiscard]] static bool is_label(const cbor_item &i) noexcept {
    return i.kind == cbor_kind::text || i.as_integer().has_value();
  }
  [[nodiscard]] static bool same_label(const cbor_item &a, const cbor_item &b) noexcept {
    return a.kind == b.kind && a.value == b.value && (a.kind != cbor_kind::text || a.content.starts_with(b.content));
  }
  /** Whether the keys are labels, and @p label is one of the first @p before of them. */
  [[nodiscard]] RELOCO_NOINLINE static bool has_label(span<const std::byte> map, const cbor_item &label,
                                                      std::size_t before) noexcept {
    cbor_item_reader r(map);
    for (std::size_t i = 0; i < before && !r.at_end(); ++i) {
      const auto p = r.pair();
      if (!p || same_label(p->key, label)) {
        return true;
      }
    }
    return false;
  }
  /** Whether the keys of @p map are labels, each there once, and not in @p other. */
  [[nodiscard]] RELOCO_NOINLINE static bool labels_are_unique(span<const std::byte> map,
                                                              span<const std::byte> other) noexcept {
    cbor_item_reader r(map);
    for (std::size_t i = 0; !r.at_end(); ++i) {
      const auto p = r.pair();
      if (!p || !is_label(p->key) || has_label(map, p->key, i) || has_label(other, p->key, other.size())) {
        return false;
      }
    }
    return true;
  }

  [[nodiscard]] RELOCO_NOINLINE result<void> read_header(span<const std::byte> map RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                                         bool is_protected) noexcept {
    cbor_item_reader r(map);
    while (!r.at_end()) {
      const auto p = r.pair();
      if (!p) {
        return reloco::unexpected(error::bad_message);
      }
      const auto number = p->key.as_integer(); // or it is a text, and unknown
      if (number && !read_field(*number, p->value, map, is_protected)) {
        return reloco::unexpected(error::bad_message);
      }
    }
    return {};
  }
  [[nodiscard]] RELOCO_NOINLINE bool read_field(std::int64_t label, const cbor_item &value, span<const std::byte> map,
                                                bool is_protected) noexcept {
    const auto v = value.as_integer();
    switch (label) {
    case 1: // alg: what is not protected does not count
      if (v && is_protected) {
        algorithm_ = *v == -9    ? cose_algorithm::es256
                     : *v == -51 ? cose_algorithm::es384 // the names that also fix the curve (RFC 9864)
                     : *v == -19 ? cose_algorithm::eddsa
                                 : static_cast<cose_algorithm>(*v);
      }
      return v.has_value() || value.kind == cbor_kind::text;
    case 2: // crit
      return is_protected && value.kind == cbor_kind::array && value.value != 0 && read_critical(value.content, map);
    case 3: // content type
      content_type_ = v && *v >= 0 && *v <= 0xFFFF ? static_cast<std::int32_t>(*v) : -1;
      return value.kind == cbor_kind::text || (v.has_value() && *v >= 0);
    case 4: // kid
      key_id_ = value.content;
      return value.kind == cbor_kind::bytes;
    case 5: // IV
      iv_ = value.content;
      return value.kind == cbor_kind::bytes;
    default:
      return true;
    }
  }
  [[nodiscard]] RELOCO_NOINLINE bool read_critical(span<const std::byte> labels, span<const std::byte> map) noexcept {
    cbor_item_reader r(labels);
    while (!r.at_end()) {
      const auto l = r.next();
      if (!l || !is_label(*l) || !has_label(map, *l, map.size())) {
        return false;
      }
      const auto n = l->as_integer();
      unknown_critical_ = unknown_critical_ || !n || *n < 1 || *n > 5;
    }
    return true;
  }

  cose_kind kind_{cose_kind::sign1};
  cose_algorithm algorithm_{cose_algorithm::none};
  span<const std::byte> protected_{};
  span<const std::byte> unprotected_{};
  span<const std::byte> payload_{};
  span<const std::byte> signature_{};
  span<const std::byte> key_id_{};
  span<const std::byte> iv_{};
  std::int32_t content_type_{-1};
  bool detached_{false};
  bool cwt_{false};
  bool unknown_critical_{false};
};

/** @brief How much `work` a message needs: with a payload of @p payload bytes (0 for `COSE_Encrypt0`), @p aad bytes of
 * `cose_options::aad`, and a protected header of @p header bytes, which has no more than 16 if reloco made it. */
[[nodiscard]] constexpr std::size_t cose_work_size(std::size_t payload, std::size_t aad = 0,
                                                   std::size_t header = 16) noexcept {
  return payload + aad + header + 40;
}
/** @brief How much longer than its payload a message with a key id of @p key_id bytes is at most. */
[[nodiscard]] constexpr std::size_t cose_overhead(std::size_t key_id = 0) noexcept { return key_id + 160; }

namespace detail::cose {

/** @brief What is signed: a list of the kind of message, its protected header, the aad, and the payload. */
struct RELOCO_POINTER signed_part {
  string_view context;
  span<const std::byte> header;
  span<const std::byte> aad;
  span<const std::byte> payload;
  bool has_payload{true};

  /** Calls put with each piece of it. */
  template <typename Put> void each(Put &&put) const noexcept {
    const cbor_head list(cbor_kind::array, has_payload ? 4 : 3);
    put(list.as_span());
    one(put, cbor_kind::text, context.as_bytes());
    one(put, cbor_kind::bytes, header);
    one(put, cbor_kind::bytes, aad);
    if (has_payload) {
      one(put, cbor_kind::bytes, payload);
    }
  }
  /** All of it in a row, in work. */
  [[nodiscard]] RELOCO_NOINLINE result<span<const std::byte>>
  in(span<std::byte> work RELOCO_LIFETIMEBOUND) const noexcept {
    cbor_item_writer w(work);
    each([&w](span<const std::byte> piece) noexcept { w.raw(piece); });
    return w.finish();
  }
  template <typename Hasher> void hash(Hasher &h) const noexcept {
    each([&h](span<const std::byte> piece) noexcept { h.update(piece); });
  }

private:
  template <typename Put> static void one(Put &put, cbor_kind kind, span<const std::byte> bytes) noexcept {
    const cbor_head h(kind, bytes.size());
    put(h.as_span());
    put(bytes);
  }
};

/** @brief The message up to its payload; gives its protected header. */
[[nodiscard]] RELOCO_NOINLINE inline span<const std::byte>
start(cbor_item_writer &w, span<std::byte> out RELOCO_LIFETIMEBOUND, cose_kind kind, cose_algorithm algorithm,
      const cose_options &options, span<const std::byte> iv) noexcept {
  if (options.cwt) {
    w.tag(cose_message::cwt_tag);
  }
  w.tag(static_cast<std::uint64_t>(kind)).array(kind == cose_kind::encrypt0 ? 3 : 4);
  const bool typed = options.content_type >= 0;
  const std::size_t from = w.size();
  w.map(typed ? 2 : 1).integer(1).integer(static_cast<std::int64_t>(algorithm));
  if (typed) {
    w.integer(3).integer(options.content_type);
  }
  const std::size_t size = w.size() - from;
  w.wrap(from);
  w.map((options.key_id.empty() ? 0U : 1U) + (iv.empty() ? 0U : 1U));
  if (!options.key_id.empty()) {
    w.integer(4).bytes(options.key_id);
  }
  if (!iv.empty()) {
    w.integer(5).bytes(iv);
  }
  // It is less than 24 bytes, so one byte says how long it is.
  return w.finish() ? span<const std::byte>(out.subspan(from + 1, size)) : span<const std::byte>();
}

/** @brief The payload to check with: that of the message, or the one that came on its own. */
[[nodiscard]] inline result<span<const std::byte>>
payload_of(const cose_message &m, cose_kind kind, cose_algorithm algorithm,
           span<const std::byte> detached RELOCO_LIFETIMEBOUND) noexcept {
  if (m.kind() != kind || (!m.is_detached() && !detached.empty())) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (m.algorithm() != algorithm) {
    return reloco::unexpected(error::security_violation);
  }
  if (m.has_unknown_critical()) {
    return reloco::unexpected(error::unsupported_operation);
  }
  return m.is_detached() ? detached : m.unchecked_payload();
}

template <typename Signer>
[[nodiscard]] RELOCO_NOINLINE result<typename Signer::signature_type> sign(Signer &key, const signed_part &part,
                                                                           span<std::byte> work) noexcept {
  using hasher = typename cose_algorithm_of<Signer>::hasher;
  if constexpr (std::is_void_v<hasher>) {
    const auto all = part.in(work);
    if (!all) {
      return reloco::unexpected(all.error());
    }
    return key.sign(*all);
  } else {
    (void)work;
    hasher h;
    part.hash(h);
    const auto digest = h.finish();
    if (!digest) {
      return reloco::unexpected(digest.error());
    }
    return key.sign_digest(*digest);
  }
}
template <typename Verifier>
[[nodiscard]] RELOCO_NOINLINE result<void> verify(Verifier &key, const signed_part &part, span<std::byte> work,
                                                  const typename Verifier::signature_type &signature) noexcept {
  using hasher = typename cose_algorithm_of<Verifier>::hasher;
  if constexpr (std::is_void_v<hasher>) {
    const auto all = part.in(work);
    if (!all) {
      return reloco::unexpected(all.error());
    }
    return key.verify(*all, signature);
  } else {
    (void)work;
    hasher h;
    part.hash(h);
    const auto digest = h.finish();
    if (!digest) {
      return reloco::unexpected(digest.error());
    }
    return key.verify_digest(*digest, signature);
  }
}
[[nodiscard]] RELOCO_NOINLINE inline result<sha256_digest> mac(span<const std::byte> key,
                                                               const signed_part &part) noexcept {
  hmac_sha256_hasher h(key);
  part.hash(h);
  return h.finish();
}
[[nodiscard]] constexpr std::size_t mac_size(cose_algorithm a) noexcept {
  return a == cose_algorithm::hmac_256 ? 32 : a == cose_algorithm::hmac_256_64 ? 8 : 0;
}

} // namespace detail::cose

/** @brief Signs @p payload and writes the message to @p out, which has to be elsewhere: at most `cose_overhead` longer.
 * `capacity_exceeded` if there is no room there or in @p work. */
template <typename Signer>
[[nodiscard]] result<span<const std::byte>>
cose_sign1(Signer &key, span<const std::byte> payload, span<std::byte> out RELOCO_LIFETIMEBOUND,
           span<std::byte> work = {}, const cose_options &options = {}) noexcept {
  constexpr cose_algorithm algorithm = cose_algorithm_of<Signer>::value;
  cbor_item_writer w(out);
  detail::cose::signed_part part;
  part.context = "Signature1";
  part.header = detail::cose::start(w, out, cose_kind::sign1, algorithm, options, {});
  part.aad = options.aad;
  part.payload = payload;
  if (options.detached) {
    w.null();
  } else {
    w.bytes(payload);
  }
  if (auto ok = w.finish(); !ok) {
    return ok;
  }
  const auto s = detail::cose::sign(key, part, work);
  if (!s) {
    return reloco::unexpected(s.error());
  }
  return w.bytes(s->as_span()).finish();
}

/**
 * @brief The payload of @p m, if the owner of @p key signed it; or @p detached, if it came on its own.
 *
 * `security_violation` if not, `unsupported_operation` if it cannot be told, `invalid_argument` if @p m is another kind
 * of message, or has a payload although there is a @p detached.
 */
template <typename Verifier>
[[nodiscard]] result<span<const std::byte>>
cose_verify1(const cose_message &m, Verifier &key, span<std::byte> work = {}, span<const std::byte> aad = {},
             span<const std::byte> detached RELOCO_LIFETIMEBOUND = {}) noexcept {
  const auto payload = detail::cose::payload_of(m, cose_kind::sign1, cose_algorithm_of<Verifier>::value, detached);
  if (!payload) {
    return payload;
  }
  typename Verifier::signature_type s{};
  if (m.signature().size() != s.size()) {
    return reloco::unexpected(error::security_violation);
  }
  s.as_span().copy_from(m.signature());
  detail::cose::signed_part part;
  part.context = "Signature1";
  part.header = m.protected_header();
  part.aad = aad;
  part.payload = *payload;
  if (auto ok = detail::cose::verify(key, part, work, s); !ok) {
    return reloco::unexpected(ok.error());
  }
  return payload;
}

/** @brief Writes @p payload to @p out with an HMAC by @p key, which both sides have: at best 32 random bytes. */
[[nodiscard]] inline result<span<const std::byte>>
cose_mac0(span<const std::byte> key, span<const std::byte> payload, span<std::byte> out RELOCO_LIFETIMEBOUND,
          const cose_options &options = {}, cose_algorithm algorithm = cose_algorithm::hmac_256) noexcept {
  const std::size_t size = detail::cose::mac_size(algorithm);
  if (size == 0 || key.empty()) {
    return reloco::unexpected(error::invalid_argument);
  }
  cbor_item_writer w(out);
  detail::cose::signed_part part;
  part.context = "MAC0";
  part.header = detail::cose::start(w, out, cose_kind::mac0, algorithm, options, {});
  part.aad = options.aad;
  part.payload = payload;
  if (options.detached) {
    w.null();
  } else {
    w.bytes(payload);
  }
  if (auto ok = w.finish(); !ok) {
    return ok;
  }
  const auto tag = detail::cose::mac(key, part);
  if (!tag) {
    return reloco::unexpected(tag.error());
  }
  return w.bytes(tag->as_span().first(size)).finish();
}

/** @brief As `cose_verify1`, for a message of `cose_mac0` with the same @p key and @p algorithm. */
[[nodiscard]] inline result<span<const std::byte>>
cose_verify_mac0(const cose_message &m, span<const std::byte> key, span<const std::byte> aad = {},
                 span<const std::byte> detached RELOCO_LIFETIMEBOUND = {},
                 cose_algorithm algorithm = cose_algorithm::hmac_256) noexcept {
  const std::size_t size = detail::cose::mac_size(algorithm);
  if (size == 0 || key.empty()) {
    return reloco::unexpected(error::invalid_argument);
  }
  const auto payload = detail::cose::payload_of(m, cose_kind::mac0, algorithm, detached);
  if (!payload) {
    return payload;
  }
  detail::cose::signed_part part;
  part.context = "MAC0";
  part.header = m.protected_header();
  part.aad = aad;
  part.payload = *payload;
  const auto tag = detail::cose::mac(key, part);
  if (!tag) {
    return reloco::unexpected(tag.error());
  }
  if (m.signature().size() != size || !ct_eq(m.signature(), tag->as_span().first(size)).declassify()) {
    return reloco::unexpected(error::security_violation);
  }
  return payload;
}

/** @brief Encrypts @p payload into a message in @p out. **Never use @p nonce twice with one key**: see `aead.hpp`. */
template <typename Cipher>
[[nodiscard]] result<span<const std::byte>>
cose_encrypt0(Cipher &key, const aead_nonce &nonce, span<const std::byte> payload,
              span<std::byte> out RELOCO_LIFETIMEBOUND, span<std::byte> work,
              const cose_options &options = {}) noexcept {
  if (options.detached) {
    return reloco::unexpected(error::unsupported_operation);
  }
  cbor_item_writer w(out);
  detail::cose::signed_part part;
  part.context = "Encrypt0";
  part.header =
      detail::cose::start(w, out, cose_kind::encrypt0, cose_algorithm_of<Cipher>::value, options, nonce.as_span());
  part.aad = options.aad;
  part.has_payload = false;
  const std::size_t from = w.head(cbor_kind::bytes, payload.size() + Cipher::tag_size).size();
  (void)w.take(payload.size() + Cipher::tag_size);
  if (auto ok = w.finish(); !ok) {
    return ok;
  }
  const auto header = part.in(work);
  if (!header) {
    return reloco::unexpected(header.error());
  }
  const span<std::byte> text = out.subspan(from, payload.size());
  text.copy_from(payload);
  const auto tag = key.seal(nonce, text, *header);
  if (!tag) {
    secure_wipe(text);
    return reloco::unexpected(tag.error());
  }
  out.subspan(from + payload.size(), Cipher::tag_size).copy_from(tag->as_span());
  return w.finish();
}

/** @brief Decrypts @p m into @p out, which needs `m.unchecked_payload().size()` bytes, less 16, and gives what it was.
 * `security_violation` if the key is another one, or anything was changed. */
template <typename Cipher>
[[nodiscard]] result<span<std::byte>> cose_decrypt0(const cose_message &m, Cipher &key,
                                                    span<std::byte> out RELOCO_LIFETIMEBOUND, span<std::byte> work,
                                                    span<const std::byte> aad = {}) noexcept {
  const auto all = detail::cose::payload_of(m, cose_kind::encrypt0, cose_algorithm_of<Cipher>::value, {});
  if (!all) {
    return reloco::unexpected(all.error());
  }
  aead_nonce nonce{};
  aead_tag tag{};
  if (m.is_detached() || all->size() < tag.size() || m.iv().size() != nonce.size()) {
    return reloco::unexpected(error::bad_message);
  }
  const std::size_t size = all->size() - tag.size();
  if (out.size() < size) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  nonce.as_span().copy_from(m.iv());
  tag.as_span().copy_from(all->subspan(size));
  detail::cose::signed_part part;
  part.context = "Encrypt0";
  part.header = m.protected_header();
  part.aad = aad;
  part.has_payload = false;
  const auto header = part.in(work);
  if (!header) {
    return reloco::unexpected(header.error());
  }
  const span<std::byte> text = out.first(size);
  text.copy_from(all->first(size));
  if (auto ok = key.open(nonce, text, *header, tag); !ok) {
    return reloco::unexpected(ok.error());
  }
  return text;
}

/** @brief A public key as COSE sends it (`COSE_Key`): Ed25519, P-256 or P-384. */
class RELOCO_POINTER cose_key {
public:
  /** @brief `bad_message` if @p bytes are none; another kind of key can be read, but gives none of them. */
  [[nodiscard]] static result<cose_key> parse(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
    result<cose_key> out{cose_key()};
    if (auto ok = out->fill(bytes); !ok) {
      out = reloco::unexpected(ok.error());
    }
    return out;
  }

  [[nodiscard]] span<const std::byte> key_id() const noexcept { return key_id_; }
  /** @brief `unsupported_operation` if it is another kind of key, `bad_message` if it is wrong. */
  [[nodiscard]] result<ed25519_public_key> ed25519() const noexcept {
    ed25519_public_key out{};
    if (type_ != 1 || curve_ != 6) {
      return reloco::unexpected(error::unsupported_operation);
    }
    if (x_.size() != out.size()) {
      return reloco::unexpected(error::bad_message);
    }
    out.as_span().copy_from(x_);
    return out;
  }
  /** @brief As `ed25519`. A point that has only the sign of y is `bad_message`. */
  [[nodiscard]] result<ecdsa_p256_public_key> p256() const noexcept { return point<32>(1); }
  [[nodiscard]] result<ecdsa_p384_public_key> p384() const noexcept { return point<48>(2); }

private:
  template <std::size_t Half>
  [[nodiscard]] result<array<std::byte, 1 + 2 * Half>> point(std::int64_t curve) const noexcept {
    if (type_ != 2 || curve_ != curve) {
      return reloco::unexpected(error::unsupported_operation);
    }
    if (x_.size() != Half || y_.size() != Half) {
      return reloco::unexpected(error::bad_message);
    }
    array<std::byte, 1 + 2 * Half> out{};
    out[0] = std::byte{4};
    out.as_span().subspan(1, Half).copy_from(x_);
    out.as_span().subspan(1 + Half, Half).copy_from(y_);
    return out;
  }
  [[nodiscard]] RELOCO_NOINLINE result<void>
  fill(span<const std::byte> bytes RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    cbor_item_reader all(bytes);
    auto map = all.map();
    if (!map || !all.at_end()) {
      return reloco::unexpected(map ? error::bad_message : map.error());
    }
    while (!map->at_end()) {
      const auto p = map->pair();
      if (!p) {
        return reloco::unexpected(error::bad_message);
      }
      const cbor_item &value = p->value;
      const auto n = p->key.as_integer();
      const std::int64_t v = value.as_integer().value_or(0);
      const bool is_bytes = value.kind == cbor_kind::bytes;
      if (!n) {
        continue;
      }
      if (*n == 1) {
        type_ = v;
      } else if (*n == 2 && is_bytes) {
        key_id_ = value.content;
      } else if (*n == -1) {
        curve_ = v;
      } else if (*n == -2 && is_bytes) {
        x_ = value.content;
      } else if (*n == -3 && is_bytes) {
        y_ = value.content;
      }
    }
    return {};
  }

  std::int64_t type_{0};
  std::int64_t curve_{0};
  span<const std::byte> key_id_{};
  span<const std::byte> x_{};
  span<const std::byte> y_{};
};

/** @brief Writes @p key to @p out as a `COSE_Key`, with @p key_id unless that is empty. */
[[nodiscard]] inline result<span<const std::byte>> write_cose_key(const ed25519_public_key &key,
                                                                  span<std::byte> out RELOCO_LIFETIMEBOUND,
                                                                  span<const std::byte> key_id = {}) noexcept {
  cbor_item_writer w(out);
  w.map(key_id.empty() ? 3 : 4).integer(1).integer(1);
  if (!key_id.empty()) {
    w.integer(2).bytes(key_id);
  }
  return w.integer(-1).integer(6).integer(-2).bytes(key.as_span()).finish();
}
namespace detail::cose {
[[nodiscard]] inline result<span<const std::byte>> write_point(std::int64_t curve, span<const std::byte> key,
                                                               span<std::byte> out RELOCO_LIFETIMEBOUND,
                                                               span<const std::byte> key_id) noexcept {
  cbor_item_writer w(out);
  w.map(key_id.empty() ? 4 : 5).integer(1).integer(2);
  if (!key_id.empty()) {
    w.integer(2).bytes(key_id);
  }
  const std::size_t half = key.size() / 2;
  return w.integer(-1)
      .integer(curve)
      .integer(-2)
      .bytes(key.subspan(1, half))
      .integer(-3)
      .bytes(key.last(half))
      .finish();
}
} // namespace detail::cose
[[nodiscard]] inline result<span<const std::byte>> write_cose_key(const ecdsa_p256_public_key &key,
                                                                  span<std::byte> out RELOCO_LIFETIMEBOUND,
                                                                  span<const std::byte> key_id = {}) noexcept {
  return detail::cose::write_point(1, key.as_span(), out, key_id);
}
[[nodiscard]] inline result<span<const std::byte>> write_cose_key(const ecdsa_p384_public_key &key,
                                                                  span<std::byte> out RELOCO_LIFETIMEBOUND,
                                                                  span<const std::byte> key_id = {}) noexcept {
  return detail::cose::write_point(2, key.as_span(), out, key_id);
}

} // namespace reloco
