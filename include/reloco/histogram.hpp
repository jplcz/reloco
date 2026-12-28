// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file histogram.hpp
 * @brief `histogram`: counts values such as latencies in fixed memory, from any number of threads without a lock, and
 * answers what the median or the 99th percentile was.
 *
 * @code
 * static reloco::histogram<> latency;                     // nanoseconds, say
 * latency.record(started.elapsed());                      // one atomic addition
 * auto p99 = latency.quantile(99, 100);                   // optional<uint64_t>: nothing if it is empty
 * @endcode
 *
 * Values fall into buckets whose width grows with the value, as in HdrHistogram: small values are counted exactly, and
 * a larger one is known to within 1/2^`Precision` of itself (about 3% for the default 5). Memory is
 * `(Bits - Precision + 1) * 2^Precision` counters: 1920 of them, 15 KiB, for the default over all 64-bit values. Give
 * `Bits` the width of the largest value you expect to make it smaller; larger values count as the largest.
 *
 * It is too big for most stacks: make it a static or a member, or put it on the heap.
 *
 * Reading while others record gives a slightly blurred picture, not a wrong one: each value is either in or not yet.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "detail/assert.hpp"
#include "duration.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "send_sync.hpp"
#include "sync_atomic.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace reloco {

/**
 * @brief Counts of values by size. See the file comment.
 * @tparam Precision Values are known to within 1/2^Precision of themselves.
 * @tparam Bits Values of this many bits are told apart.
 * @tparam Count The type of one counter; it wraps around when it is full.
 */
template <unsigned Precision = 5, unsigned Bits = 64, typename Count = std::size_t> class histogram {
  static_assert(Bits >= 1 && Bits <= 64, "histogram: Bits is 1 to 64");
  static_assert(Precision >= 1 && Precision <= 16 && Precision <= Bits,
                "histogram: Precision is 1 to 16, at most Bits");
  static_assert(std::is_unsigned_v<Count>, "histogram: Count is an unsigned integer");

public:
  static constexpr std::size_t bucket_count = std::size_t{Bits - Precision + 1U} << Precision;
  static constexpr std::uint64_t max_value = ~std::uint64_t{0} >> (64U - Bits);

  /** @brief The values from `low` to `high`, both included, of which there were `count`. */
  struct bucket {
    std::uint64_t low;
    std::uint64_t high;
    std::uint64_t count;
  };

  constexpr histogram() noexcept = default;
  histogram(const histogram &) = delete;
  histogram &operator=(const histogram &) = delete;
  ~histogram() = default;

  /** @brief Counts @p value, @p times times. Any thread. */
  void record(std::uint64_t value, Count times = 1) const noexcept {
    counts_[index_of(value < max_value ? value : max_value)].fetch_add(times, std::memory_order_relaxed);
  }
  /** @brief Counts a time in nanoseconds; one longer than 64 bits hold, 584 years, counts as that. */
  void record(duration time) const noexcept {
    constexpr std::uint64_t most_secs = ~std::uint64_t{0} / duration::nanos_per_sec;
    record(time.as_secs() >= most_secs ? max_value : static_cast<std::uint64_t>(time.as_nanos()));
  }

  /** @brief How many values were counted. Reads every bucket. */
  [[nodiscard]] std::uint64_t count() const noexcept {
    std::uint64_t total = 0;
    for (const auto &c : counts_) {
      total += c.load(std::memory_order_relaxed);
    }
    return total;
  }

  /**
   * @brief The value that @p numerator / @p denominator of the values do not exceed: (1, 2) is the median, (999, 1000)
   * the 99.9th percentile, (0, 1) the smallest, (1, 1) the largest. It is the upper end of its bucket, so never too
   * low. Nothing if nothing was counted.
   */
  [[nodiscard]] optional<std::uint64_t> quantile(std::uint32_t numerator, std::uint32_t denominator) const noexcept {
    RELOCO_ASSERT(denominator != 0 && numerator <= denominator, "histogram: a quantile is between 0 and 1");
    const std::uint64_t total = count();
    // ceil(total * numerator / denominator) without overflow, and at least the first value.
    const std::uint64_t rest = (total % denominator) * numerator;
    std::uint64_t wanted = total / denominator * numerator + rest / denominator + (rest % denominator != 0 ? 1U : 0U);
    wanted = wanted == 0 ? 1 : wanted;
    optional<std::uint64_t> found;
    std::uint64_t seen = 0;
    for (std::size_t i = 0; i < bucket_count && seen < wanted; ++i) {
      if (const std::uint64_t n = counts_[i].load(std::memory_order_relaxed); n != 0) {
        seen += n;
        found = high_of(i);
      }
    }
    return found;
  }

  /** @brief Calls @p f with every `bucket` that is not empty, smallest values first. */
  template <typename F> void for_each_bucket(F &&f) const noexcept {
    static_assert(std::is_nothrow_invocable_v<F &, bucket>, "histogram: the callback must be callable noexcept");
    for (std::size_t i = 0; i < bucket_count; ++i) {
      if (const std::uint64_t n = counts_[i].load(std::memory_order_relaxed); n != 0) {
        f(bucket{low_of(i), high_of(i), n});
      }
    }
  }

  /** @brief Adds what @p other counted, for example one histogram per thread into a total. */
  void merge(const histogram &other) const noexcept {
    for (std::size_t i = 0; i < bucket_count; ++i) {
      if (const Count n = other.counts_[i].load(std::memory_order_relaxed); n != 0) {
        counts_[i].fetch_add(n, std::memory_order_relaxed);
      }
    }
  }
  /** @brief Moves everything counted into @p out, and starts again. No value is lost or counted twice. */
  void drain_into(const histogram &out) const noexcept {
    for (std::size_t i = 0; i < bucket_count; ++i) {
      if (const Count n = counts_[i].exchange(0, std::memory_order_relaxed); n != 0) {
        out.counts_[i].fetch_add(n, std::memory_order_relaxed);
      }
    }
  }
  /** @brief Forgets everything. */
  void clear() const noexcept {
    for (auto &c : counts_) {
      c.store(0, std::memory_order_relaxed);
    }
  }

private:
  // The first 2^(Precision + 1) values have a bucket each. After that, every doubling is split into 2^Precision
  // buckets: the top Precision + 1 bits of a value choose its bucket.
  [[nodiscard]] static constexpr std::size_t index_of(std::uint64_t value) noexcept {
    if (value < (std::uint64_t{1} << Precision)) {
      return static_cast<std::size_t>(value);
    }
    const unsigned shift = 63U - leading_zeros(value) - Precision;
    return (std::size_t{shift} << Precision) + static_cast<std::size_t>(value >> shift);
  }
  [[nodiscard]] static constexpr std::uint64_t low_of(std::size_t index) noexcept {
    const std::size_t group = index >> Precision;
    if (group < 2) {
      return index;
    }
    const std::uint64_t top = (std::uint64_t{1} << Precision) | (index & ((std::size_t{1} << Precision) - 1U));
    return top << (group - 1U);
  }
  [[nodiscard]] static constexpr std::uint64_t high_of(std::size_t index) noexcept {
    const std::size_t group = index >> Precision;
    return group < 2 ? index : low_of(index) + ((std::uint64_t{1} << (group - 1U)) - 1U);
  }

  RELOCO_UNSAFE("atomics, which change only through their own operations; the array around them never does")
  mutable array<sync_atomic<Count>, bucket_count> counts_{};
};

} // namespace reloco
