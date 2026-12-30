// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file siphash.hpp
 * @brief SipHash (Aumasson and Bernstein): a keyed hash for tables whose keys come from untrusted input.
 *
 * Without the 128-bit key, an attacker cannot predict which inputs collide, so they cannot flood one bucket of a
 * hash table and turn its lookups linear ("hash denial of service"). That is why SipHash is the default hasher of
 * Rust, Python and several kernels. `siphash13_hasher` (one compression and three finalization rounds, what Rust
 * uses) is the faster choice for tables; `siphash24_hasher` is the original, more conservative variant.
 *
 * SipHash is a keyed pseudo-random function, not a cryptographic hash: do not use it for signatures or passwords.
 * Its protection needs a key the attacker does not know, so pick it randomly at startup from an OS source (reloco
 * has no entropy source of its own). A default-constructed hasher uses key 0: well mixed and deterministic, but
 * offering no protection.
 *
 * Both implement the reloco hasher interface (`hash.hpp`); integers are fed least significant byte first, so
 * results match across machines.
 *
 * reloco's hash containers default-construct their hash functor, so to give one a secret key, write a small
 * functor that builds the hasher from your process-wide key:
 * @code
 * reloco::siphash_key g_table_key; // filled from the OS at startup
 * struct name_hash {
 *   std::size_t operator()(reloco::string_view s) const noexcept {
 *     return static_cast<std::size_t>(reloco::hash_with(reloco::siphash13_hasher(g_table_key), s));
 *   }
 * };
 * reloco::flat_hash_map<reloco::string_view, int, name_hash> table;
 * @endcode
 */

#include "bit_ops.hpp"
#include "hash.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief The 128-bit SipHash key, as two 64-bit halves (`k0` holds key bytes 0..7, least significant first). */
struct siphash_key {
  std::uint64_t k0 = 0;
  std::uint64_t k1 = 0;
};

/** @brief SipHash-C-D with 64-bit output. */
template <unsigned CompressionRounds, unsigned FinalizationRounds> class basic_siphash_hasher {
  static_assert(CompressionRounds > 0 && FinalizationRounds > 0, "SipHash needs at least one round of each kind");

public:
  /** @brief Key 0: deterministic, no protection against crafted collisions. */
  constexpr basic_siphash_hasher() noexcept : basic_siphash_hasher(siphash_key{}) {}

  explicit constexpr basic_siphash_hasher(siphash_key key) noexcept
      : v0_(key.k0 ^ 0x736f6d6570736575ULL), v1_(key.k1 ^ 0x646f72616e646f6dULL), v2_(key.k0 ^ 0x6c7967656e657261ULL),
        v3_(key.k1 ^ 0x7465646279746573ULL) {}

  constexpr void write(span<const std::byte> bytes) noexcept {
    const std::size_t n = bytes.size();
    std::size_t i = 0;
    for (; length_ % 8U != 0 && i < n; ++i)
      write_u8(static_cast<std::uint8_t>(bytes[i]));
    // Whole 8-byte words straight from the input.
    for (; i + 8 <= n; i += 8) {
      std::uint64_t m = 0;
      for (std::size_t b = 0; b < 8; ++b)
        m |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(bytes[i + b])) << (8U * b);
      compress(m);
      length_ += 8;
    }
    for (; i < n; ++i)
      write_u8(static_cast<std::uint8_t>(bytes[i]));
  }
  constexpr void write_u8(std::uint8_t v) noexcept {
    tail_ |= static_cast<std::uint64_t>(v) << (8U * (length_ % 8U));
    ++length_;
    if (length_ % 8U == 0) {
      compress(tail_);
      tail_ = 0;
    }
  }
  constexpr void write_u16(std::uint16_t v) noexcept { write_le(v, 2); }
  constexpr void write_u32(std::uint32_t v) noexcept { write_le(v, 4); }
  constexpr void write_u64(std::uint64_t v) noexcept { write_le(v, 8); }

  [[nodiscard]] constexpr std::uint64_t finish() const noexcept {
    basic_siphash_hasher s = *this;
    const std::uint64_t b = (static_cast<std::uint64_t>(length_ & 0xFFU) << 56U) | tail_;
    s.v3_ ^= b;
    for (unsigned i = 0; i < CompressionRounds; ++i)
      s.round();
    s.v0_ ^= b;
    s.v2_ ^= 0xFFU;
    for (unsigned i = 0; i < FinalizationRounds; ++i)
      s.round();
    return s.v0_ ^ s.v1_ ^ s.v2_ ^ s.v3_;
  }

private:
  static constexpr std::uint64_t rotl(std::uint64_t x, unsigned r) noexcept { return reloco::rotate_left(x, r); }

  constexpr void round() noexcept {
    v0_ += v1_;
    v1_ = rotl(v1_, 13);
    v1_ ^= v0_;
    v0_ = rotl(v0_, 32);
    v2_ += v3_;
    v3_ = rotl(v3_, 16);
    v3_ ^= v2_;
    v0_ += v3_;
    v3_ = rotl(v3_, 21);
    v3_ ^= v0_;
    v2_ += v1_;
    v1_ = rotl(v1_, 17);
    v1_ ^= v2_;
    v2_ = rotl(v2_, 32);
  }

  constexpr void compress(std::uint64_t m) noexcept {
    v3_ ^= m;
    for (unsigned i = 0; i < CompressionRounds; ++i)
      round();
    v0_ ^= m;
  }

  constexpr void write_le(std::uint64_t v, unsigned bytes) noexcept {
    for (unsigned i = 0; i < bytes; ++i)
      write_u8(static_cast<std::uint8_t>((v >> (8U * i)) & 0xFFU));
  }

  std::uint64_t v0_, v1_, v2_, v3_;
  std::uint64_t tail_ = 0;   ///< Bytes of the current, incomplete 8-byte word.
  std::uint64_t length_ = 0; ///< Bytes fed so far.
};

/** @brief SipHash-1-3: the variant Rust's `HashMap` uses; the faster choice for hash tables. */
using siphash13_hasher = basic_siphash_hasher<1, 3>;
/** @brief SipHash-2-4: the original variant. */
using siphash24_hasher = basic_siphash_hasher<2, 4>;

} // namespace reloco
