// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file bloom_filter.hpp
 * @brief `reloco::bloom_filter<T>`: a set that answers "definitely not present" or "probably present".
 *
 * Each inserted value sets `hash_count()` bits chosen by its hash; `might_contain` checks those bits. A `false`
 * answer is exact; a `true` answer is wrong with a probability that depends on the bits per value. With the
 * matching number of hashes, about 0.62^(bits per value): 1% at 10 bits, 0.1% at about 14.4. Values cannot be
 * removed. Use it in front of a slow lookup (disk, network, a large table) to skip most misses.
 *
 * Sizing uses integers only (no `<cmath>`), so it works in kernel builds. The bit positions come from one 64-bit
 * hash split into two (Kirsch and Mitzenmacher's double hashing), computed with `hash_traits<T>` and hasher `H`
 * (`hash.hpp`); any `T` that `reloco::hash` supports works.
 *
 * @code
 * auto seen = reloco::bloom_filter<reloco::string_view>::try_create(10'000); // ~1% false positives
 * if (!seen) return reloco::unexpected(seen.error());
 * seen->insert("alpha");
 * if (!seen->might_contain(name)) return not_found; // certain
 * @endcode
 */

#include "error.hpp"
#include "expected.hpp"
#include "hash.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco {

/** @brief Probabilistic membership filter over `T`, hashed with `H`. Move-only. */
template <typename T, typename H = mix_hasher> class bloom_filter {
  static_assert(is_hashable_v<T, H>, "bloom_filter: no hash_traits<T> for this type");

public:
  using value_type = T;
  using hasher_type = H;

  /** @brief The most hash functions a filter uses. */
  static constexpr std::uint32_t max_hash_count = 32;

  /**
   * @brief A filter sized for @p expected_items values at @p bits_per_item bits each (default 10, about 1% false
   * positives), with the number of hashes that minimizes false positives for that size.
   */
  [[nodiscard]] static result<bloom_filter> try_create(std::size_t expected_items, std::uint32_t bits_per_item = 10,
                                                       allocator_ref alloc = default_allocator()) noexcept {
    if (bits_per_item == 0)
      return reloco::unexpected(error::invalid_argument);
    const std::size_t items = expected_items == 0 ? 1 : expected_items;
    if (items > SIZE_MAX / bits_per_item)
      return reloco::unexpected(error::capacity_exceeded);
    // k = bits_per_item * ln 2, rounded.
    std::uint32_t k = static_cast<std::uint32_t>((static_cast<std::uint64_t>(bits_per_item) * 693U + 500U) / 1000U);
    if (k == 0)
      k = 1;
    if (k > max_hash_count)
      k = max_hash_count;
    return try_create_with(items * bits_per_item, k, alloc);
  }

  /** @brief A filter of exactly @p bit_count bits (rounded up to a multiple of 64) using @p hash_count hashes. */
  [[nodiscard]] static result<bloom_filter> try_create_with(std::size_t bit_count, std::uint32_t hash_count,
                                                            allocator_ref alloc = default_allocator()) noexcept {
    if (bit_count == 0 || hash_count == 0 || hash_count > max_hash_count)
      return reloco::unexpected(error::invalid_argument);
    if (bit_count > SIZE_MAX - 63)
      return reloco::unexpected(error::capacity_exceeded);
    const std::size_t words = (bit_count + 63) / 64;
    auto storage = vector<std::uint64_t>::try_allocate_sized(alloc, words);
    if (!storage)
      return reloco::unexpected(storage.error());
    return bloom_filter(std::move(*storage), hash_count);
  }

  bloom_filter(bloom_filter &&) noexcept = default;
  bloom_filter &operator=(bloom_filter &&) noexcept = default;
  bloom_filter(const bloom_filter &) = delete;
  bloom_filter &operator=(const bloom_filter &) = delete;

  /** @brief Adds @p value. */
  void insert(const T &value) noexcept {
    probe p(hash_one<H>(value), bit_count());
    for (std::uint32_t i = 0; i < hash_count_; ++i) {
      const std::size_t bit = p.next();
      words_[bit / 64] |= std::uint64_t{1} << (bit % 64);
    }
  }

  /** @brief `false`: @p value was never inserted. `true`: it probably was. */
  [[nodiscard]] bool might_contain(const T &value) const noexcept {
    probe p(hash_one<H>(value), bit_count());
    for (std::uint32_t i = 0; i < hash_count_; ++i) {
      const std::size_t bit = p.next();
      if ((words_[bit / 64] & (std::uint64_t{1} << (bit % 64))) == 0)
        return false;
    }
    return true;
  }

  /** @brief Adds every value of @p other, which must have the same size and hash count. */
  [[nodiscard]] result<void> try_merge(const bloom_filter &other) & noexcept {
    if (other.words_.size() != words_.size() || other.hash_count_ != hash_count_)
      return reloco::unexpected(error::invalid_argument);
    for (std::size_t i = 0; i < words_.size(); ++i)
      words_[i] |= other.words_[i];
    return {};
  }

  /** @brief Removes every value. */
  void clear() noexcept {
    for (std::size_t i = 0; i < words_.size(); ++i)
      words_[i] = 0;
  }

  [[nodiscard]] std::size_t bit_count() const noexcept { return words_.size() * 64; }
  [[nodiscard]] std::uint32_t hash_count() const noexcept { return hash_count_; }

  /** @brief How many bits are set: a fill near half the bits means the filter is at its designed load. */
  [[nodiscard]] std::size_t bits_set() const noexcept {
    std::size_t n = 0;
    for (std::size_t i = 0; i < words_.size(); ++i) {
      std::uint64_t w = words_[i];
      while (w != 0) {
        w &= w - 1;
        ++n;
      }
    }
    return n;
  }

private:
  bloom_filter(vector<std::uint64_t> words, std::uint32_t hash_count) noexcept
      : words_(std::move(words)), hash_count_(hash_count) {}

  // Double hashing: position i is h1 + i * h2 (mod bits). h2 comes from a second mix of the hash and is odd, so it
  // never degenerates to a single position.
  class probe {
  public:
    probe(std::uint64_t hash, std::size_t bits) noexcept : current_(hash), step_(remix(hash) | 1U), bits_(bits) {}
    std::size_t next() noexcept {
      const auto bit = static_cast<std::size_t>(current_ % bits_);
      current_ += step_;
      return bit;
    }

  private:
    static std::uint64_t remix(std::uint64_t z) noexcept {
      z = (z ^ (z >> 30U)) * 0xbf58476d1ce4e5b9ULL;
      z = (z ^ (z >> 27U)) * 0x94d049bb133111ebULL;
      return z ^ (z >> 31U);
    }

    std::uint64_t current_;
    std::uint64_t step_;
    std::uint64_t bits_;
  };

  vector<std::uint64_t> words_;
  std::uint32_t hash_count_;
};

} // namespace reloco
