// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rsa_kind.hpp
 * @brief What the engines of `rsa.hpp` have in common. */

#include "../../array.hpp"
#include "../../lifetime.hpp"
#include "../../span.hpp"
#include "hash_kind.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief How a digest is made as long as the key. */
enum class rsa_padding : std::uint8_t {
  pkcs1, ///< RSASSA-PKCS1-v1_5: "RSA with SHA-256" and the like; `RS256` in JOSE.
  pss,   ///< RSASSA-PSS, with the same hash everywhere, and a salt as long as the digest; `PS256` in JOSE.
};

namespace detail {

inline constexpr std::size_t rsa_max_bytes = 512; // 4096 bits

/** @brief What an engine is asked. It was checked: the modulus is odd, does not begin with a zero, and has at most
 * `rsa_max_bytes` bytes, as many as the signature; the exponent has 1 to 4, and does not begin with a zero. */
struct RELOCO_POINTER rsa_question {
  span<const std::byte> modulus{};
  span<const std::byte> exponent{};
  rsa_padding padding{rsa_padding::pkcs1};
  hash_kind hash{hash_kind::sha256}; // not SHA-1
  span<const std::byte> digest{};
  span<const std::byte> signature{};
};

/** @brief The DER before a digest that PKCS #1 pads: which hash it is of. */
[[nodiscard]] constexpr array<std::uint8_t, 19> rsa_digest_head(hash_kind kind) noexcept {
  const auto size = static_cast<std::uint8_t>(hash_size(kind));
  const auto which = static_cast<std::uint8_t>(kind == hash_kind::sha256 ? 1 : kind == hash_kind::sha384 ? 2 : 3);
  return {0x30,  static_cast<std::uint8_t>(17 + size),
          0x30,  0x0D,
          0x06,  0x09,
          0x60,  0x86,
          0x48,  0x01,
          0x65,  0x03,
          0x04,  0x02,
          which, 0x05,
          0x00,  0x04,
          size};
}

/** @brief A key as DER, for libraries that take nothing else: `SEQUENCE { modulus, exponent }`. */
class rsa_key_der {
public:
  void set(span<const std::byte> modulus, span<const std::byte> exponent) noexcept {
    size_ = 0;
    const std::size_t content = number_size(modulus) + number_size(exponent);
    put(0x30);
    put_size(content);
    put_number(modulus);
    put_number(exponent);
  }
  [[nodiscard]] span<const std::byte> bytes() const noexcept RELOCO_LIFETIMEBOUND {
    return out_.as_span().first(size_);
  }

private:
  [[nodiscard]] static std::size_t content_size(span<const std::byte> v) noexcept {
    return v.size() + ((v[0] & std::byte{0x80}) != std::byte{0} ? 1U : 0U); // or else it were negative
  }
  [[nodiscard]] static std::size_t number_size(span<const std::byte> v) noexcept {
    const std::size_t n = content_size(v);
    return 1U + (n < 128 ? 1U : n < 256 ? 2U : 3U) + n;
  }
  void put(std::size_t v) noexcept { out_[size_++] = static_cast<std::byte>(v & 0xFFU); }
  void put_size(std::size_t n) noexcept {
    if (n >= 256) {
      put(0x82);
      put(n >> 8U);
    } else if (n >= 128) {
      put(0x81);
    }
    put(n);
  }
  void put_number(span<const std::byte> v) noexcept {
    put(0x02);
    put_size(content_size(v));
    if (content_size(v) != v.size()) {
      put(0);
    }
    out_.as_span().subspan(size_, v.size()).copy_from(v);
    size_ += v.size();
  }

  array<std::byte, rsa_max_bytes + 16> out_{};
  std::size_t size_{0};
};

} // namespace detail
} // namespace reloco
