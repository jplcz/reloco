// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ml_kem.hpp
 * @brief ML-KEM (FIPS 203, once known as Kyber): agrees on a secret in a way that quantum computers do not break, by
 * the crypto library of your choice.
 *
 * @code
 * reloco::ml_kem_768_key me(seed);                              // 64 random bytes, for this connection only
 * me.public_key(mine);                                          // 1184 bytes: send them
 *
 * reloco::ml_kem_768_sender other;                              // the other side:
 * auto theirs = other.encapsulate(mine, random, ciphertext);    // 32 random bytes; send the 1088 of the ciphertext
 *
 * auto ours = me.decapsulate(ciphertext);                       // result<secret>: the same 32 bytes
 * @endcode
 *
 * - The random bytes come from a source fit for keys (`posix/entropy.hpp`, a hardware generator), new ones each time.
 * - The algorithm is young. Use it together with an old one, so that breaking one of the two is not enough: put the
 *   secret and that of `x25519` (`key_exchange.hpp`) into one `hkdf`, with both public keys and the ciphertext. TLS and
 *   SSH do so.
 * - This does not tell who the other side is: see `key_exchange.hpp`.
 * - A ciphertext that was changed gives another secret and no error, as the standard has it: the first message under
 *   the derived key then does not open.
 *
 * @warning reloco has no code of its own for this: it does not compile without a `RELOCO_CRYPTO_*` macro for a library
 * that has it (see `digest.hpp`): OpenSSL 3.5, Botan 3.8 or libgcrypt 1.12, or later ones, or a wolfSSL built with
 * ML-KEM. The library is chosen by you and linked by you.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/crypto/pq_engine.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "secret.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"

#include <cstddef>

namespace reloco {

using ml_kem_shared_secret = secret<array<std::byte, detail::kem_secret_size>>;

namespace detail {

/** @brief The side that has the secret key; see `ml_kem.hpp`. It stays where it is made. */
template <kem_kind Kind> class kem_key {
  using engine = kem_engine<Kind>;
  static_assert(engine::available, "ML-KEM needs a crypto library that has it: see ml_kem.hpp");

public:
  static constexpr std::size_t seed_size = kem_seed_size;
  static constexpr std::size_t public_key_size = kem_public_size(Kind);
  static constexpr std::size_t ciphertext_size = kem_ciphertext_size(Kind);

  /** @brief With @p seed, of `seed_size` bytes (d and z of the standard), which is copied, and wiped at the end. */
  explicit kem_key(span<const std::byte> seed) noexcept {
    RELOCO_ASSERT(seed.size() == seed_size, "ml_kem: wrong size of seed");
    seed_.as_span().copy_from(seed);
  }
  kem_key(const kem_key &) = delete;
  kem_key &operator=(const kem_key &) = delete;
  ~kem_key() { secure_wipe(seed_); }

  /** @brief Writes the key for the other side, `public_key_size` bytes. `capacity_exceeded` if @p out is shorter, and
   * `unsupported_operation` if the library refuses. */
  [[nodiscard]] result<void> public_key(span<std::byte> out) noexcept {
    if (out.size() < public_key_size) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (!engine_.public_key(seed_.as_span(), out.first(public_key_size))) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return {};
  }
  /** @brief The secret that the sender made. `invalid_argument` if @p ciphertext has another size. */
  [[nodiscard]] result<ml_kem_shared_secret> decapsulate(span<const std::byte> ciphertext) noexcept {
    if (ciphertext.size() != ciphertext_size) {
      return reloco::unexpected(error::invalid_argument);
    }
    return ml_kem_shared_secret::try_init_with([&](array<std::byte, kem_secret_size> &out) noexcept -> result<void> {
      if (!engine_.decapsulate(seed_.as_span(), ciphertext, out.as_span())) {
        return reloco::unexpected(error::unsupported_operation);
      }
      return {};
    });
  }

private:
  engine engine_{};
  array<std::byte, seed_size> seed_{};
};

/** @brief The side that only has the public key; see `ml_kem.hpp`. It stays where it is made. */
template <kem_kind Kind> class kem_sender {
  using engine = kem_engine<Kind>;
  static_assert(engine::available, "ML-KEM needs a crypto library that has it: see ml_kem.hpp");

public:
  static constexpr std::size_t random_size = kem_random_size;
  static constexpr std::size_t public_key_size = kem_public_size(Kind);
  static constexpr std::size_t ciphertext_size = kem_ciphertext_size(Kind);

  kem_sender() noexcept = default;
  kem_sender(const kem_sender &) = delete;
  kem_sender &operator=(const kem_sender &) = delete;

  /**
   * @brief Makes a secret from @p random, `random_size` bytes that nobody else knows and that are used once, and writes
   * the `ciphertext_size` bytes for the owner of @p key. `invalid_argument` if that is no key or @p random has another
   * size, `capacity_exceeded` if @p ciphertext is too short.
   */
  [[nodiscard]] result<ml_kem_shared_secret> encapsulate(span<const std::byte> key, span<const std::byte> random,
                                                         span<std::byte> ciphertext) noexcept {
    if (key.size() != public_key_size || random.size() != random_size) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (ciphertext.size() < ciphertext_size) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return ml_kem_shared_secret::try_init_with([&](array<std::byte, kem_secret_size> &out) noexcept -> result<void> {
      if (!engine_.encapsulate(key, random, ciphertext.first(ciphertext_size), out.as_span())) {
        return reloco::unexpected(error::invalid_argument);
      }
      return {};
    });
  }

private:
  engine engine_{};
};

} // namespace detail

using ml_kem_512_key = detail::kem_key<detail::kem_kind::ml_kem_512>;
using ml_kem_512_sender = detail::kem_sender<detail::kem_kind::ml_kem_512>;
using ml_kem_768_key = detail::kem_key<detail::kem_kind::ml_kem_768>;
using ml_kem_768_sender = detail::kem_sender<detail::kem_kind::ml_kem_768>;
using ml_kem_1024_key = detail::kem_key<detail::kem_kind::ml_kem_1024>;
using ml_kem_1024_sender = detail::kem_sender<detail::kem_kind::ml_kem_1024>;

/** @brief Whether the chosen library has ML-KEM, for code that can do without. */
inline constexpr bool can_use_ml_kem = detail::kem_engine<detail::kem_kind::ml_kem_768>::available;

} // namespace reloco
