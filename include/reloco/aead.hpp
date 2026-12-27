// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file aead.hpp
 * @brief Encryption that also notices any change (AEAD): AES-GCM and ChaCha20-Poly1305, by the crypto library of your
 * choice, or ChaCha20-Poly1305 by reloco itself.
 *
 * @code
 * reloco::chacha20_poly1305 box(key);                         // 32 bytes; stays where it is made
 * reloco::nonce_sequence nonces(first);                       // never one twice with the same key
 *
 * auto nonce = nonces.next();
 * auto tag = box.seal(*nonce, message, header);               // encrypts message in place; header is sent as it is
 * // send the header, the message and the tag; the other side counts nonces too, or they are sent along
 * if (auto ok = box.open(nonce, message, header, tag); !ok)   // security_violation: do not use any of it
 * @endcode
 *
 * - **A nonce must never be used twice with one key**, in either direction: with these ciphers, two messages under one
 *   nonce give both away and let others forge more. Count them (`nonce_sequence`), and give each direction its own key
 *   (`hkdf.hpp`). Random ones suit at most some 2^32 messages for a key. After a restart, a counter goes on where it
 *   was, or the key is a new one.
 * - `open` needs the same nonce, header and tag. If anything is different it wipes the message and fails.
 * - A tag does not say when: number the messages, in the nonce or in the header, to notice repeated and missing ones.
 * - Messages and headers have at most 1 GiB each (`message_too_large`).
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback.
 *
 * The library is chosen as for `digest.hpp`, whose table has the macros. Without one only `chacha20_poly1305` compiles:
 * AES in portable code is either slow or leaks its key through the caches. The same goes for
 * `RELOCO_CRYPTO_COMMONCRYPTO`, whose C interface has no AEAD.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/crypto/aead_engine.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

using aead_nonce = array<std::byte, detail::aead_nonce_size>;
using aead_tag = array<std::byte, detail::aead_tag_size>;

namespace detail {

/** @brief One key of an AEAD cipher, for any number of messages; see `aead.hpp`. It stays where it is made. */
template <aead_kind Kind> class aead {
  static_assert(aead_engine::supports(Kind),
                "this cipher needs a crypto library: define one of the RELOCO_CRYPTO_* macros (see digest.hpp)");

public:
  static constexpr std::size_t key_size = aead_key_size(Kind);
  static constexpr std::size_t nonce_size = aead_nonce_size;
  static constexpr std::size_t tag_size = aead_tag_size;
  using key_type = array<std::byte, key_size>;

  /** @brief With @p key, of `key_size` bytes, which is copied, and wiped at the end. If the library refuses, `seal` and
   * `open` fail with `unsupported_operation`. */
  explicit aead(span<const std::byte> key) noexcept {
    RELOCO_ASSERT(key.size() == key_size, "aead: wrong size of key");
    ok_ = engine_.begin(Kind, key);
  }
  aead(const aead &) = delete;
  aead &operator=(const aead &) = delete;
  ~aead() = default;

  /** @brief Encrypts @p message in place; the tag, which also covers @p header. */
  [[nodiscard]] result<aead_tag> seal(const aead_nonce &nonce, span<std::byte> message,
                                      span<const std::byte> header = {}) noexcept {
    if (message.size() > aead_max_size || header.size() > aead_max_size) {
      return reloco::unexpected(error::message_too_large);
    }
    aead_tag tag{};
    if (!ok_ || !engine_.seal(nonce.as_span(), header, message, tag.as_span())) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return tag;
  }
  /** @brief Decrypts @p message in place. `security_violation` if it, @p header, @p nonce or @p tag is not what `seal`
   * had or gave; @p message is then all zeros. */
  [[nodiscard]] result<void> open(const aead_nonce &nonce, span<std::byte> message, span<const std::byte> header,
                                  const aead_tag &tag) noexcept {
    if (message.size() > aead_max_size || header.size() > aead_max_size) {
      return reloco::unexpected(error::message_too_large);
    }
    if (!ok_) {
      return reloco::unexpected(error::unsupported_operation);
    }
    if (!engine_.open(nonce.as_span(), header, message, tag.as_span())) {
      secure_wipe(message);
      return reloco::unexpected(error::security_violation);
    }
    return {};
  }

private:
  aead_engine engine_{};
  bool ok_{false};
};

} // namespace detail

using aes_128_gcm = detail::aead<detail::aead_kind::aes_128_gcm>;
using aes_256_gcm = detail::aead<detail::aead_kind::aes_256_gcm>;
using chacha20_poly1305 = detail::aead<detail::aead_kind::chacha20_poly1305>;

/** @brief Nonces that are never the same: a first one, XORed with a count of 64 bits, as in TLS 1.3. */
class nonce_sequence {
public:
  /** @brief @p first is random or derived with the key (`hkdf.hpp`), and need not be secret. */
  explicit nonce_sequence(const aead_nonce &first, std::uint64_t count = 0) noexcept : first_(first), count_(count) {}
  nonce_sequence(const nonce_sequence &) = delete; // a copy would give the same ones again
  nonce_sequence &operator=(const nonce_sequence &) = delete;

  /** @brief The next one; `integer_overflow` after the last. */
  [[nodiscard]] result<aead_nonce> next() noexcept {
    if (count_ == ~std::uint64_t{0}) {
      return reloco::unexpected(error::integer_overflow);
    }
    ++count_;
    return at(count_ - 1U);
  }
  /** @brief The one for message @p count, for a receiver that is told the number. */
  [[nodiscard]] aead_nonce at(std::uint64_t count) const noexcept {
    aead_nonce out = first_;
    for (std::size_t i = 0; i < 8; ++i) {
      out[out.size() - 1U - i] ^= static_cast<std::byte>(count >> (8U * i) & 0xFFU);
    }
    return out;
  }
  /** @brief How many were given, plus what it began with. */
  [[nodiscard]] std::uint64_t count() const noexcept { return count_; }

private:
  aead_nonce first_;
  std::uint64_t count_;
};

} // namespace reloco
