// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ml_dsa.hpp
 * @brief ML-DSA (FIPS 204, once known as Dilithium): signatures that quantum computers do not forge, by the crypto
 * library of your choice.
 *
 * @code
 * reloco::ml_dsa_65_signer me(seed);                            // 32 random bytes
 * me.public_key(key);                                           // 1952 bytes, for the others
 * me.sign(message, signature);                                  // 3309 bytes
 *
 * reloco::ml_dsa_65_verifier them;
 * if (!them.verify(key, message, signature)) ...                // security_violation
 * @endcode
 *
 * - The seed comes from a source fit for keys (`posix/entropy.hpp`, a hardware generator).
 * - The library adds random bytes of its own to each signature. The context of the standard is empty; whatever says
 * what a message is for belongs into the message.
 * - The message has to be in memory. To sign something large, sign its digest and whatever says what it is.
 * - The algorithm is young. Where both sides can, take an old one too (`signature.hpp`), and ask for both signatures.
 *   For the first step of secure boot, `lms.hpp` relies on nothing but SHA-256.
 *
 * @warning reloco has no code of its own for this: it does not compile without a `RELOCO_CRYPTO_*` macro for a library
 * that has it (see `digest.hpp`): OpenSSL 3.5, Botan 3.8 or libgcrypt 1.12, or later ones. The library is
 * chosen by you and linked by you.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/crypto/pq_engine.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"

#include <cstddef>

namespace reloco {
namespace detail {

/** @brief A secret key that signs; see `ml_dsa.hpp`. It stays where it is made. */
template <ml_dsa_kind Kind> class ml_dsa_signer {
  using engine = ml_dsa_engine<Kind>;
  static_assert(engine::available, "ML-DSA needs a crypto library that has it: see ml_dsa.hpp");

public:
  static constexpr std::size_t seed_size = ml_dsa_seed_size;
  static constexpr std::size_t public_key_size = ml_dsa_public_size(Kind);
  static constexpr std::size_t signature_size = ml_dsa_signature_size(Kind);

  /** @brief With @p seed, of `seed_size` bytes, which is copied, and wiped at the end. */
  explicit ml_dsa_signer(span<const std::byte> seed) noexcept {
    RELOCO_ASSERT(seed.size() == seed_size, "ml_dsa: wrong size of seed");
    seed_.as_span().copy_from(seed);
  }
  ml_dsa_signer(const ml_dsa_signer &) = delete;
  ml_dsa_signer &operator=(const ml_dsa_signer &) = delete;
  ~ml_dsa_signer() { secure_wipe(seed_); }

  /** @brief Writes the key to verify with, `public_key_size` bytes. `capacity_exceeded` if @p out is shorter, and
   * `unsupported_operation` if the library refuses; so also below. */
  [[nodiscard]] result<void> public_key(span<std::byte> out) noexcept {
    if (out.size() < public_key_size) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (!engine_.public_key(seed_.as_span(), out.first(public_key_size))) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return {};
  }
  /** @brief Writes the `signature_size` bytes of a signature of @p message. */
  [[nodiscard]] result<void> sign(span<const std::byte> message, span<std::byte> out) noexcept {
    if (message.size() > pq_max_message) {
      return reloco::unexpected(error::message_too_large);
    }
    if (out.size() < signature_size) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (!engine_.sign(seed_.as_span(), message, out.first(signature_size))) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return {};
  }

private:
  engine engine_{};
  array<std::byte, seed_size> seed_{};
};

/** @brief Tells what the owner of a public key signed; see `ml_dsa.hpp`. It stays where it is made. */
template <ml_dsa_kind Kind> class ml_dsa_verifier {
  using engine = ml_dsa_engine<Kind>;
  static_assert(engine::available, "ML-DSA needs a crypto library that has it: see ml_dsa.hpp");

public:
  static constexpr std::size_t public_key_size = ml_dsa_public_size(Kind);
  static constexpr std::size_t signature_size = ml_dsa_signature_size(Kind);

  ml_dsa_verifier() noexcept = default;
  ml_dsa_verifier(const ml_dsa_verifier &) = delete;
  ml_dsa_verifier &operator=(const ml_dsa_verifier &) = delete;

  /** @brief `security_violation` unless @p signature is one of the owner of @p key for @p message; also if one of them
   * has a wrong size. */
  [[nodiscard]] result<void> verify(span<const std::byte> key, span<const std::byte> message,
                                    span<const std::byte> signature) noexcept {
    if (message.size() > pq_max_message) {
      return reloco::unexpected(error::message_too_large);
    }
    if (key.size() != public_key_size || signature.size() != signature_size ||
        !engine_.verify(key, message, signature)) {
      return reloco::unexpected(error::security_violation);
    }
    return {};
  }

private:
  engine engine_{};
};

} // namespace detail

using ml_dsa_44_signer = detail::ml_dsa_signer<detail::ml_dsa_kind::ml_dsa_44>;
using ml_dsa_44_verifier = detail::ml_dsa_verifier<detail::ml_dsa_kind::ml_dsa_44>;
using ml_dsa_65_signer = detail::ml_dsa_signer<detail::ml_dsa_kind::ml_dsa_65>;
using ml_dsa_65_verifier = detail::ml_dsa_verifier<detail::ml_dsa_kind::ml_dsa_65>;
using ml_dsa_87_signer = detail::ml_dsa_signer<detail::ml_dsa_kind::ml_dsa_87>;
using ml_dsa_87_verifier = detail::ml_dsa_verifier<detail::ml_dsa_kind::ml_dsa_87>;

/** @brief Whether the chosen library has ML-DSA, for code that can do without. */
inline constexpr bool can_use_ml_dsa = detail::ml_dsa_engine<detail::ml_dsa_kind::ml_dsa_65>::available;

} // namespace reloco
