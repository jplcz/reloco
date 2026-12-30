// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file hpke.hpp
 * @brief Encryption for whoever has a secret key, of which only the public one is known: HPKE (RFC 9180), with X25519,
 * HKDF-SHA256 and one of the ciphers of `aead.hpp`.
 *
 * @code
 * using sender = reloco::hpke_sender<reloco::aes_128_gcm>;
 * using receiver = reloco::hpke_receiver<reloco::aes_128_gcm>;
 *
 * sender to_device;
 * auto start = to_device.begin(device_public_key, random_bytes, {info});     // result: send this first
 * auto tag = to_device.seal(image, header);                                  // in place; then image and tag
 *
 * reloco::x25519 me(secret);                                                 // on the device
 * receiver from_vendor;
 * if (auto ok = from_vendor.begin(me, *start, {info}); !ok) return ok.error();
 * if (auto ok = from_vendor.open(image, header, tag); !ok) return ok.error(); // security_violation
 * @endcode
 *
 * - **Everybody can encrypt for a public key**: by itself, this does not tell who did. Sign what is sent
 *   (`signature.hpp`), or give `begin` your own key (`x25519`) on one side and its public one on the other, or a secret
 *   that both know (`psk`). With a key, whoever has the secret of the *receiver* can still make messages that look like
 *   yours to it.
 * - The random bytes, 32 of them, are for one `begin` only, and from a source fit for keys (`posix/entropy.hpp`, a
 *   hardware generator).
 * - Several messages can follow: they are opened in the order in which they were sealed. One that fails does not count.
 * - `info` says what this is for; both sides must give the same.
 * - `derive` gives both sides the same secret for something else, such as keys for the way back.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback.
 *
 * The library is chosen as for `digest.hpp`, whose table has the macros. It has to have the cipher (`aead.hpp`) and
 * X25519 (`key_exchange.hpp`).
 */

#include "aead.hpp"
#include "array.hpp"
#include "detail/compat.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hkdf.hpp"
#include "int_ops.hpp"
#include "key_exchange.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief What both sides have to give alike. */
struct RELOCO_POINTER hpke_options {
  span<const std::byte> info{};   ///< What this is for.
  span<const std::byte> psk{};    ///< A secret that both know, of 32 random bytes or more; or none.
  span<const std::byte> psk_id{}; ///< Which one it is. With a `psk` only, and then not empty.
};

namespace detail::hpke {

inline constexpr std::uint8_t kem_x25519_sha256 = 0x20;

template <typename Aead> struct cipher_id;
template <> struct cipher_id<aes_128_gcm> {
  static constexpr std::uint8_t value = 1;
};
template <> struct cipher_id<aes_256_gcm> {
  static constexpr std::uint8_t value = 2;
};
template <> struct cipher_id<chacha20_poly1305> {
  static constexpr std::uint8_t value = 3;
};

/** @brief What names the algorithms in every hash. */
struct suite {
  array<std::byte, 10> bytes{};
  std::size_t size{0};

  [[nodiscard]] span<const std::byte> view() const noexcept RELOCO_LIFETIMEBOUND { return bytes.as_span().first(size); }

  [[nodiscard]] static suite of_kem() noexcept {
    suite s;
    s.bytes.as_span().first(3).copy_from(string_view("KEM").as_bytes());
    s.bytes[4] = std::byte{kem_x25519_sha256};
    s.size = 5;
    return s;
  }
  [[nodiscard]] static suite of_all(std::uint8_t cipher) noexcept {
    suite s;
    s.bytes.as_span().first(4).copy_from(string_view("HPKE").as_bytes());
    s.bytes[5] = std::byte{kem_x25519_sha256};
    s.bytes[7] = std::byte{1}; // HKDF-SHA256
    s.bytes[9] = std::byte{cipher};
    s.size = 10;
    return s;
  }
};

/** @brief HMAC(salt, "HPKE-v1" | suite | label | first | second). */
[[nodiscard]] RELOCO_NOINLINE inline result<sha256_digest> extract(const suite &s, span<const std::byte> salt,
                                                                   string_view label, span<const std::byte> first,
                                                                   span<const std::byte> second = {}) noexcept {
  hmac_sha256_hasher h(salt);
  h.update(string_view("HPKE-v1").as_bytes()).update(s.view()).update(label.as_bytes());
  return h.update(first).update(second).finish();
}

/** @brief One block of the expansion: HMAC(prk, before | size | "HPKE-v1" | suite | label | a | b | c | number). */
struct RELOCO_POINTER purpose {
  string_view label{};
  span<const std::byte> a{};
  span<const std::byte> b{};
  span<const std::byte> c{};
};
[[nodiscard]] RELOCO_NOINLINE inline result<sha256_digest> expand_block(const suite &s, const sha256_digest &prk,
                                                                        const purpose &p, std::size_t size,
                                                                        span<const std::byte> before,
                                                                        std::uint8_t number) noexcept {
  hmac_sha256_hasher h(prk.as_span());
  const array<std::byte, 2> length{static_cast<std::byte>(size >> 8U), static_cast<std::byte>(size & 0xFFU)};
  h.update(before).update(length.as_span()).update(string_view("HPKE-v1").as_bytes()).update(s.view());
  h.update(p.label.as_bytes()).update(p.a).update(p.b).update(p.c);
  const array<std::byte, 1> last{std::byte{number}};
  return h.update(last.as_span()).finish();
}
/** @brief Fills @p out, all zeros after an error. */
[[nodiscard]] inline result<void> expand(const suite &s, const sha256_digest &prk, const purpose &p,
                                         span<std::byte> out) noexcept {
  sha256_digest block{};
  std::size_t used = 0; // of block, in the next one
  std::uint8_t number = 1;
  for (std::size_t at = 0; at < out.size(); ++number) {
    auto next = expand_block(s, prk, p, out.size(), block.as_span().first(used), number);
    if (!next) {
      secure_wipe(block);
      secure_wipe(out);
      return reloco::unexpected(next.error());
    }
    block = *next;
    secure_wipe(*next);
    used = block.size();
    const std::size_t n = std::min(out.size() - at, block.size());
    out.subspan(at, n).copy_from(block.as_span().first(n));
    at += n;
  }
  secure_wipe(block);
  return {};
}

/** @brief One or two results of a key exchange. */
struct exchanged {
  array<std::byte, 64> bytes{};
  std::size_t size{0};

  exchanged() noexcept = default;
  exchanged(const exchanged &) = delete;
  exchanged &operator=(const exchanged &) = delete;
  ~exchanged() { secure_wipe(bytes); }

  [[nodiscard]] result<void> add(x25519 &mine, const x25519_public_key &theirs) noexcept {
    const auto r = mine.agree(theirs);
    if (!r) {
      return reloco::unexpected(r.error());
    }
    bytes.as_span().subspan(size, 32).copy_from(r->expose().as_span());
    size += 32;
    return {};
  }
};

/** @brief What the sender and the receiver have in common. It stays where it is made. */
template <typename Aead> class context {
public:
  context() noexcept = default;
  context(const context &) = delete;
  context &operator=(const context &) = delete;
  ~context() {
    secure_wipe(export_key_);
    secure_wipe(first_);
  }

  /** @brief Fills @p out, of at most 8160 bytes (`invalid_argument`), with a secret that the other side gets as well
   * for the same @p purpose. `not_initialized` before `begin`. */
  [[nodiscard]] result<void> derive(span<const std::byte> purpose, span<std::byte> out) const noexcept {
    if (!cipher_.has_value()) {
      return reloco::unexpected(error::not_initialized);
    }
    if (out.size() > saturating_product(255U, export_key_.size())) {
      return reloco::unexpected(error::invalid_argument);
    }
    return expand(suite::of_all(cipher_id<Aead>::value), export_key_, {string_view("sec"), purpose, {}, {}}, out);
  }
  /** @brief How many messages there were. */
  [[nodiscard]] std::uint64_t count() const noexcept { return count_; }

protected:
  /** @brief The keys for the messages, from the exchanged secrets. */
  [[nodiscard]] result<void> schedule(const exchanged &dh, const x25519_public_key &enc,
                                      const x25519_public_key &receiver, span<const std::byte> sender,
                                      const hpke_options &options) noexcept {
    cipher_.reset();
    count_ = 0;
    if (options.psk.empty() != options.psk_id.empty() || (!options.psk.empty() && options.psk.size() < 32)) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto shared = shared_secret(dh, enc, receiver, sender);
    if (!shared) {
      return reloco::unexpected(shared.error());
    }
    const unsigned mode = (options.psk.empty() ? 0U : 1U) + (sender.empty() ? 0U : 2U);
    const auto done = keys(*shared, static_cast<std::byte>(mode), options);
    secure_wipe(*shared);
    return done;
  }

  [[nodiscard]] static RELOCO_NOINLINE result<sha256_digest> shared_secret(const exchanged &dh,
                                                                           const x25519_public_key &enc,
                                                                           const x25519_public_key &receiver,
                                                                           span<const std::byte> sender) noexcept {
    const suite kem = suite::of_kem();
    auto prk = extract(kem, {}, "eae_prk", dh.bytes.as_span().first(dh.size));
    if (!prk) {
      return prk;
    }
    result<sha256_digest> out(sha256_digest{});
    const auto done =
        expand(kem, *prk, {string_view("shared_secret"), enc.as_span(), receiver.as_span(), sender}, out->as_span());
    secure_wipe(*prk);
    if (!done) {
      out = reloco::unexpected(done.error());
    }
    return out;
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> keys(const sha256_digest &shared, std::byte mode,
                                                  const hpke_options &options) noexcept {
    const suite all = suite::of_all(cipher_id<Aead>::value);
    const auto id = extract(all, {}, "psk_id_hash", options.psk_id);
    const auto info = extract(all, {}, "info_hash", options.info);
    auto secret = extract(all, shared.as_span(), "secret", options.psk);
    if (!id || !info || !secret) {
      return reloco::unexpected(!id ? id.error() : !info ? info.error() : secret.error());
    }
    const auto done = expand_keys(all, *secret, mode, *id, *info);
    secure_wipe(*secret);
    return done;
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> expand_keys(const suite &all, const sha256_digest &secret, std::byte mode,
                                                         const sha256_digest &id, const sha256_digest &info) noexcept {
    const array<std::byte, 1> mode_byte{mode};
    purpose p{string_view("key"), mode_byte.as_span(), id.as_span(), info.as_span()};
    typename Aead::key_type key{};
    result<void> done = expand(all, secret, p, key.as_span());
    if (done) {
      p.label = "base_nonce";
      done = expand(all, secret, p, first_.as_span());
    }
    if (done) {
      p.label = "exp";
      done = expand(all, secret, p, export_key_.as_span());
    }
    if (done) {
      (void)cipher_.emplace(key.as_span());
    }
    secure_wipe(key);
    return done;
  }

  /** @brief The nonce of the next message; `not_initialized`, or `integer_overflow` after the last. */
  [[nodiscard]] result<aead_nonce> nonce() const noexcept {
    if (!cipher_.has_value()) {
      return reloco::unexpected(error::not_initialized);
    }
    if (count_ == ~std::uint64_t{0}) {
      return reloco::unexpected(error::integer_overflow);
    }
    return nonce_sequence(first_).at(count_);
  }

  optional<Aead> cipher_{};
  aead_nonce first_{};
  sha256_digest export_key_{};
  std::uint64_t count_{0};
};

} // namespace detail::hpke

/** @brief Encrypts for a public key; see the file comment. It stays where it is made. */
template <typename Aead> class hpke_sender : public detail::hpke::context<Aead> {
public:
  static constexpr std::size_t random_size = x25519::secret_size;

  /**
   * @brief Makes new keys, for who has the secret of @p theirs; what that side needs for its own `begin`. @p random has
   * `random_size` bytes, new ones each time. With @p me, the receiver knows that it was us.
   *
   * `security_violation` if @p theirs is no proper key, `invalid_argument` for a wrong `psk`.
   */
  [[nodiscard]] result<x25519_public_key> begin(const x25519_public_key &theirs, span<const std::byte> random,
                                                const hpke_options &options = {},
                                                optional<x25519 &> me = nullopt) noexcept {
    if (random.size() != random_size) {
      return reloco::unexpected(error::invalid_argument);
    }
    detail::hpke::exchanged dh;
    auto enc = exchange(theirs, random, dh);
    if (!enc) {
      return enc;
    }
    x25519_public_key mine{};
    if (me.has_value()) {
      const auto key = me->public_key();
      const auto added = key ? dh.add(*me, theirs) : result<void>(reloco::unexpected(key.error()));
      if (!added) {
        return reloco::unexpected(added.error());
      }
      mine = *key;
    }
    const auto done = this->schedule(
        dh, *enc, theirs, me.has_value() ? span<const std::byte>(mine.as_span()) : span<const std::byte>(), options);
    if (!done) {
      return reloco::unexpected(done.error());
    }
    return enc;
  }

  /** @brief Encrypts @p message in place; the tag, which also covers @p header. `not_initialized` before `begin`. */
  [[nodiscard]] result<aead_tag> seal(span<std::byte> message, span<const std::byte> header = {}) noexcept {
    const auto nonce = this->nonce();
    if (!nonce) {
      return reloco::unexpected(nonce.error());
    }
    auto tag = this->cipher_->seal(*nonce, message, header);
    this->count_ += tag ? 1U : 0U;
    return tag;
  }

private:
  [[nodiscard]] static RELOCO_NOINLINE result<x25519_public_key>
  exchange(const x25519_public_key &theirs, span<const std::byte> random, detail::hpke::exchanged &dh) noexcept {
    x25519 once(random);
    auto enc = once.public_key();
    if (enc) {
      if (const auto r = dh.add(once, theirs); !r) {
        return reloco::unexpected(r.error());
      }
    }
    return enc;
  }
};

/** @brief Decrypts what an `hpke_sender` made for our key; see the file comment. It stays where it is made. */
template <typename Aead> class hpke_receiver : public detail::hpke::context<Aead> {
public:
  /**
   * @brief Makes the keys that the sender has, from what its `begin` gave. With @p from, only messages of who has the
   * secret of that key can be opened. That something is wrong shows in `open`; here it is only `security_violation` for
   * what is no proper key, and `invalid_argument` for a wrong `psk`.
   */
  [[nodiscard]] result<void> begin(x25519 &me, const x25519_public_key &start, const hpke_options &options = {},
                                   optional<const x25519_public_key &> from = nullopt) noexcept {
    const auto mine = me.public_key();
    if (!mine) {
      return reloco::unexpected(mine.error());
    }
    detail::hpke::exchanged dh;
    if (const auto r = dh.add(me, start); !r) {
      return r;
    }
    if (from.has_value()) {
      if (const auto r = dh.add(me, *from); !r) {
        return r;
      }
    }
    return this->schedule(dh, start, *mine, from.has_value() ? from->as_span() : span<const std::byte>(), options);
  }

  /** @brief Decrypts @p message in place. `security_violation` if anything is not as it was sealed; @p message is then
   * all zeros. `not_initialized` before `begin`. */
  [[nodiscard]] result<void> open(span<std::byte> message, span<const std::byte> header, const aead_tag &tag) noexcept {
    const auto nonce = this->nonce();
    if (!nonce) {
      return reloco::unexpected(nonce.error());
    }
    const auto done = this->cipher_->open(*nonce, message, header, tag);
    this->count_ += done ? 1U : 0U;
    return done;
  }
};

} // namespace reloco
