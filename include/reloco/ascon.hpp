// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ascon.hpp
 * @brief Ascon, the encryption and the hash that NIST chose for small devices (SP 800-232): little code, 40 bytes of
 * state, and no tables.
 *
 * @code
 * reloco::ascon_aead128 box(key);                          // 16 bytes; stays where it is made
 * auto tag = box.seal(nonce, message, header);             // encrypts message in place; header is sent as it is
 * if (auto ok = box.open(nonce, message, header, *tag); !ok) // security_violation: do not use any of it
 *
 * auto digest = reloco::ascon_hash256(bytes);              // 32 bytes
 * reloco::ascon_hasher h;                                  // or piece by piece
 * h.update(first).update(second);
 * digest = h.finish();
 *
 * reloco::ascon_xof128 x;                                  // as many bytes as you want
 * x.update(seed);
 * x.squeeze(out);                                          // and again, for those that come next
 * reloco::ascon_cxof128 mine("my protocol, keys");         // another function for each name
 * @endcode
 *
 * - **A nonce must never be used twice with one key**, in either direction: see `aead.hpp`. It has 16 bytes here, so
 *   that random ones do, too. With one key, encrypt at most 2^54 bytes in all.
 * - `open` needs the same nonce, header and tag. If anything is different it wipes the message and fails.
 * - Compare digests that are secret with `ct_eq` (`constant_time.hpp`).
 *
 * @warning This is reloco's own code, and NOT meant for security: nobody reviewed it, and it is not hardened. It is
 * always the same code, as the crypto libraries that `digest.hpp` can use have no Ascon, or only some of their
 * versions. If your program chose one of them (`RELOCO_CRYPTO_*`), this does not compile, so that nobody takes it for
 * theirs, unless `RELOCO_ASCON_BUILTIN` is defined, which says that this code is meant.
 */

#include "array.hpp"
#include "constant_time.hpp"
#include "detail/assert.hpp"
#include "detail/crypto/soft_ascon.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

using ascon_nonce = array<std::byte, 16>;
using ascon_tag = array<std::byte, 16>;
using ascon_digest = array<std::byte, 32>;

namespace detail {

#if !defined(RELOCO_ASCON_BUILTIN) &&                                                                                  \
    (defined(RELOCO_CRYPTO_CUSTOM_HEADER) || defined(RELOCO_CRYPTO_OPENSSL) || defined(RELOCO_CRYPTO_MBEDTLS) ||       \
     defined(RELOCO_CRYPTO_MBEDTLS_DIRECT) || defined(RELOCO_CRYPTO_BOTAN) || defined(RELOCO_CRYPTO_WOLFSSL) ||        \
     defined(RELOCO_CRYPTO_GCRYPT) || defined(RELOCO_CRYPTO_CNG) || defined(RELOCO_CRYPTO_COMMONCRYPTO))
inline constexpr bool ascon_is_meant = false;
#else
inline constexpr bool ascon_is_meant = true;
#endif

/** @brief See `ascon_aead128`. */
template <bool Meant> class ascon_aead {
  static_assert(Meant, "Ascon is reloco's own code, and not that of the crypto library which was chosen: define "
                       "RELOCO_ASCON_BUILTIN if it is meant nevertheless. It is NOT meant for security");

public:
  static constexpr std::size_t key_size = 16;
  static constexpr std::size_t nonce_size = 16;
  static constexpr std::size_t tag_size = 16;
  using key_type = array<std::byte, key_size>;

  /** @brief With @p key, of 16 bytes, which is copied, and wiped at the end. */
  explicit ascon_aead(span<const std::byte> key) noexcept {
    RELOCO_ASSERT(key.size() == key_size, "ascon_aead128: wrong size of key");
    key_[0] = ascon_load(key, 0);
    key_[1] = ascon_load(key, 8);
  }
  ascon_aead(const ascon_aead &) = delete;
  ascon_aead &operator=(const ascon_aead &) = delete;
  ~ascon_aead() { secure_wipe(key_); }

  /** @brief Encrypts @p message in place; the tag, which also covers @p header. It never fails, but has the same result
   * as the ciphers of `aead.hpp`. */
  [[nodiscard]] result<ascon_tag> seal(const ascon_nonce &nonce, span<std::byte> message,
                                       span<const std::byte> header = {}) const noexcept {
    ascon_state s;
    begin(s, nonce, header);
    std::size_t at = 0;
    for (std::byte &b : message) {
      s.add_byte(at, b);
      b = s.byte(at);
      at = next(s, at);
    }
    return end(s, at);
  }
  /** @brief Decrypts @p message in place. `security_violation` if it, @p header, @p nonce or @p tag is not what `seal`
   * had or gave; @p message is then all zeros. */
  [[nodiscard]] result<void> open(const ascon_nonce &nonce, span<std::byte> message, span<const std::byte> header,
                                  const ascon_tag &tag) const noexcept {
    ascon_state s;
    begin(s, nonce, header);
    std::size_t at = 0;
    for (std::byte &b : message) {
      const std::byte sealed = b;
      b = s.byte(at) ^ sealed;
      s.set_byte(at, sealed);
      at = next(s, at);
    }
    if (!ct_eq(end(s, at).as_span(), tag.as_span()).declassify()) {
      secure_wipe(message);
      return reloco::unexpected(error::security_violation);
    }
    return {};
  }

private:
  static constexpr std::size_t rate = 16;
  static constexpr unsigned rounds = 8;

  void begin(ascon_state &s, const ascon_nonce &nonce, span<const std::byte> header) const noexcept {
    s.set(0, 0x00001000808C0001U); // the sizes and the numbers of rounds of this function
    s.set(1, key_[0]);
    s.set(2, key_[1]);
    s.set(3, ascon_load(nonce.as_span(), 0));
    s.set(4, ascon_load(nonce.as_span(), 8));
    s.permute(12);
    s.add(3, key_[0]);
    s.add(4, key_[1]);
    if (!header.empty()) {
      std::size_t at = 0;
      for (const std::byte b : header) {
        s.add_byte(at, b);
        at = next(s, at);
      }
      s.add_byte(at, std::byte{1});
      s.permute(rounds);
    }
    s.add(4, std::uint64_t{1} << 63U); // the header ends here, and the message begins
  }
  [[nodiscard]] static std::size_t next(ascon_state &s, std::size_t at) noexcept {
    if (at >= rate - 1U) {
      s.permute(rounds);
      return 0;
    }
    return at + 1U;
  }
  [[nodiscard]] ascon_tag end(ascon_state &s, std::size_t at) const noexcept {
    s.add_byte(at, std::byte{1});
    s.add(2, key_[0]);
    s.add(3, key_[1]);
    s.permute(12);
    s.add(3, key_[0]);
    s.add(4, key_[1]);
    ascon_tag tag{};
    for (std::size_t i = 0; i < tag.size(); ++i) {
      tag[i] = s.byte(24U + i);
    }
    return tag;
  }

  array<std::uint64_t, 2> key_{};
};

/** @brief See `ascon_hasher`. */
template <bool Meant> class ascon_hash {
  static_assert(Meant, "Ascon is reloco's own code, and not that of the crypto library which was chosen: define "
                       "RELOCO_ASCON_BUILTIN if it is meant nevertheless. It is NOT meant for security");

public:
  ascon_hash() noexcept : sponge_(0x0000080100CC0002U) {}
  /** @brief Adds @p data to what is hashed. Not after `finish`. */
  ascon_hash &update(span<const std::byte> data) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!finished_, "ascon: update after finish");
    sponge_.absorb(data);
    return *this;
  }
  ascon_hash &update(string_view text) & noexcept RELOCO_LIFETIMEBOUND { return update(text.as_bytes()); }
  /** @brief The digest, once. */
  [[nodiscard]] ascon_digest finish() & noexcept {
    RELOCO_ASSERT(!finished_, "ascon: finished twice");
    finished_ = true;
    sponge_.pad();
    ascon_digest out{};
    sponge_.squeeze(out.as_span());
    return out;
  }

private:
  ascon_sponge sponge_;
  bool finished_{false};
};

/** @brief See `ascon_xof128` and `ascon_cxof128`. */
template <bool Meant, bool Named> class ascon_xof {
  static_assert(Meant, "Ascon is reloco's own code, and not that of the crypto library which was chosen: define "
                       "RELOCO_ASCON_BUILTIN if it is meant nevertheless. It is NOT meant for security");

public:
  static constexpr std::size_t max_name_size = 256;

  template <bool N = Named, std::enable_if_t<!N, int> = 0> ascon_xof() noexcept : sponge_(0x0000080000CC0003U) {}
  /** @brief With @p name, of at most 256 bytes, which says what this is for: the same data gives other bytes with each
   * name. */
  template <bool N = Named, std::enable_if_t<N, int> = 0>
  explicit ascon_xof(span<const std::byte> name) noexcept : sponge_(0x0000080000CC0004U) {
    RELOCO_ASSERT(name.size() <= max_name_size, "ascon_cxof128: the name is too long");
    array<std::byte, 8> bits{};
    bits[0] = static_cast<std::byte>(name.size() * 8U & 0xFFU);
    bits[1] = static_cast<std::byte>(name.size() * 8U >> 8U & 0xFFU);
    sponge_.absorb(bits.as_span());
    sponge_.absorb(name);
    sponge_.pad();
  }
  template <bool N = Named, std::enable_if_t<N, int> = 0>
  explicit ascon_xof(string_view name) noexcept : ascon_xof(name.as_bytes()) {}

  /** @brief Adds @p data to what the output depends on. Not after `squeeze`. */
  ascon_xof &update(span<const std::byte> data) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!squeezing_, "ascon: update after squeeze");
    sponge_.absorb(data);
    return *this;
  }
  ascon_xof &update(string_view text) & noexcept RELOCO_LIFETIMEBOUND { return update(text.as_bytes()); }
  /** @brief Fills @p out with the next bytes of the output, which has no end. */
  void squeeze(span<std::byte> out) & noexcept {
    if (!squeezing_) {
      squeezing_ = true;
      sponge_.pad();
    }
    sponge_.squeeze(out);
  }

private:
  ascon_sponge sponge_;
  bool squeezing_{false};
};

} // namespace detail

/** @brief Ascon-AEAD128: encryption that notices any change, with one key, for any number of messages. */
using ascon_aead128 = detail::ascon_aead<detail::ascon_is_meant>;
/** @brief Ascon-Hash256, piece by piece. */
using ascon_hasher = detail::ascon_hash<detail::ascon_is_meant>;
/** @brief Ascon-XOF128: a hash of any length, with the strength of 128 bits at most. */
using ascon_xof128 = detail::ascon_xof<detail::ascon_is_meant, false>;
/** @brief Ascon-CXOF128: as `ascon_xof128`, with a name for what it is used for. */
using ascon_cxof128 = detail::ascon_xof<detail::ascon_is_meant, true>;

/** @brief Ascon-Hash256 of @p data. */
template <bool Meant = detail::ascon_is_meant>
[[nodiscard]] ascon_digest ascon_hash256(span<const std::byte> data) noexcept {
  detail::ascon_hash<Meant> h;
  h.update(data);
  return h.finish();
}
template <bool Meant = detail::ascon_is_meant> [[nodiscard]] ascon_digest ascon_hash256(string_view text) noexcept {
  return ascon_hash256<Meant>(text.as_bytes());
}

} // namespace reloco
