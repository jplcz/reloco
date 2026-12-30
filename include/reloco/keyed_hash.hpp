// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file keyed_hash.hpp
 * @brief `keyed_hash<T>`: the hash functor for tables whose keys come from outside, such as names in a file or a
 * request.
 *
 * Whoever knows how a table hashes can choose thousands of keys that all land in one place, and each lookup then looks
 * at all of them. With a random key nobody can tell where a name goes. Rust's `HashMap` does the same by default.
 *
 * @code
 * reloco::flat_hash_map<reloco::string_view, int, reloco::keyed_hash<reloco::string_view>> table;
 * @endcode
 *
 * Every table keeps the key that it was made with, also when it is moved or cloned. The key is the program's
 * (`table_hash_key`): random where reloco has the system's random numbers (`posix/entropy.hpp`). In a kernel, on bare
 * metal and on Windows it is 0, which protects from nothing, until the program calls `set_table_hash_key` with random
 * numbers of its own.
 *
 * `intrusive_hash_table` makes a new functor for each lookup: with it, set the key before the first table is used.
 */

#include "hash.hpp"
#include "posix/entropy.hpp"
#include "siphash.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace reloco {

namespace detail {
// Loads and stores of words only: they need no library on small processors. Two threads that both make the first key
// may mix their words, which are all random. Every table has a copy of what it has read.
struct table_key_words {
  std::atomic<std::uint32_t> known{0};
  std::atomic<std::uint32_t> a{0}, b{0}, c{0}, d{0};

  void store(siphash_key key) noexcept {
    a.store(static_cast<std::uint32_t>(key.k0 & 0xFFFFFFFFU), std::memory_order_relaxed);
    b.store(static_cast<std::uint32_t>(key.k0 >> 32U), std::memory_order_relaxed);
    c.store(static_cast<std::uint32_t>(key.k1 & 0xFFFFFFFFU), std::memory_order_relaxed);
    d.store(static_cast<std::uint32_t>(key.k1 >> 32U), std::memory_order_relaxed);
    known.store(1, std::memory_order_release);
  }
  [[nodiscard]] siphash_key load() const noexcept {
    return {a.load(std::memory_order_relaxed) | std::uint64_t{b.load(std::memory_order_relaxed)} << 32U,
            c.load(std::memory_order_relaxed) | std::uint64_t{d.load(std::memory_order_relaxed)} << 32U};
  }
};
inline table_key_words table_key;
} // namespace detail

/** @brief Gives the tables made from now on this key: 16 random bytes, once, early in the program. */
inline void set_table_hash_key(siphash_key key) noexcept { detail::table_key.store(key); }

/** @brief The key for a new table: the one that was set, else a random one from the system, else 0. */
[[nodiscard]] inline siphash_key table_hash_key() noexcept {
#if RELOCO_HAS_POSIX_OS
  if (detail::table_key.known.load(std::memory_order_acquire) == 0) {
    const result<std::uint64_t> k0 = posix::random_value<std::uint64_t>();
    const result<std::uint64_t> k1 = posix::random_value<std::uint64_t>();
    if (k0 && k1) {
      detail::table_key.store({*k0, *k1});
    }
  }
#endif
  return detail::table_key.load();
}

/** @brief Hashes a `T` with SipHash and a key: that of the program, or one of the caller's. */
template <typename T, typename H = siphash13_hasher> class keyed_hash {
public:
  static_assert(is_hashable_v<T, H>, "no hash_traits<T> for this type; specialize reloco::hash_traits");

  keyed_hash() noexcept : key_(table_hash_key()) {}
  explicit constexpr keyed_hash(siphash_key key) noexcept : key_(key) {}

  [[nodiscard]] constexpr std::size_t operator()(const T &value) const noexcept {
    return static_cast<std::size_t>(hash_with(H(key_), value));
  }

private:
  siphash_key key_;
};

} // namespace reloco
