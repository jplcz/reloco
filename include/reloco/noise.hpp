// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file noise.hpp
 * @brief The Noise protocol framework (noiseprotocol.org, revision 34): an encrypted connection between two that know
 * each other's keys, without certificates. WireGuard and many messengers use it. With X25519, SHA-256, and
 * ChaCha20-Poly1305 or AES-256-GCM.
 *
 * @code
 * reloco::noise_handshake<reloco::chacha20_poly1305> hs;
 * reloco::noise_options options;
 * options.secret = my_secret;                                               // 32 bytes; copied
 * options.them = server_key;                                                // known before, for IK
 * options.prologue = version;                                               // what both must agree on
 * if (auto ok = hs.begin("IK", reloco::noise_role::initiator, options); !ok) return ok.error();
 *
 * send(*hs.write(payload, random_bytes, room));                             // result<span>: 32 random bytes, new ones
 * auto answer = hs.read(received, room);                                    // result<span>: their payload
 *
 * reloco::noise_session<reloco::chacha20_poly1305> session;                 // hs.finished()
 * if (auto ok = hs.split(session); !ok) return ok.error();
 * auto tag = session.seal(message);                                         // in place; then message and tag
 * if (auto ok = session.open(message, tag); !ok) return ok.error();         // security_violation
 * @endcode
 *
 * Which messages there are, and who proves what to whom, is the pattern's business:
 *
 * | Pattern | Use |
 * |---|---|
 * | `XX` | Both send their keys, encrypted. 3 messages. Check `them()` before you trust the other side |
 * | `IK` | The initiator knows the responder's key. 2 messages, and the first can already carry data |
 * | `NK`, `NX` | Only the responder has a key, as with a web server; known before (`NK`) or sent (`NX`) |
 * | `KK` | Both know each other's key |
 * | `N`, `K`, `X` | One message to somebody who may be asleep, and more that way only |
 * | `NN` | Nobody has a key: **somebody in the middle goes unnoticed**, unless there is a `psk` |
 *
 * and `KN`, `KX`, `XN`, `XK`, `IN`, `IX`. `psk` and a number after the name, as in `XXpsk3`, mix in a secret of 32
 * bytes that both have, at the start (0) or after that message.
 *
 * - A payload of the first message is not as well protected as later ones: with `IK` and `KK` it can be sent again by
 *   whoever recorded it. Section 7.7 of the specification has the details.
 * - The random bytes must come from a source fit for keys (`posix/entropy.hpp`, a hardware generator).
 * - `noise_session` counts messages by itself, so they must arrive in order; over UDP send the number along, for
 *   `open_at`, and refuse one that was there already.
 * - `hash()` is the same on both sides, and different every time: sign it to tie something else to this connection.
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
#include "key_exchange.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

enum class noise_role : std::uint8_t { initiator, responder };

/** @brief What is known before the first message. It is needed only for `noise_handshake::begin`. */
struct RELOCO_POINTER noise_options {
  span<const std::byte> secret{}; ///< Our own key, 32 bytes as for `x25519`, unless the pattern has none for us.
  /** @brief The other side's key. If the pattern sends it, only this one is taken. */
  optional<const x25519_public_key &> them{};
  span<const std::byte> psk{};      ///< 32 random bytes, for a pattern with `psk`.
  span<const std::byte> prologue{}; ///< Any data that both sides must have alike.
};

/** @brief The most bytes of a message, with its tag. */
inline constexpr std::size_t noise_max_message = 65535;

namespace detail::noise {

template <typename Aead> struct cipher_traits;
template <> struct cipher_traits<chacha20_poly1305> {
  static constexpr string_view suffix = "_25519_ChaChaPoly_SHA256";
  static constexpr bool little_endian = true;
};
template <> struct cipher_traits<aes_256_gcm> {
  static constexpr string_view suffix = "_25519_AESGCM_SHA256";
  static constexpr bool little_endian = false;
};

/** @brief What the messages of a pattern have: a new key `e`, the own key `s`, and exchanges of the initiator's with
 * the responder's: 1 is `ee`, 2 `es`, 3 `se`, 4 `ss`. */
struct pattern {
  string_view name;
  bool initiator_known; ///< The responder has the initiator's key.
  bool responder_known;
  array<string_view, 3> messages;
};
inline constexpr array<pattern, 15> patterns{{
    {"N", false, true, {"e2", "", ""}},
    {"K", true, true, {"e24", "", ""}},
    {"X", false, true, {"e2s4", "", ""}},
    {"NN", false, false, {"e", "e1", ""}},
    {"NK", false, true, {"e2", "e1", ""}},
    {"NX", false, false, {"e", "e1s2", ""}},
    {"KN", true, false, {"e", "e13", ""}},
    {"KK", true, true, {"e24", "e13", ""}},
    {"KX", true, false, {"e", "e13s2", ""}},
    {"XN", false, false, {"e", "e1", "s3"}},
    {"XK", false, true, {"e2", "e1", "s3"}},
    {"XX", false, false, {"e", "e1s2", "s3"}},
    {"IN", false, false, {"es", "e13", ""}},
    {"IK", false, true, {"e2s4", "e13", ""}},
    {"IX", false, false, {"es", "e13s2", ""}},
}};

/** @brief The keys of one direction. */
template <typename Aead> class cipher_state {
public:
  cipher_state() noexcept = default;
  cipher_state(const cipher_state &) = delete;
  cipher_state &operator=(const cipher_state &) = delete;
  ~cipher_state() = default;

  void set(span<const std::byte> key) noexcept {
    (void)cipher_.emplace(key);
    count_ = 0;
  }
  void clear() noexcept { cipher_.reset(); }
  [[nodiscard]] bool has_key() const noexcept { return cipher_.has_value(); }
  [[nodiscard]] std::uint64_t count() const noexcept { return count_; }

  [[nodiscard]] result<aead_tag> seal(span<std::byte> message, span<const std::byte> header) noexcept {
    if (const auto r = ready(message.size()); !r) {
      return reloco::unexpected(r.error());
    }
    auto tag = cipher_->seal(nonce(count_), message, header);
    count_ += tag ? 1U : 0U;
    return tag;
  }
  [[nodiscard]] result<void> open(span<std::byte> message, span<const std::byte> header, const aead_tag &tag) noexcept {
    const auto done = open_at(count_, message, header, tag);
    count_ += done ? 1U : 0U;
    return done;
  }
  [[nodiscard]] result<void> open_at(std::uint64_t number, span<std::byte> message, span<const std::byte> header,
                                     const aead_tag &tag) noexcept {
    if (const auto r = ready(message.size()); !r) {
      return r;
    }
    return number == last ? result<void>(reloco::unexpected(error::invalid_argument))
                          : cipher_->open(nonce(number), message, header, tag);
  }
  [[nodiscard]] result<void> rekey() noexcept {
    typename Aead::key_type key{};
    if (!has_key()) {
      return reloco::unexpected(error::not_initialized);
    }
    if (const auto tag = cipher_->seal(nonce(last), key.as_span()); !tag) {
      return reloco::unexpected(tag.error());
    }
    (void)cipher_.emplace(key.as_span()); // the count goes on
    secure_wipe(key);
    return {};
  }

private:
  static constexpr std::uint64_t last = ~std::uint64_t{0}; // only for new keys

  [[nodiscard]] result<void> ready(std::size_t size) const noexcept {
    if (!has_key()) {
      return reloco::unexpected(error::not_initialized);
    }
    if (size > noise_max_message - Aead::tag_size) {
      return reloco::unexpected(error::message_too_large);
    }
    return count_ == last ? result<void>(reloco::unexpected(error::integer_overflow)) : result<void>();
  }
  [[nodiscard]] static aead_nonce nonce(std::uint64_t number) noexcept {
    aead_nonce out{};
    for (std::size_t i = 0; i < 8; ++i) {
      const std::size_t at = cipher_traits<Aead>::little_endian ? 4U + i : 11U - i;
      out[at] = static_cast<std::byte>(number >> (8U * i) & 0xFFU);
    }
    return out;
  }

  optional<Aead> cipher_{};
  std::uint64_t count_{0};
};

} // namespace detail::noise

template <typename Aead> class noise_handshake;

/** @brief The connection after the handshake; see the file comment. It stays where it is made. */
template <typename Aead> class noise_session {
public:
  /** @brief Encrypts @p message in place; the tag, which also covers @p header. `message_too_large` above 65519 bytes,
   * `not_initialized` before `split`, and on the side of a one-way pattern that only receives. */
  [[nodiscard]] result<aead_tag> seal(span<std::byte> message, span<const std::byte> header = {}) noexcept {
    return out_.seal(message, header);
  }
  /** @brief Decrypts the next message in place. `security_violation` if it is not as it was sealed; it is then all
   * zeros, and does not count. */
  [[nodiscard]] result<void> open(span<std::byte> message, const aead_tag &tag,
                                  span<const std::byte> header = {}) noexcept {
    return in_.open(message, header, tag);
  }
  /** @brief The same for message @p number, counted from 0, if they may be lost or change places. */
  [[nodiscard]] result<void> open_at(std::uint64_t number, span<std::byte> message, const aead_tag &tag,
                                     span<const std::byte> header = {}) noexcept {
    return in_.open_at(number, message, header, tag);
  }
  /** @brief How many were sealed: the number of the next one. */
  [[nodiscard]] std::uint64_t sent() const noexcept { return out_.count(); }

  /** @brief Changes the key for what is sent, so that who finds the new one cannot read what was before. The other side
   * must call `rekey_receiving` at the same place. */
  [[nodiscard]] result<void> rekey_sending() noexcept { return out_.rekey(); }
  [[nodiscard]] result<void> rekey_receiving() noexcept { return in_.rekey(); }

private:
  friend class noise_handshake<Aead>;
  detail::noise::cipher_state<Aead> out_{};
  detail::noise::cipher_state<Aead> in_{};
};

/** @brief Agrees on the keys; see the file comment. It stays where it is made, and can be used again. */
template <typename Aead> class noise_handshake {
public:
  static constexpr std::size_t random_size = x25519::secret_size;

  noise_handshake() noexcept = default;
  noise_handshake(const noise_handshake &) = delete;
  noise_handshake &operator=(const noise_handshake &) = delete;
  ~noise_handshake() { forget(); }

  /** @brief Begins @p pattern. `invalid_argument` if there is no such pattern, or a key is missing that it needs. The
   * keys are copied. */
  [[nodiscard]] result<void> begin(string_view pattern, noise_role role, const noise_options &options = {}) noexcept {
    forget();
    stage_ = stage::failed;
    const std::size_t end = pattern.find('p');
    const string_view base = pattern.substr(0, end);
    pattern_ = 0;
    while (pattern_ < detail::noise::patterns.size() && detail::noise::patterns[pattern_].name != base) {
      ++pattern_;
    }
    if (pattern_ == detail::noise::patterns.size()) {
      return reloco::unexpected(error::invalid_argument);
    }
    count_ = messages()[2].empty() ? messages()[1].empty() ? 1U : 2U : 3U;
    psk_at_ = nullopt;
    if (end != string_view::npos) {
      const string_view modifier = pattern.substr(end);
      const char digit = modifier.size() == 4 && modifier.starts_with("psk") ? modifier[3] : 'x';
      if (digit < '0' || digit > static_cast<char>('0' + count_) || options.psk.size() != psk_.size()) {
        return reloco::unexpected(error::invalid_argument);
      }
      psk_at_ = static_cast<unsigned>(digit - '0');
      psk_.as_span().copy_from(options.psk);
    }
    initiator_ = role == noise_role::initiator;
    const auto &p = detail::noise::patterns[pattern_];
    const bool knows_them = initiator_ ? p.responder_known : p.initiator_known;
    if ((knows_them && !options.them) || (uses_own_key() && options.secret.size() != x25519::secret_size)) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (uses_own_key()) {
      (void)me_.emplace(options.secret);
    }
    expected_ = options.them ? optional<x25519_public_key>(*options.them) : optional<x25519_public_key>();
    them_ = knows_them ? expected_ : optional<x25519_public_key>();
    message_ = 0;
    const auto done = start(pattern, options.prologue);
    stage_ = done ? stage::running : stage::failed;
    return done;
  }

  /** @brief All messages were sent or read. */
  [[nodiscard]] bool finished() const noexcept { return stage_ == stage::finished; }
  /** @brief The next message is ours to send. */
  [[nodiscard]] bool writes_next() const noexcept {
    return stage_ == stage::running && (message_ % 2U == 0) == initiator_;
  }
  /** @brief How many bytes the next message has besides its payload. */
  [[nodiscard]] std::size_t overhead() const noexcept {
    if (stage_ != stage::running) {
      return 0;
    }
    bool keyed = cipher_.has_key() || psk_at_ == 0U;
    std::size_t size = 0;
    for (const char token : messages()[message_]) {
      size += token == 'e' ? 32U : token == 's' ? 32U + (keyed ? Aead::tag_size : 0U) : 0U;
      keyed = keyed || (token != 's' && token != 'e') || (token == 'e' && psk_at_);
    }
    keyed = keyed || psk_at_ == message_ + 1U;
    return size + (keyed ? Aead::tag_size : 0U);
  }

  /**
   * @brief Writes the next message, with @p payload in it, to the front of @p out, which must not overlap it. @p random
   * has `random_size` bytes, new ones each time; only the third message of a pattern needs none.
   *
   * `invalid_state` if it is not our turn, `capacity_exceeded`, `message_too_large`, `invalid_argument` for the wrong
   * number of random bytes: then nothing has happened. After any other error, begin again.
   */
  [[nodiscard]] result<span<const std::byte>> write(span<const std::byte> payload, span<const std::byte> random,
                                                    span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
    if (!writes_next()) {
      return reloco::unexpected(error::invalid_state);
    }
    const std::size_t more = overhead();
    if (payload.size() > noise_max_message - more || out.size() < payload.size() + more) {
      return reloco::unexpected(payload.size() > noise_max_message - more ? error::message_too_large
                                                                          : error::capacity_exceeded);
    }
    const string_view tokens = messages()[message_];
    if (tokens[0] == 'e' && random.size() != random_size) {
      return reloco::unexpected(error::invalid_argument);
    }
    stage_ = stage::failed; // unless all goes well
    std::size_t at = 0;
    RELOCO_RETURN_IF_ERROR(mix_psk(0));
    for (const char token : tokens) {
      if (token == 'e') {
        RELOCO_RETURN_IF_ERROR(write_new_key(random, out.subspan(at, 32)));
        at += 32;
      } else if (token == 's') {
        const std::size_t size = 32U + (cipher_.has_key() ? Aead::tag_size : 0U);
        const auto key = me_->public_key();
        if (!key) {
          return reloco::unexpected(key.error());
        }
        RELOCO_RETURN_IF_ERROR(seal(key->as_span(), out.subspan(at, size)));
        at += size;
      } else {
        RELOCO_RETURN_IF_ERROR(exchange(token));
      }
    }
    RELOCO_RETURN_IF_ERROR(mix_psk(message_ + 1U));
    const std::size_t size = payload.size() + more;
    RELOCO_RETURN_IF_ERROR(seal(payload, out.subspan(at, size - at)));
    advance();
    return span<const std::byte>(out.first(size));
  }

  /**
   * @brief Reads the next message, and writes its payload to the front of @p out, which must not overlap it.
   *
   * `security_violation` if it was not made by who has the right keys, or was changed; `bad_message` if it is too
   * short. After that, begin again. `invalid_state` if it is our turn, and `capacity_exceeded`: then nothing has
   * happened.
   */
  [[nodiscard]] result<span<const std::byte>> read(span<const std::byte> message,
                                                   span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
    if (stage_ != stage::running || writes_next()) {
      return reloco::unexpected(error::invalid_state);
    }
    const std::size_t more = overhead();
    if (message.size() >= more && message.size() <= noise_max_message && out.size() < message.size() - more) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    stage_ = stage::failed;
    if (message.size() < more || message.size() > noise_max_message) {
      return reloco::unexpected(error::bad_message);
    }
    const span<std::byte> payload = out.first(message.size() - more);
    std::size_t at = 0;
    RELOCO_RETURN_IF_ERROR(mix_psk(0));
    for (const char token : messages()[message_]) {
      if (token == 'e') {
        them_once_.as_span().copy_from(message.subspan(at, 32));
        at += 32;
        const x25519_public_key key = them_once_;
        RELOCO_RETURN_IF_ERROR(mix_new_key(key));
      } else if (token == 's') {
        const std::size_t size = 32U + (cipher_.has_key() ? Aead::tag_size : 0U);
        x25519_public_key key{};
        RELOCO_RETURN_IF_ERROR(open(message.subspan(at, size), key.as_span()));
        them_ = key;
        at += size;
        if (expected_ && *expected_ != key) {
          return reloco::unexpected(error::security_violation);
        }
      } else {
        RELOCO_RETURN_IF_ERROR(exchange(token));
      }
    }
    RELOCO_RETURN_IF_ERROR(mix_psk(message_ + 1U));
    RELOCO_RETURN_IF_ERROR(open(message.subspan(at), payload));
    advance();
    return span<const std::byte>(payload);
  }

  /** @brief The other side's key, once it is known. That it really has the secret is sure only when `finished()`, or
   * after its next message. */
  [[nodiscard]] const optional<x25519_public_key> &them() const noexcept RELOCO_LIFETIMEBOUND { return them_; }
  /** @brief What all of the handshake hashes to; the same on both sides when `finished()`. */
  [[nodiscard]] const sha256_digest &hash() const noexcept RELOCO_LIFETIMEBOUND { return hash_; }

  /** @brief Sets up @p session with the new keys, once, and forgets them here. `invalid_state` if not `finished()`. */
  [[nodiscard]] result<void> split(noise_session<Aead> &session) noexcept {
    if (!finished()) {
      return reloco::unexpected(error::invalid_state);
    }
    session.out_.clear();
    session.in_.clear();
    array<std::byte, 64> keys{};
    const auto done = hkdf_sha256(chain_.as_span(), {}, span<const std::byte>(), keys.as_span());
    if (done) {
      const bool one_way = count_ == 1;
      if (initiator_ || !one_way) {
        session.out_.set(keys.as_span().subspan(initiator_ ? 0 : 32, 32));
      }
      if (!initiator_ || !one_way) {
        session.in_.set(keys.as_span().subspan(initiator_ ? 32 : 0, 32));
      }
    }
    secure_wipe(keys);
    forget();
    stage_ = stage::nothing;
    return done;
  }

private:
  enum class stage : std::uint8_t { nothing, running, finished, failed };

  [[nodiscard]] const array<string_view, 3> &messages() const noexcept {
    return detail::noise::patterns[pattern_].messages;
  }
  /** @brief Whether our own key is known to them or sent. */
  [[nodiscard]] bool uses_own_key() const noexcept {
    const auto &p = detail::noise::patterns[pattern_];
    bool sent = initiator_ ? p.initiator_known : p.responder_known;
    for (unsigned i = initiator_ ? 0U : 1U; i < 3; i += 2) {
      sent = sent || p.messages[i].find('s') != string_view::npos;
    }
    return sent;
  }
  void advance() noexcept {
    ++message_;
    stage_ = message_ == count_ ? stage::finished : stage::running;
    if (message_ == count_) {
      once_.reset();
      me_.reset();
      cipher_.clear();
      secure_wipe(psk_);
    }
  }
  void forget() noexcept {
    once_.reset();
    cipher_.clear();
    me_.reset();
    secure_wipe(chain_);
    secure_wipe(psk_);
  }

  [[nodiscard]] RELOCO_NOINLINE result<void> start(string_view pattern, span<const std::byte> prologue) noexcept {
    array<std::byte, 40> name{};
    std::size_t size = 0;
    const array<string_view, 3> parts{string_view("Noise_"), pattern, detail::noise::cipher_traits<Aead>::suffix};
    for (const string_view part : parts) {
      name.as_span().subspan(size, part.size()).copy_from(part.as_bytes());
      size += part.size();
    }
    hash_ = sha256_digest{};
    if (size <= hash_.size()) {
      hash_.as_span().first(size).copy_from(name.as_span().first(size));
    } else {
      RELOCO_RETURN_IF_ERROR(first_hash(name.as_span().first(size)));
    }
    chain_ = hash_;
    RELOCO_RETURN_IF_ERROR(mix_hash(prologue));
    const auto &p = detail::noise::patterns[pattern_];
    if (p.initiator_known) {
      RELOCO_RETURN_IF_ERROR(mix_known(initiator_));
    }
    return p.responder_known ? mix_known(!initiator_) : result<void>();
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> first_hash(span<const std::byte> name) noexcept {
    const auto h = sha256(name);
    if (!h) {
      return reloco::unexpected(h.error());
    }
    hash_ = *h;
    return {};
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> mix_known(bool ours) noexcept {
    if (!ours) {
      const x25519_public_key key = *them_;
      return mix_hash(key.as_span());
    }
    const auto key = me_->public_key();
    return key ? mix_hash(key->as_span()) : result<void>(reloco::unexpected(key.error()));
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> mix_hash(span<const std::byte> data) noexcept {
    sha256_hasher h;
    const auto next = h.update(hash_.as_span()).update(data).finish();
    if (!next) {
      return reloco::unexpected(next.error());
    }
    hash_ = *next;
    return {};
  }
  /** @brief A new key from the old one and @p secret; @p both changes the hash as well. */
  [[nodiscard]] RELOCO_NOINLINE result<void> mix_key(span<const std::byte> secret, bool both = false) noexcept {
    array<std::byte, 96> out{};
    const std::size_t size = both ? 96 : 64;
    result<void> done = hkdf_sha256(chain_.as_span(), secret, span<const std::byte>(), out.as_span().first(size));
    if (done) {
      chain_.as_span().copy_from(out.as_span().first(32));
      cipher_.set(out.as_span().subspan(size - 32U, 32));
      done = both ? mix_hash(out.as_span().subspan(32, 32)) : done;
    }
    secure_wipe(out);
    return done;
  }
  [[nodiscard]] result<void> mix_psk(unsigned place) noexcept {
    const bool here = psk_at_ == place && (place != 0 || message_ == 0);
    if (!here) {
      return {};
    }
    auto key = psk_;
    const auto done = mix_key(key.as_span(), true);
    secure_wipe(key);
    return done;
  }
  [[nodiscard]] result<void> mix_new_key(const x25519_public_key &key) noexcept {
    RELOCO_RETURN_IF_ERROR(mix_hash(key.as_span()));
    return psk_at_ ? mix_key(key.as_span()) : result<void>();
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> write_new_key(span<const std::byte> random, span<std::byte> out) noexcept {
    (void)once_.emplace(random);
    const auto key = once_->public_key();
    if (!key) {
      return reloco::unexpected(key.error());
    }
    out.copy_from(key->as_span());
    return mix_new_key(*key);
  }
  /** @brief The initiator's key comes first in the names: `es` is its new key with the responder's own one. */
  [[nodiscard]] RELOCO_NOINLINE result<void> exchange(char token) noexcept {
    const bool own = initiator_ ? token == '3' || token == '4' : token == '2' || token == '4';
    const bool theirs = initiator_ ? token == '2' || token == '4' : token == '3' || token == '4';
    const x25519_public_key &key = theirs ? *them_ : them_once_;
    const auto secret = own ? me_->agree(key) : once_->agree(key);
    return secret ? mix_key(secret->expose().as_span()) : result<void>(reloco::unexpected(secret.error()));
  }
  /** @brief Writes @p text to @p out, with a tag if there is a key. */
  [[nodiscard]] result<void> seal(span<const std::byte> text, span<std::byte> out) noexcept {
    out.first(text.size()).copy_from(text);
    if (cipher_.has_key()) {
      const auto tag = cipher_.seal(out.first(text.size()), hash_.as_span());
      if (!tag) {
        return reloco::unexpected(tag.error());
      }
      out.subspan(text.size()).copy_from(tag->as_span());
    }
    return mix_hash(out);
  }
  [[nodiscard]] result<void> open(span<const std::byte> in, span<std::byte> text) noexcept {
    text.copy_from(in.first(text.size()));
    if (cipher_.has_key()) {
      aead_tag tag{};
      tag.as_span().copy_from(in.subspan(text.size()));
      RELOCO_RETURN_IF_ERROR(cipher_.open(text, hash_.as_span(), tag));
    }
    return mix_hash(in);
  }

  optional<x25519> me_{};
  optional<x25519> once_{};
  optional<x25519_public_key> them_{};
  optional<x25519_public_key> expected_{};
  x25519_public_key them_once_{};
  detail::noise::cipher_state<Aead> cipher_{};
  sha256_digest chain_{};
  sha256_digest hash_{};
  array<std::byte, 32> psk_{};
  optional<unsigned> psk_at_{};
  std::size_t pattern_{0};
  unsigned count_{0};
  unsigned message_{0};
  bool initiator_{true};
  stage stage_{stage::nothing};
};

} // namespace reloco
