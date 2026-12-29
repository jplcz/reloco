// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sketch.hpp
 * @brief Counts what goes by in little, fixed memory, nearly right: how many different values (`hyperloglog`), and how
 * often each (`count_min_sketch`).
 *
 * @code
 * reloco::hyperloglog<net::ipv4_address> visitors;          // 4 KiB, whatever comes
 * visitors.add(peer);
 * visitors.estimate();                                      // how many different ones: +- 1.6 %
 *
 * reloco::count_min_sketch<reloco::string_view, 1024, 4> asked;             // 16 KiB
 * if (asked.add(name) > 1000) slow_down(name);              // never too few, seldom too many
 * @endcode
 *
 * - `hyperloglog<T, Precision>` has 2^Precision bytes. Two of three estimates are off by less than
 *   1.04 / sqrt(2^Precision): 3.3 % for 10, 1.6 % for 12, 0.8 % for 14. Small numbers are nearly exact.
 *   Below a precision of 7, now and then an estimate is twice the number or more.
 * - `count_min_sketch<T, Width, Depth>`: of all that was added, `n`, at most `e * n / Width` are counted with a value
 *   that they are not, but once in e^Depth. So it finds those that come often, among any number of others.
 * - Sketches of several threads or machines are put together with `merge`; then a value that went by at two of them is
 *   one value for `hyperloglog`.
 * - Values need `hash_traits` (`hash.hpp`). Whoever knows the hash can choose values that spoil the result: where that
 *   matters, add a keyed hash (`siphash.hpp`) of the value.
 * - Integers only, no allocation. For whether a value was there at all, see `bloom_filter.hpp`.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hash.hpp"
#include "int_ops.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace reloco {

/** @brief About how many different values were added; see the file comment. */
template <typename T, unsigned Precision = 12, typename H = mix_hasher> class hyperloglog {
  static_assert(Precision >= 4 && Precision <= 16, "hyperloglog: a precision from 4 to 16");
  static_assert(is_hashable_v<T, H>, "hyperloglog: no hash_traits<T> for this type");

public:
  static constexpr std::size_t size = std::size_t{1} << Precision;

  void add(const T &value) noexcept { add_hash(hash_one<H>(value)); }
  /** @brief Adds a value by its hash, of 64 bits that are all as good as random. */
  constexpr void add_hash(std::uint64_t hash) noexcept {
    std::uint8_t &most = registers_[static_cast<std::size_t>(hash >> (64U - Precision))];
    const std::uint64_t rest = hash << Precision | std::uint64_t{1} << (Precision - 1U); // so that it is not 0
    most = std::max(most, static_cast<std::uint8_t>(leading_zeros(rest) + 1U));
  }

  /** @brief How many different values were added, about (by O. Ertl's estimator, which needs no tables). */
  [[nodiscard]] constexpr std::uint64_t estimate() const noexcept {
    std::size_t unused = 0;
    for (const std::uint8_t r : registers_) {
      unused += r == 0 ? 1U : 0U;
    }
    if (unused == size) {
      return 0;
    }
    // m^2 / (2 ln 2) divided by a sum over all registers, which has `unit` bits behind the point.
    const unsigned unit = unused == 0 ? 47U : 32U;
    std::uint64_t sum = unused == 0 ? 0 : sigma(unused) << Precision;
    for (const std::uint8_t r : registers_) {
      sum += r == 0 || r > unit ? 0U : std::uint64_t{1} << (unit - r);
    }
    sum = std::max(sum, std::uint64_t{1});
    constexpr std::uint64_t half_per_ln2 = 47274; // with 16 bits behind the point
    const std::uint64_t up = half_per_ln2 << (2U * Precision);
    std::uint64_t quotient = up / sum;
    std::uint64_t rest = up % sum;
    for (unsigned i = 16; i < unit; ++i) {
      const bool one = rest >= sum - rest;
      rest = one ? rest - (sum - rest) : rest * 2U;
      if (quotient >> 63U != 0) {
        return ~std::uint64_t{0};
      }
      quotient = quotient * 2U + (one ? 1U : 0U);
    }
    return quotient + (rest >= sum - rest ? 1U : 0U);
  }

  /** @brief Adds all that was added to @p other. */
  constexpr void merge(const hyperloglog &other) noexcept {
    for (std::size_t i = 0; i < size; ++i) {
      registers_[i] = std::max(registers_[i], other.registers_[i]);
    }
  }
  constexpr void clear() noexcept { registers_ = {}; }

  /** @brief What to store or send, for `load`. */
  [[nodiscard]] constexpr const array<std::uint8_t, size> &registers() const noexcept RELOCO_LIFETIMEBOUND {
    return registers_;
  }
  /** @brief Takes what `registers` gave for one of the same type. False, and nothing is changed, if it cannot be from
   * one. */
  [[nodiscard]] constexpr bool load(const array<std::uint8_t, size> &registers) noexcept {
    for (const std::uint8_t r : registers) {
      if (r > 65U - Precision) {
        return false;
      }
    }
    registers_ = registers;
    return true;
  }

private:
  /** @brief x + x^2 + 2 x^4 + 4 x^8 + ..., with 32 bits behind the point, for x = @p unused / size. */
  [[nodiscard]] static constexpr std::uint64_t sigma(std::size_t unused) noexcept {
    std::uint64_t x = std::uint64_t{unused} << (32U - Precision);
    std::uint64_t sum = x;
    for (unsigned k = 0; x != 0; ++k) {
      x = x * x >> 32U;
      sum += x << k;
    }
    return sum;
  }

  array<std::uint8_t, size> registers_{};
};

/** @brief About how often each value was added, never less than that; see the file comment. */
template <typename T, std::size_t Width, std::size_t Depth = 4, typename Count = std::uint32_t, typename H = mix_hasher>
class count_min_sketch {
  static_assert(Width > 1 && Depth > 0, "count_min_sketch: no counters");
  static_assert(std::is_integral_v<Count> && std::is_unsigned_v<Count> && !std::is_same_v<Count, bool>,
                "count_min_sketch: the counters are unsigned integers");
  static_assert(is_hashable_v<T, H>, "count_min_sketch: no hash_traits<T> for this type");

public:
  /** @brief Adds @p value @p times, and gives what `estimate` would then. Counters stay at their largest value. */
  constexpr Count add(const T &value, Count times = 1) noexcept {
    const std::uint64_t hash = hash_one<H>(value);
    const Count now = saturating_add(least(hash), times);
    for (std::size_t row = 0; row < Depth; ++row) {
      Count &c = counters_[place(hash, row)];
      c = std::max(c, now); // no more than that is needed, and the others are less wrong
    }
    total_ = saturating_add(total_, std::uint64_t{times});
    return now;
  }
  /** @brief How often @p value was added; maybe more, but never less. */
  [[nodiscard]] constexpr Count estimate(const T &value) const noexcept { return least(hash_one<H>(value)); }
  /** @brief How often anything was added. */
  [[nodiscard]] constexpr std::uint64_t total() const noexcept { return total_; }

  /** @brief Adds all that was added to @p other. */
  constexpr void merge(const count_min_sketch &other) noexcept {
    for (std::size_t i = 0; i < counters_.size(); ++i) {
      counters_[i] = saturating_add(counters_[i], other.counters_[i]);
    }
    total_ = saturating_add(total_, other.total_);
  }
  /** @brief Halves all counts, from time to time, so that what was long ago counts less. */
  constexpr void fade() noexcept {
    for (Count &c : counters_) {
      c = static_cast<Count>(c / 2U);
    }
    total_ /= 2U;
  }
  constexpr void clear() noexcept {
    counters_ = {};
    total_ = 0;
  }

private:
  [[nodiscard]] static constexpr std::size_t place(std::uint64_t hash, std::size_t row) noexcept {
    // Two hashes in one, and the second is odd: Kirsch and Mitzenmacher.
    const std::uint64_t h = (hash & 0xFFFFFFFFU) + (hash >> 32U | 1U) * row;
    return row * Width + static_cast<std::size_t>(h % Width);
  }
  [[nodiscard]] constexpr Count least(std::uint64_t hash) const noexcept {
    Count out = std::numeric_limits<Count>::max();
    for (std::size_t row = 0; row < Depth; ++row) {
      out = std::min(out, counters_[place(hash, row)]);
    }
    return out;
  }

  array<Count, Width * Depth> counters_{};
  std::uint64_t total_{0};
};

} // namespace reloco
