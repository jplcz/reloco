// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file hash.hpp
 * @brief Rust `Hash`/`Hasher`: hashing separated from the hash algorithm, with no dependency on `std::hash`.
 *
 * Why it exists: `std::hash<T>` fuses "which fields of `T` matter" with "how bytes are mixed" and returns only a
 * `std::size_t`, so changing the algorithm means rewriting every specialization. Rust splits the two: a type
 * describes *what* to feed (`hash_traits<T>::hash`), and a *hasher* decides *how* to mix it. Reloco follows that.
 *
 * ```cpp
 * #include <reloco/hash.hpp>
 *
 * std::uint64_t h = reloco::hash_one(std::uint32_t{42});                 // default hasher
 * std::uint64_t h2 = reloco::hash_one<reloco::fnv1a_hasher>(name_view);  // pick the algorithm
 *
 * reloco::flat_hash_map<std::uint32_t, int, reloco::hash<std::uint32_t>> map; // plug into the hash containers
 * ```
 *
 * Hashers: `fnv1a_hasher` (tiny, for small keys) and `mix_hasher` (a fast 64-bit multiply and xor-shift mixer, the
 * default) here, `xxh64_hasher` (fast on long inputs, matches the reference XXH64) in `xxhash.hpp`, and the keyed
 * `siphash13_hasher`/`siphash24_hasher` in `siphash.hpp`. The first three are deterministic across runs and
 * machines (integers are fed least significant byte first regardless of endianness), which is handy for tests but
 * means they are **not** resistant to deliberately crafted colliding keys (HashDoS, "hash denial of service"). If
 * keys come from an attacker, use SipHash with a secret random key (`hash_with` hashes with a keyed hasher). Any
 * class with the interface below works as a hasher.
 *
 * Hasher interface (all noexcept): `write(span<const std::byte>)`, `write_u8`, `write_u16`, `write_u32`,
 * `write_u64`, and `std::uint64_t finish() const`.
 *
 * Customizing a type: specialize `hash_traits<T>` with `template <typename H> static void hash(H &, const T &)`
 * that feeds the fields which take part in equality, in a fixed order.
 *
 * The existing hash containers still default to `std::hash`; pass `reloco::hash<Key>` explicitly to opt in.
 */

#include "array.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief Customization point: how a `T` feeds its hasher. Specialize for your own types. */
template <typename T, typename Enable = void> struct hash_traits;

/** @brief FNV-1a (Fowler-Noll-Vo): one xor and one multiply per byte; tiny and constexpr, best for short keys. */
class fnv1a_hasher {
public:
  constexpr fnv1a_hasher() noexcept = default;

  constexpr void write(span<const std::byte> bytes) noexcept {
    for (std::size_t i = 0; i < bytes.size(); ++i) {
      write_u8(static_cast<std::uint8_t>(bytes[i]));
    }
  }
  constexpr void write_u8(std::uint8_t v) noexcept { state_ = (state_ ^ v) * PRIME; }
  constexpr void write_u16(std::uint16_t v) noexcept { write_le(v, 2); }
  constexpr void write_u32(std::uint32_t v) noexcept { write_le(v, 4); }
  constexpr void write_u64(std::uint64_t v) noexcept { write_le(v, 8); }
  [[nodiscard]] constexpr std::uint64_t finish() const noexcept { return state_; }

private:
  static constexpr std::uint64_t OFFSET = 14695981039346656037ULL;
  static constexpr std::uint64_t PRIME = 1099511628211ULL;

  constexpr void write_le(std::uint64_t v, unsigned bytes) noexcept {
    for (unsigned i = 0; i < bytes; ++i) {
      write_u8(static_cast<std::uint8_t>((v >> (8U * i)) & 0xFFU));
    }
  }

  std::uint64_t state_ = OFFSET;
};

/** @brief Word-at-a-time multiply and xor-shift mixer with a final avalanche step; the default hasher. */
class mix_hasher {
public:
  constexpr mix_hasher() noexcept = default;

  constexpr void write(span<const std::byte> bytes) noexcept {
    std::size_t i = 0;
    for (; i + 8 <= bytes.size(); i += 8) {
      std::uint64_t word = 0;
      for (std::size_t b = 0; b < 8; ++b) {
        word |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(bytes[i + b])) << (8U * b);
      }
      write_u64(word);
    }
    for (; i < bytes.size(); ++i) {
      write_u8(static_cast<std::uint8_t>(bytes[i]));
    }
  }
  constexpr void write_u8(std::uint8_t v) noexcept { write_u64(v); }
  constexpr void write_u16(std::uint16_t v) noexcept { write_u64(v); }
  constexpr void write_u32(std::uint32_t v) noexcept { write_u64(v); }
  constexpr void write_u64(std::uint64_t v) noexcept {
    state_ = (state_ ^ v) * MULTIPLIER;
    state_ ^= state_ >> 32U;
  }
  [[nodiscard]] constexpr std::uint64_t finish() const noexcept {
    // MurmurHash3 64-bit finalizer: makes every input bit affect every output bit.
    std::uint64_t h = state_;
    h ^= h >> 33U;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33U;
    h *= 0xc4ceb9fe1a85ec53ULL;
    h ^= h >> 33U;
    return h;
  }

private:
  static constexpr std::uint64_t MULTIPLIER = 0x9e3779b97f4a7c15ULL;

  std::uint64_t state_ = 0x243f6a8885a308d3ULL;
};

namespace detail {
template <typename H, typename T, typename = void> struct is_hashable : std::false_type {};
template <typename H, typename T>
struct is_hashable<H, T, std::void_t<decltype(hash_traits<T>::hash(std::declval<H &>(), std::declval<const T &>()))>>
    : std::true_type {};

template <typename H, typename U> constexpr void write_unsigned(H &h, U v) noexcept {
  if constexpr (sizeof(U) == 1) {
    h.write_u8(static_cast<std::uint8_t>(v));
  } else if constexpr (sizeof(U) == 2) {
    h.write_u16(static_cast<std::uint16_t>(v));
  } else if constexpr (sizeof(U) == 4) {
    h.write_u32(static_cast<std::uint32_t>(v));
  } else {
    static_assert(sizeof(U) == 8, "hash_traits supports integers up to 64 bits");
    h.write_u64(static_cast<std::uint64_t>(v));
  }
}
} // namespace detail

/** @brief True when `T` can be fed to hasher `H`. */
template <typename T, typename H = mix_hasher> inline constexpr bool is_hashable_v = detail::is_hashable<H, T>::value;

/** @brief Feeds `value` to `hasher` using `hash_traits<T>`. */
template <typename H, typename T, std::enable_if_t<is_hashable_v<T, H>, int> = 0>
constexpr void hash_value(H &hasher, const T &value) noexcept {
  hash_traits<T>::hash(hasher, value);
}

/** @brief Integers (including `bool`) and enums (so `ordering` too). */
template <typename T> struct hash_traits<T, std::enable_if_t<std::is_integral_v<T> || std::is_enum_v<T>>> {
  template <typename H> static constexpr void hash(H &h, const T &v) noexcept {
    if constexpr (std::is_enum_v<T>) {
      detail::write_unsigned(h, static_cast<std::make_unsigned_t<std::underlying_type_t<T>>>(v));
    } else if constexpr (std::is_same_v<T, bool>) {
      h.write_u8(v ? 1 : 0);
    } else {
      detail::write_unsigned(h, static_cast<std::make_unsigned_t<T>>(v));
    }
  }
};

/** @brief Text: length first (so "ab","c" differs from "a","bc"), then the bytes. */
template <typename CharT, typename TraitsT> struct hash_traits<basic_string_view<CharT, TraitsT>> {
  template <typename H> static void hash(H &h, const basic_string_view<CharT, TraitsT> &v) noexcept {
    h.write_u64(v.size());
    h.write(span<const CharT>(v.data(), v.size()).as_bytes());
  }
};

/** @brief Sequences hash their length, then each element. */
template <typename T> struct hash_traits<span<T>, std::enable_if_t<is_hashable_v<std::remove_cv_t<T>>>> {
  template <typename H> static constexpr void hash(H &h, const span<T> &v) noexcept {
    h.write_u64(v.size());
    for (std::size_t i = 0; i < v.size(); ++i) {
      hash_traits<std::remove_cv_t<T>>::hash(h, v[i]);
    }
  }
};

template <typename T, std::size_t N> struct hash_traits<array<T, N>, std::enable_if_t<is_hashable_v<T>>> {
  template <typename H> static constexpr void hash(H &h, const array<T, N> &v) noexcept {
    for (std::size_t i = 0; i < N; ++i) {
      hash_traits<T>::hash(h, v[i]);
    }
  }
};

/** @brief `optional` hashes a presence flag, then the value if present. */
template <typename T> struct hash_traits<optional<T>, std::enable_if_t<is_hashable_v<T>>> {
  template <typename H> static constexpr void hash(H &h, const optional<T> &v) noexcept {
    h.write_u8(v.has_value() ? 1 : 0);
    if (v.has_value()) {
      hash_traits<T>::hash(h, *v);
    }
  }
};

/** @brief Rust `BuildHasher::hash_one`: hashes a single value with a fresh hasher of type `H`. */
template <typename H = mix_hasher, typename T, std::enable_if_t<is_hashable_v<T, H>, int> = 0>
[[nodiscard]] constexpr std::uint64_t hash_one(const T &value) noexcept {
  H hasher;
  hash_traits<T>::hash(hasher, value);
  return hasher.finish();
}

/**
 * @brief Hashes a single value with the given hasher, which may carry state such as a key or seed:
 * `hash_with(siphash13_hasher(key), value)`.
 */
template <typename H, typename T, std::enable_if_t<is_hashable_v<T, H>, int> = 0>
[[nodiscard]] constexpr std::uint64_t hash_with(H hasher, const T &value) noexcept {
  hash_traits<T>::hash(hasher, value);
  return hasher.finish();
}

/** @brief `std::hash`-shaped functor for the hash containers: `flat_hash_map<K, V, reloco::hash<K>>`. */
template <typename T, typename H = mix_hasher> struct hash {
  static_assert(is_hashable_v<T, H>, "no hash_traits<T> for this type; specialize reloco::hash_traits");
  [[nodiscard]] constexpr std::size_t operator()(const T &value) const noexcept {
    return static_cast<std::size_t>(hash_one<H>(value));
  }
};

} // namespace reloco
