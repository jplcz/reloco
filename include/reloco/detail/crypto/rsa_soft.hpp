// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rsa_soft.hpp
 * @brief Checking RSA signatures (RFC 8017) in plain C++: the engine of `rsa.hpp` where no crypto library is chosen.
 *
 * @warning This code is NOT meant for security. Nobody reviewed it, and it is not hardened against faults. It is there
 * for tests, for bringing up a system, and for uses where nothing depends on it being secure. A product must use a
 * proper crypto library instead of this fallback: define one of the `RELOCO_CRYPTO_*` macros (see `digest.hpp`).
 */

#include "../../array.hpp"
#include "../../big_uint.hpp"
#include "../../span.hpp"
#include "../compat.hpp"
#include "rsa_kind.hpp"
#include "soft_hash.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::detail {

class soft_rsa_engine {
public:
  static constexpr const char *name = "reloco";
  static constexpr bool verifies = true;

  soft_rsa_engine() noexcept = default;
  soft_rsa_engine(const soft_rsa_engine &) = delete;
  soft_rsa_engine &operator=(const soft_rsa_engine &) = delete;
  ~soft_rsa_engine() = default;

  [[nodiscard]] bool verify(const rsa_question &q) noexcept {
    if (!open(q)) {
      return false;
    }
    const span<std::byte> m = message_.as_span().first(q.modulus.size());
    return q.padding == rsa_padding::pss ? check_pss(q, m) : check_pkcs1(q, m);
  }

private:
  static constexpr std::size_t bits = 8 * rsa_max_bytes;

  /** @brief message = signature to the power of the exponent. */
  [[nodiscard]] bool open(const rsa_question &q) noexcept {
    if (!a_.read_be(q.modulus) || !mod_.set_modulus(a_) || !a_.read_be(q.signature) || a_ >= mod_.modulus()) {
      return false;
    }
    big_uint<32> exponent;
    if (!exponent.read_be(q.exponent)) {
      return false;
    }
    mod_.enter(a_, b_);
    mod_.power(b_, exponent, a_, c_);
    mod_.leave(a_, b_);
    return b_.write_be(message_.as_span().first(q.modulus.size())).has_value();
  }

  /** @brief 0, 1, 0xFF as often as needed, 0, and the digest with its head: compared whole, not parsed. */
  [[nodiscard]] static bool check_pkcs1(const rsa_question &q, span<const std::byte> m) noexcept {
    const auto head = rsa_digest_head(q.hash);
    const std::size_t end = head.size() + q.digest.size();
    if (m.size() < end + 11) {
      return false;
    }
    std::byte different = m[0] | (m[1] ^ std::byte{1}) | m[m.size() - end - 1];
    for (const std::byte b : m.subspan(2, m.size() - end - 3)) {
      different |= b ^ std::byte{0xFF};
    }
    const span<const std::byte> tail = m.last(end);
    for (std::size_t i = 0; i < end; ++i) {
      different |= tail[i] ^ (i < head.size() ? static_cast<std::byte>(head[i]) : q.digest[i - head.size()]);
    }
    return different == std::byte{0};
  }

  /** @brief The masked salt, its hash with the digest, and 0xBC. */
  [[nodiscard]] static bool check_pss(const rsa_question &q, span<std::byte> m) noexcept {
    const std::size_t n = q.digest.size();
    // The padding is one bit shorter than the modulus, so that it is always the smaller number.
    unsigned unused = 1;
    for (unsigned top = std::to_integer<unsigned>(q.modulus[0]); (top & 0x80U) == 0; top <<= 1U) {
      ++unused;
    }
    if (unused == 8) { // of a byte that is then not there
      if (m[0] != std::byte{0}) {
        return false;
      }
      m = m.subspan(1);
      unused = 0;
    }
    if (m.size() < 2 * n + 2 || m[m.size() - 1] != std::byte{0xBC}) {
      return false;
    }
    const span<std::byte> masked = m.first(m.size() - n - 1);
    const span<const std::byte> hash = m.subspan(masked.size(), n);
    const auto cut = static_cast<std::byte>(0xFFU >> unused);
    if ((masked[0] & ~cut) != std::byte{0}) {
      return false;
    }
    array<std::byte, 64> made{};
    const span<std::byte> piece = made.as_span().first(n);
    for (std::uint32_t number = 0; number * n < masked.size(); ++number) {
      const array<std::byte, 4> index{std::byte{0}, std::byte{0}, std::byte{0}, static_cast<std::byte>(number)};
      if (!hash_of(q.hash, hash, index.as_span(), {}, piece)) {
        return false;
      }
      const span<std::byte> to = masked.subspan(number * n);
      for (std::size_t i = 0; i < std::min(n, to.size()); ++i) {
        to[i] ^= piece[i];
      }
    }
    masked[0] &= cut;
    const span<const std::byte> salt = masked.last(n);
    std::byte different = masked[masked.size() - n - 1] ^ std::byte{1};
    for (const std::byte b : masked.first(masked.size() - n - 1)) {
      different |= b;
    }
    const array<std::byte, 8> zeros{};
    if (!hash_of(q.hash, zeros.as_span(), q.digest, salt, piece)) {
      return false;
    }
    for (std::size_t i = 0; i < n; ++i) {
      different |= piece[i] ^ hash[i];
    }
    return different == std::byte{0};
  }

  [[nodiscard]] RELOCO_NOINLINE static bool hash_of(hash_kind kind, span<const std::byte> a, span<const std::byte> b,
                                                    span<const std::byte> c, span<std::byte> out) noexcept {
    return kind == hash_kind::sha256 ? hash_with<soft_hash>(kind, a, b, c, out)
                                     : hash_with<soft_sha512>(kind, a, b, c, out);
  }
  template <typename Hash>
  [[nodiscard]] RELOCO_NOINLINE static bool hash_with(hash_kind kind, span<const std::byte> a, span<const std::byte> b,
                                                      span<const std::byte> c, span<std::byte> out) noexcept {
    Hash h;
    h.begin(kind);
    h.update(a);
    h.update(b);
    h.update(c);
    h.finish(out);
    return true;
  }

  montgomery<bits> mod_{};
  big_uint<bits> a_{};
  big_uint<bits> b_{};
  big_uint<bits> c_{};
  array<std::byte, rsa_max_bytes> message_{};
};

} // namespace reloco::detail
