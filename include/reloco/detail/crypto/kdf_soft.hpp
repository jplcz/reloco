// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kdf_soft.hpp
 * @brief PBKDF2 (RFC 8018) and scrypt (RFC 7914) in plain C++: the engine of `password.hpp` where no crypto library is
 * chosen.
 *
 * @warning This code is NOT meant for security. Nobody reviewed it, and it is not hardened against side channels or
 * faults; it is also slower than others, which helps an attacker. It is there for tests, for bringing up a system, and
 * for uses where nothing depends on it being secure. A product must use a proper crypto library instead of this
 * fallback: define one of the `RELOCO_CRYPTO_*` macros (see `digest.hpp`).
 */

#include "../../array.hpp"
#include "../../secure_wipe.hpp"
#include "../../span.hpp"
#include "../compat.hpp"
#include "kdf_parameters.hpp"
#include "soft_hash.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class soft_kdf_engine {
public:
  static constexpr const char *name = "reloco";
  static constexpr bool has_scrypt = true;
  static constexpr bool needs_work = true;

  [[nodiscard]] RELOCO_NOINLINE static bool pbkdf2_sha256(span<const std::byte> password, span<const std::byte> salt,
                                                          std::uint32_t iterations, span<std::byte> out) noexcept {
    array<std::byte, 32> last{};
    array<std::byte, 32> before{};
    std::uint32_t number = 0;
    while (!out.empty()) {
      ++number;
      const span<std::byte> to = out.first(std::min(out.size(), last.size()));
      array<std::byte, 4> index{};
      for (unsigned i = 0; i < 4; ++i) {
        index[i] = static_cast<std::byte>(number >> (24U - 8U * i) & 0xFFU);
      }
      if (!hmac(password, salt, index.as_span(), last)) {
        return false;
      }
      to.copy_from(last.as_span().first(to.size()));
      for (std::uint32_t i = 1; i < iterations; ++i) {
        before = last;
        if (!hmac(password, before.as_span(), {}, last)) {
          return false;
        }
        for (std::size_t k = 0; k < to.size(); ++k) {
          to[k] ^= last[k];
        }
      }
      out = out.subspan(to.size());
    }
    secure_wipe(last);
    secure_wipe(before);
    return true;
  }

  /** @brief @p work has 128 * r * (n + p + 2) bytes: the blocks, the table, and two blocks to compute in. */
  [[nodiscard]] RELOCO_NOINLINE static bool scrypt(span<const std::byte> password, span<const std::byte> salt,
                                                   const scrypt_parameters &p, span<std::byte> out,
                                                   span<std::byte> work) noexcept {
    const std::size_t block = std::size_t{128} * p.r;
    const auto n = static_cast<std::size_t>(p.n);
    const span<std::byte> blocks = work.first_chunks(p.p, block);
    const span<std::byte> x = work.subspan(blocks.size(), block);
    const span<std::byte> y = work.subspan(blocks.size() + block, block);
    const span<std::byte> table = work.subspan(blocks.size()).skip_chunks(2, block).first_chunks(n, block);
    bool ok = pbkdf2_sha256(password, salt, 1, blocks);
    for (std::size_t i = 0; ok && i < p.p; ++i) {
      mix(blocks.nth_chunk(i, block), x, y, table, n);
    }
    ok = ok && pbkdf2_sha256(password, blocks, 1, out);
    secure_wipe(work);
    return ok;
  }

private:
  using words = array<std::uint32_t, 16>;

  [[nodiscard]] RELOCO_NOINLINE static bool hmac(span<const std::byte> key, span<const std::byte> a,
                                                 span<const std::byte> b, array<std::byte, 32> &out) noexcept {
    const array<std::byte, 1> zero{};
    soft_engine h;
    return h.begin_keyed(hash_kind::sha256, key.empty() ? zero.as_span() : key) && (a.empty() || h.update(a)) &&
           (b.empty() || h.update(b)) && h.finish(out.as_span());
  }

  static void mix(span<std::byte> b, span<std::byte> x, span<std::byte> y, span<std::byte> table,
                  std::size_t n) noexcept {
    x.copy_from(b);
    for (std::size_t i = 0; i < n; ++i) {
      table.subspan(i * x.size(), x.size()).copy_from(x);
      mix_block(x, y);
      x.copy_from(y);
    }
    for (std::size_t i = 0; i < n; ++i) {
      std::size_t j = 0; // the last 64 bytes as a number, of which only the low bits count
      for (std::size_t k = 0; k < sizeof(j); ++k) {
        j |= k < 8 ? std::to_integer<std::size_t>(x[x.size() - 64 + k]) << (8U * k) : 0;
      }
      const span<const std::byte> from = table.nth_chunk(j & (n - 1), x.size());
      for (std::size_t k = 0; k < x.size(); ++k) {
        x[k] ^= from[k];
      }
      mix_block(x, y);
      x.copy_from(y);
    }
    b.copy_from(x);
  }

  /** From @p in, of 2 r pieces, to @p out: first the even ones, then the odd ones. */
  RELOCO_NOINLINE static void mix_block(span<const std::byte> in, span<std::byte> out) noexcept {
    const std::size_t pieces = in.size() / 64;
    words x{};
    add_to(x, in.last(64));
    for (std::size_t i = 0; i < pieces; ++i) {
      add_to(x, in.subspan(i * 64, 64));
      salsa(x);
      const span<std::byte> to = out.subspan((i / 2 + (i % 2) * (pieces / 2)) * 64, 64);
      for (std::size_t k = 0; k < 64; ++k) {
        to[k] = static_cast<std::byte>(x[k / 4] >> (8U * (k % 4)) & 0xFFU);
      }
    }
  }
  static void add_to(words &x, span<const std::byte> piece) noexcept {
    for (std::size_t k = 0; k < 64; ++k) {
      x[k / 4] ^= std::to_integer<std::uint32_t>(piece[k]) << (8U * (k % 4));
    }
  }
  static void quarter(words &x, std::size_t a, std::size_t b, std::size_t c, std::size_t d) noexcept {
    x[b] ^= rotate_left(x[a] + x[d], 7);
    x[c] ^= rotate_left(x[b] + x[a], 9);
    x[d] ^= rotate_left(x[c] + x[b], 13);
    x[a] ^= rotate_left(x[d] + x[c], 18);
  }
  RELOCO_NOINLINE static void salsa(words &all) noexcept {
    words x = all;
    for (int i = 0; i < 4; ++i) {
      quarter(x, 0, 4, 8, 12);
      quarter(x, 5, 9, 13, 1);
      quarter(x, 10, 14, 2, 6);
      quarter(x, 15, 3, 7, 11);
      quarter(x, 0, 1, 2, 3);
      quarter(x, 5, 6, 7, 4);
      quarter(x, 10, 11, 8, 9);
      quarter(x, 15, 12, 13, 14);
    }
    for (std::size_t i = 0; i < 16; ++i) {
      all[i] += x[i];
    }
  }
};

} // namespace reloco::detail
