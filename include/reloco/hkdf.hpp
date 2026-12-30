// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file hkdf.hpp
 * @brief Makes keys from a secret: HKDF with SHA-256 (RFC 5869).
 *
 * @code
 * // both sides have the same secret, from a key exchange or stored in the device
 * reloco::array<std::byte, 32> to_server;
 * reloco::array<std::byte, 32> to_client;
 * auto prk = reloco::hkdf_extract(salt, secret);                              // once
 * (void)reloco::hkdf_expand(*prk, "to server", to_server.as_span());          // then a key for each purpose
 * (void)reloco::hkdf_expand(*prk, "to client", to_client.as_span());
 * @endcode
 *
 * The secret has to be one that nobody can guess: for passwords, which people can, use a slow function made for them
 * (scrypt: `password.hpp`). The hash comes from the library chosen for `digest.hpp`.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback.
 */

#include "array.hpp"
#include "detail/compat.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>

namespace reloco {

/** @brief The key to expand, from a secret of any length. @p salt may be public or empty; a random one is better. */
[[nodiscard]] inline result<sha256_digest> hkdf_extract(span<const std::byte> salt,
                                                        span<const std::byte> secret) noexcept {
  return hmac_sha256(salt, secret);
}

namespace detail {
/** @brief block = HMAC(prk, block[0..used] | purpose | number) */
[[nodiscard]] RELOCO_NOINLINE inline result<void> hkdf_step(const sha256_digest &prk, sha256_digest &block,
                                                            std::size_t used, span<const std::byte> purpose,
                                                            unsigned number) noexcept {
  hmac_sha256_hasher h(prk.as_span());
  h.update(block.as_span().first(used)).update(purpose);
  const array<std::byte, 1> last{static_cast<std::byte>(number)};
  auto made = h.update(last.as_span()).finish();
  if (!made) {
    return reloco::unexpected(made.error());
  }
  block = *made;
  secure_wipe(*made);
  return {};
}
} // namespace detail

/** @brief Fills @p out, of at most 8160 bytes (`invalid_argument` if longer), from the result of `hkdf_extract`. A
 * different @p purpose gives an unrelated result. @p out is all zeros after an error. */
[[nodiscard]] inline result<void> hkdf_expand(const sha256_digest &prk, span<const std::byte> purpose,
                                              span<std::byte> out) noexcept {
  if (out.size() > saturating_product(255U, prk.size())) {
    return reloco::unexpected(error::invalid_argument);
  }
  sha256_digest block{};
  std::size_t used = 0; // of block, in the next hash: nothing the first time
  std::size_t at = 0;
  for (unsigned number = 1; at < out.size(); ++number) {
    if (auto r = detail::hkdf_step(prk, block, used, purpose, number); !r) {
      secure_wipe(block);
      secure_wipe(out);
      return r;
    }
    used = block.size();
    const std::size_t n = std::min(out.size() - at, block.size());
    out.subspan(at, n).copy_from(block.as_span().first(n));
    at += n;
  }
  secure_wipe(block);
  return {};
}
[[nodiscard]] inline result<void> hkdf_expand(const sha256_digest &prk, string_view purpose,
                                              span<std::byte> out) noexcept {
  return hkdf_expand(prk, purpose.as_bytes(), out);
}

/** @brief Both steps, for a single key. */
[[nodiscard]] inline result<void> hkdf_sha256(span<const std::byte> salt, span<const std::byte> secret,
                                              span<const std::byte> purpose, span<std::byte> out) noexcept {
  auto prk = hkdf_extract(salt, secret);
  if (!prk) {
    return reloco::unexpected(prk.error());
  }
  auto done = hkdf_expand(*prk, purpose, out);
  secure_wipe(*prk);
  return done;
}

} // namespace reloco
