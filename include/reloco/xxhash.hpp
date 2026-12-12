// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xxhash.hpp
 * @brief `reloco::xxh64_hasher`: XXH64 (Yann Collet's xxHash, 64-bit), a fast non-cryptographic hash.
 *
 * XXH64 hashes long inputs several times faster than FNV-1a, processing 32 bytes per step, and its output matches
 * the reference implementation bit for bit, so it suits checksums of files, network messages and cache keys that
 * other tools also compute. It has a seed but no secret: it does not protect hash tables against crafted keys (use
 * `siphash.hpp` for that).
 *
 * `xxh64_hasher` implements the reloco hasher interface (`hash.hpp`) and accepts input in any number of pieces;
 * `xxh64(bytes, seed)` hashes one buffer. Integers written with `write_u16`..`write_u64` are fed least significant
 * byte first.
 *
 * @code
 * std::uint64_t h = reloco::xxh64(reloco::as_bytes(payload));
 * @endcode
 */

#include "array.hpp"
#include "hash.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief Streaming XXH64. */
class xxh64_hasher {
public:
  explicit constexpr xxh64_hasher(std::uint64_t seed = 0) noexcept
      : seed_(seed), v1_(seed + P1 + P2), v2_(seed + P2), v3_(seed), v4_(seed - P1) {}

  constexpr void write(span<const std::byte> bytes) noexcept {
    const std::size_t n = bytes.size();
    std::size_t i = 0;
    for (; buffered_ != 0 && i < n; ++i)
      write_u8(static_cast<std::uint8_t>(bytes[i]));
    // Whole 32-byte stripes straight from the input.
    for (; i + 32 <= n; i += 32) {
      v1_ = round(v1_, load64(bytes, i));
      v2_ = round(v2_, load64(bytes, i + 8));
      v3_ = round(v3_, load64(bytes, i + 16));
      v4_ = round(v4_, load64(bytes, i + 24));
      total_ += 32;
    }
    for (; i < n; ++i)
      write_u8(static_cast<std::uint8_t>(bytes[i]));
  }
  constexpr void write_u8(std::uint8_t v) noexcept {
    buffer_[buffered_++] = v;
    ++total_;
    if (buffered_ == 32) {
      v1_ = round(v1_, read64(0));
      v2_ = round(v2_, read64(8));
      v3_ = round(v3_, read64(16));
      v4_ = round(v4_, read64(24));
      buffered_ = 0;
    }
  }
  constexpr void write_u16(std::uint16_t v) noexcept { write_le(v, 2); }
  constexpr void write_u32(std::uint32_t v) noexcept { write_le(v, 4); }
  constexpr void write_u64(std::uint64_t v) noexcept { write_le(v, 8); }

  [[nodiscard]] constexpr std::uint64_t finish() const noexcept {
    std::uint64_t h = 0;
    if (total_ >= 32) {
      h = rotl(v1_, 1) + rotl(v2_, 7) + rotl(v3_, 12) + rotl(v4_, 18);
      h = merge(h, v1_);
      h = merge(h, v2_);
      h = merge(h, v3_);
      h = merge(h, v4_);
    } else {
      h = seed_ + P5;
    }
    h += total_;
    std::size_t i = 0;
    for (; i + 8 <= buffered_; i += 8) {
      h ^= round(0, read64(i));
      h = rotl(h, 27) * P1 + P4;
    }
    if (i + 4 <= buffered_) {
      h ^= static_cast<std::uint64_t>(read32(i)) * P1;
      h = rotl(h, 23) * P2 + P3;
      i += 4;
    }
    for (; i < buffered_; ++i) {
      h ^= buffer_[i] * P5;
      h = rotl(h, 11) * P1;
    }
    h ^= h >> 33U;
    h *= P2;
    h ^= h >> 29U;
    h *= P3;
    h ^= h >> 32U;
    return h;
  }

private:
  static constexpr std::uint64_t P1 = 0x9E3779B185EBCA87ULL;
  static constexpr std::uint64_t P2 = 0xC2B2AE3D27D4EB4FULL;
  static constexpr std::uint64_t P3 = 0x165667B19E3779F9ULL;
  static constexpr std::uint64_t P4 = 0x85EBCA77C2B2AE63ULL;
  static constexpr std::uint64_t P5 = 0x27D4EB2F165667C5ULL;

  static constexpr std::uint64_t rotl(std::uint64_t x, unsigned r) noexcept { return (x << r) | (x >> (64U - r)); }
  static constexpr std::uint64_t round(std::uint64_t acc, std::uint64_t input) noexcept {
    acc += input * P2;
    acc = rotl(acc, 31);
    return acc * P1;
  }
  static constexpr std::uint64_t merge(std::uint64_t acc, std::uint64_t value) noexcept {
    acc ^= round(0, value);
    return acc * P1 + P4;
  }

  static constexpr std::uint64_t load64(span<const std::byte> bytes, std::size_t at) noexcept {
    std::uint64_t v = 0;
    for (std::size_t b = 0; b < 8; ++b)
      v |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(bytes[at + b])) << (8U * b);
    return v;
  }
  [[nodiscard]] constexpr std::uint64_t read64(std::size_t at) const noexcept {
    std::uint64_t v = 0;
    for (std::size_t b = 0; b < 8; ++b)
      v |= static_cast<std::uint64_t>(buffer_[at + b]) << (8U * b);
    return v;
  }
  [[nodiscard]] constexpr std::uint32_t read32(std::size_t at) const noexcept {
    std::uint32_t v = 0;
    for (std::size_t b = 0; b < 4; ++b)
      v |= static_cast<std::uint32_t>(static_cast<std::uint32_t>(buffer_[at + b]) << (8U * b));
    return v;
  }
  constexpr void write_le(std::uint64_t v, unsigned bytes) noexcept {
    for (unsigned i = 0; i < bytes; ++i)
      write_u8(static_cast<std::uint8_t>((v >> (8U * i)) & 0xFFU));
  }

  std::uint64_t seed_;
  std::uint64_t v1_, v2_, v3_, v4_;
  std::uint64_t total_ = 0;
  array<std::uint8_t, 32> buffer_{};
  std::size_t buffered_ = 0;
};

/** @brief XXH64 of @p bytes with @p seed, the same value as the reference `XXH64(data, len, seed)`. */
[[nodiscard]] constexpr std::uint64_t xxh64(span<const std::byte> bytes, std::uint64_t seed = 0) noexcept {
  xxh64_hasher h(seed);
  h.write(bytes);
  return h.finish();
}

} // namespace reloco
