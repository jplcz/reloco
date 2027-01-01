// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file key_exchange.hpp
 * @brief X25519 (RFC 7748), and ECDH with P-256 and P-384 (SP 800-56A): two sides that only know each other's public
 * keys get the same secret, by the crypto library.
 *
 * @code
 * reloco::x25519 me(secret);                              // 32 random bytes, for this connection only
 * auto mine = me.public_key();                            // send it, and get theirs
 * auto shared = me.agree(theirs);                         // result<secret<array<std::byte, 32>>>
 *
 * // never use it as it is: derive a key for each direction, from the secret and both public keys
 * (void)reloco::hkdf_sha256(both_keys, shared->expose().as_span(), "my protocol, client to server", key);
 * @endcode
 *
 * `ecdh_p256` and `ecdh_p384` are used in the same way, for protocols that want these curves, such as Bluetooth. Their
 * secret has 32 or 48 bytes, and a public key is a point as in `signature.hpp`: 4, x and y.
 *
 * This alone does not tell who the other side is: anybody between the two can exchange keys with each. Sign the public
 * keys (`signature.hpp`), mix in a secret that both know already, or use a finished protocol such as TLS
 * (`io/tls.hpp`).
 *
 * The secret comes from a source fit for keys (`posix/entropy.hpp`, a hardware generator). With a new one for each
 * connection, stolen keys do not open what was sent before.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback.
 *
 * The library is chosen as for `digest.hpp`, whose table has the macros. It does not compile with
 * `RELOCO_CRYPTO_CNG`, `RELOCO_CRYPTO_COMMONCRYPTO` or a library built without the curve; and reloco's own code has
 * X25519 only.
 */

#include "array.hpp"
#include "constant_time.hpp"
#include "detail/assert.hpp"
#include "detail/crypto/pk_engine.hpp"
#include "detail/crypto/pk_secret.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "secret.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

using x25519_public_key = array<std::byte, detail::pk_public_size(detail::pk_kind::x25519)>;
using x25519_shared_secret = secret<array<std::byte, 32>>;

/** @brief A secret key for one or more exchanges. It stays where it is made. */
class x25519 {
  using engine = detail::pk_engine<detail::pk_kind::x25519>;
  static_assert(engine::signs, "the crypto library that was chosen has no X25519 (see key_exchange.hpp)");

public:
  static constexpr std::size_t secret_size = detail::pk_secret_size(detail::pk_kind::x25519);

  /** @brief With @p secret, of `secret_size` bytes, which is copied, and wiped at the end. */
  explicit x25519(span<const std::byte> secret) noexcept {
    RELOCO_ASSERT(secret.size() == secret_size, "x25519: wrong size of key");
    secret_.as_span().copy_from(secret);
    secret_[0] &= std::byte{0xF8}; // as the RFC has it, for the libraries that want it done
    secret_[31] = (secret_[31] & std::byte{0x7F}) | std::byte{0x40};
  }
  x25519(const x25519 &) = delete;
  x25519 &operator=(const x25519 &) = delete;
  ~x25519() { secure_wipe(secret_); }

  /** @brief The key for the other side. `unsupported_operation` if the library refuses. */
  [[nodiscard]] result<x25519_public_key> public_key() noexcept {
    x25519_public_key base{};
    base[0] = std::byte{9};
    x25519_public_key out{};
    if (!engine_.agree(secret_.as_span(), base.as_span(), out.as_span())) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return out;
  }
  /** @brief What the other side gets with its secret and our public key. `security_violation` if @p theirs is one of
   * the few keys that give the same for every secret. */
  [[nodiscard]] result<x25519_shared_secret> agree(const x25519_public_key &theirs) noexcept {
    x25519_shared_secret out;
    auto &bytes = out.expose_mut();
    if (!engine_.agree(secret_.as_span(), theirs.as_span(), bytes.as_span())) {
      return reloco::unexpected(error::security_violation);
    }
    std::uint64_t any = 0;
    for (const std::byte b : bytes) {
      any |= std::to_integer<std::uint64_t>(b);
    }
    if (ct_bool::is_zero(any).declassify()) {
      return reloco::unexpected(error::security_violation);
    }
    return out;
  }

private:
  engine engine_{};
  array<std::byte, secret_size> secret_{};
};

namespace detail {

/** @brief See `ecdh_p256`. */
template <pk_kind Kind> class ecdh {
  static_assert(
      is_ecdsa(Kind) && pk_engine<Kind>::signs,
      "ECDH with this curve needs a crypto library that has it: define one of the RELOCO_CRYPTO_* macros (see "
      "key_exchange.hpp and digest.hpp)");

public:
  static constexpr std::size_t secret_size = pk_secret_size(Kind);
  using public_key_type = array<std::byte, pk_public_size(Kind)>;
  using shared_secret_type = secret<array<std::byte, secret_size>>;

  /** @brief With @p secret, of `secret_size` bytes, which is copied, and wiped at the end. A few numbers, which random
   * ones never hit in practice, are not keys: both functions then give `invalid_argument`. */
  explicit ecdh(span<const std::byte> secret) noexcept {
    RELOCO_ASSERT(secret.size() == secret_size, "ecdh: wrong size of key");
    secret_.as_span().copy_from(secret);
    good_ = is_pk_secret<Kind>(secret);
  }
  ecdh(const ecdh &) = delete;
  ecdh &operator=(const ecdh &) = delete;
  ~ecdh() { secure_wipe(secret_); }

  /** @brief The key for the other side. `unsupported_operation` if the library refuses. */
  [[nodiscard]] result<public_key_type> public_key() noexcept {
    if (!good_) {
      return reloco::unexpected(error::invalid_argument);
    }
    public_key_type out{};
    if (!engine_.public_key(secret_.as_span(), out.as_span())) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return out;
  }
  /** @brief What the other side gets with its secret and our public key: the x of a point, whose highest byte is the
   * first. `security_violation` if @p theirs is not on the curve. */
  [[nodiscard]] result<shared_secret_type> agree(const public_key_type &theirs) noexcept {
    if (!good_) {
      return reloco::unexpected(error::invalid_argument);
    }
    shared_secret_type out;
    auto &bytes = out.expose_mut();
    if (theirs[0] != std::byte{4} || !engine_.agree(secret_.as_span(), theirs.as_span(), bytes.as_span())) {
      return reloco::unexpected(error::security_violation);
    }
    return out;
  }

private:
  pk_engine<Kind> engine_{};
  array<std::byte, secret_size> secret_{};
  bool good_{false};
};

} // namespace detail

/** @brief ECDH with P-256: a secret key for one or more exchanges. It stays where it is made. */
using ecdh_p256 = detail::ecdh<detail::pk_kind::ecdsa_p256>;
/** @brief The same with P-384. */
using ecdh_p384 = detail::ecdh<detail::pk_kind::ecdsa_p384>;

} // namespace reloco
