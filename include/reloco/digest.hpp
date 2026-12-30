// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file digest.hpp
 * @brief SHA-256, SHA-384, SHA-512 and SHA-1 hashes, and HMAC with them, by the crypto library of your choice or by
 * reloco itself.
 *
 * @code
 * auto hash = reloco::sha256(bytes);                       // result<sha256_digest>, an array of 32 bytes
 * auto tag = reloco::hmac_sha256(key, bytes);
 *
 * reloco::sha256_hasher h;                                 // or hmac_sha256_hasher h(key): piece by piece
 * h.update(first).update(second);
 * auto same = h.finish();                                  // an error of any call before shows here
 * @endcode
 *
 * Compare a tag with `ct_eq` (`constant_time.hpp`), not with `==`, which tells an attacker how much of a guess is
 * right. SHA-1 is broken: use it only where a protocol asks for it, as WebSocket does.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback.
 *
 * reloco brings no crypto library with it and never looks for one. To use the one your program has, define its macro,
 * the same in the whole program, and link it yourself:
 *
 * | Macro                          | Library                                                    |
 * |--------------------------------|------------------------------------------------------------|
 * | `RELOCO_CRYPTO_OPENSSL`        | OpenSSL 1.1.1 or later, LibreSSL, BoringSSL, AWS-LC        |
 * | `RELOCO_CRYPTO_MBEDTLS`        | Mbed TLS 3 or later, or another PSA Crypto API             |
 * | `RELOCO_CRYPTO_MBEDTLS_DIRECT` | Mbed TLS 2 or 3 by its own functions, without PSA          |
 * | `RELOCO_CRYPTO_BOTAN`          | Botan 2 or 3 (its C interface)                             |
 * | `RELOCO_CRYPTO_WOLFSSL`        | wolfSSL                                                    |
 * | `RELOCO_CRYPTO_GCRYPT`         | libgcrypt                                                  |
 * | `RELOCO_CRYPTO_CNG`            | Windows CNG (`bcrypt`)                                     |
 * | `RELOCO_CRYPTO_COMMONCRYPTO`   | CommonCrypto, in the system library of Apple's systems     |
 * | `RELOCO_CRYPTO_CUSTOM_HEADER`  | anything else, such as a kernel's crypto API or a hardware |
 * |                                | unit: the name of a header that defines                    |
 * |                                | `reloco::crypto_custom_engine`, a class as described in    |
 * |                                | `detail/crypto/engine.hpp`, and for `aead.hpp`             |
 * |                                | `crypto_custom_aead_engine` (`aead_engine.hpp`), and for   |
 * |                                | `signature.hpp` and `key_exchange.hpp`                     |
 * |                                | `crypto_custom_pk_engine` (`pk_engine.hpp`), and for       |
 * |                                | `password.hpp` `crypto_custom_kdf_engine`                  |
 * |                                | (`kdf_engine.hpp`), and for `ml_kem.hpp` and `ml_dsa.hpp`  |
 * |                                | those of `pq_engine.hpp`, and for `xts.hpp`                |
 * |                                | `crypto_custom_xts_engine` (`xts_engine.hpp`)              |
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/crypto/engine.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <type_traits>

namespace reloco {

using sha1_digest = array<std::byte, 20>;
using sha256_digest = array<std::byte, 32>;
using sha384_digest = array<std::byte, 48>;
using sha512_digest = array<std::byte, 64>;

namespace detail {

/** @brief A hash or an HMAC computed piece by piece. It stays where it is made. */
template <hash_kind Kind, bool Keyed> class hasher {
public:
  using digest_type = array<std::byte, hash_size(Kind)>;

  template <bool K = Keyed, std::enable_if_t<!K, int> = 0> hasher() noexcept : ok_(engine_.begin(Kind)) {}
  /** @brief An HMAC with @p key, which is copied. Keys longer than 64 bytes, or 128 for SHA-384 and SHA-512, are hashed
   * first, as HMAC asks. */
  template <bool K = Keyed, std::enable_if_t<K, int> = 0> explicit hasher(span<const std::byte> key) noexcept {
    // Some libraries refuse an empty key. A zero byte is the same key: HMAC fills it up with zeros.
    const array<std::byte, 1> zero{};
    ok_ = key.size() <= max_hash_piece && engine_.begin_keyed(Kind, key.empty() ? zero.as_span() : key);
  }
  hasher(const hasher &) = delete;
  hasher &operator=(const hasher &) = delete;
  ~hasher() = default;

  /** @brief Adds @p data to what is hashed. Not after `finish`. */
  hasher &update(span<const std::byte> data) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!finished_, "digest: update after finish");
    while (ok_ && !data.empty()) {
      const std::size_t n = std::min(data.size(), max_hash_piece);
      ok_ = engine_.update(data.first(n));
      data = data.subspan(n);
    }
    return *this;
  }
  hasher &update(string_view text) & noexcept RELOCO_LIFETIMEBOUND { return update(text.as_bytes()); }

  /** @brief The digest, once. `unsupported_operation` if the library failed or refuses this algorithm. */
  [[nodiscard]] result<digest_type> finish() & noexcept {
    RELOCO_ASSERT(!finished_, "digest: finished twice");
    finished_ = true;
    digest_type out{};
    if (!ok_ || !engine_.finish(out.as_span())) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return out;
  }

private:
  hash_engine_for<Kind> engine_{};
  bool ok_{false};
  bool finished_{false};
};

} // namespace detail

using sha256_hasher = detail::hasher<detail::hash_kind::sha256, false>;
using sha384_hasher = detail::hasher<detail::hash_kind::sha384, false>;
using sha512_hasher = detail::hasher<detail::hash_kind::sha512, false>;
using sha1_hasher = detail::hasher<detail::hash_kind::sha1, false>;
using hmac_sha256_hasher = detail::hasher<detail::hash_kind::sha256, true>;
using hmac_sha384_hasher = detail::hasher<detail::hash_kind::sha384, true>;
using hmac_sha512_hasher = detail::hasher<detail::hash_kind::sha512, true>;
using hmac_sha1_hasher = detail::hasher<detail::hash_kind::sha1, true>;

[[nodiscard]] inline result<sha256_digest> sha256(span<const std::byte> data) noexcept {
  sha256_hasher h;
  return h.update(data).finish();
}
[[nodiscard]] inline result<sha384_digest> sha384(span<const std::byte> data) noexcept {
  sha384_hasher h;
  return h.update(data).finish();
}
[[nodiscard]] inline result<sha512_digest> sha512(span<const std::byte> data) noexcept {
  sha512_hasher h;
  return h.update(data).finish();
}
/** @brief Broken: only where a protocol asks for it. */
[[nodiscard]] inline result<sha1_digest> sha1(span<const std::byte> data) noexcept {
  sha1_hasher h;
  return h.update(data).finish();
}
[[nodiscard]] inline result<sha256_digest> hmac_sha256(span<const std::byte> key, span<const std::byte> data) noexcept {
  hmac_sha256_hasher h(key);
  return h.update(data).finish();
}
[[nodiscard]] inline result<sha384_digest> hmac_sha384(span<const std::byte> key, span<const std::byte> data) noexcept {
  hmac_sha384_hasher h(key);
  return h.update(data).finish();
}
[[nodiscard]] inline result<sha512_digest> hmac_sha512(span<const std::byte> key, span<const std::byte> data) noexcept {
  hmac_sha512_hasher h(key);
  return h.update(data).finish();
}
[[nodiscard]] inline result<sha1_digest> hmac_sha1(span<const std::byte> key, span<const std::byte> data) noexcept {
  hmac_sha1_hasher h(key);
  return h.update(data).finish();
}

/** @brief The library in use, such as "OpenSSL"; "built-in" for none. */
[[nodiscard]] inline string_view crypto_library() noexcept { return string_view(detail::hash_engine::name); }

} // namespace reloco
