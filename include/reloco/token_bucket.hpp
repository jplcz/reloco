// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file token_bucket.hpp
 * @brief `reloco::token_bucket`: a rate limiter that allows bursts.
 *
 * The bucket holds up to `capacity` tokens and gains `refill_tokens` every `refill_period`. Each action takes
 * tokens; when too few are left, the action is refused (or the caller waits `time_until`). The long-run rate is
 * `refill_tokens / refill_period`, and up to `capacity` actions may happen back to back after a quiet spell.
 * Typical uses: limiting log lines, error reports, or requests to a device or server.
 *
 * Refill is exact integer arithmetic over whole periods: no floating point, no drift. Every call takes the current
 * time from the caller (`instant now`), so the bucket works with any clock and is easy to test; overloads without
 * it read `instant::now()` where that exists. The bucket is not thread-safe: guard it with a lock or keep one per
 * thread.
 *
 * @code
 * // 10 messages per second on average, bursts of up to 20
 * reloco::token_bucket limit(20, 1, reloco::duration::from_millis(100), reloco::instant::now());
 * if (limit.try_take())
 *   log_warning(...);
 * @endcode
 */

#include "detail/assert.hpp"
#include "duration.hpp"
#include "instant.hpp"
#include "int_ops.hpp"

#include <cstdint>

namespace reloco {

/** @brief Token-bucket rate limiter. */
class token_bucket {
public:
  /**
   * @param capacity The most tokens the bucket holds (the burst size). Must be nonzero.
   * @param refill_tokens Tokens added per period. Must be nonzero.
   * @param refill_period How often tokens are added. Must be nonzero.
   * @param now The current time; the bucket starts full.
   */
  token_bucket(std::uint64_t capacity, std::uint64_t refill_tokens, duration refill_period, instant now) noexcept
      : capacity_(capacity), refill_tokens_(refill_tokens), period_nanos_(refill_period.as_nanos()), tokens_(capacity),
        last_(now) {
    RELOCO_ASSERT(capacity != 0 && refill_tokens != 0 && period_nanos_ != 0,
                  "token_bucket: capacity, refill_tokens and refill_period must be nonzero");
  }

  /** @brief Takes @p n tokens if that many are available at @p now. `false` changes nothing. */
  [[nodiscard]] bool try_take(instant now, std::uint64_t n = 1) noexcept {
    refill(now);
    if (tokens_ < n)
      return false;
    tokens_ -= n;
    return true;
  }

  /** @brief The tokens available at @p now. */
  [[nodiscard]] std::uint64_t available(instant now) noexcept {
    refill(now);
    return tokens_;
  }

  /**
   * @brief How long after @p now until @p n tokens are available: zero if they already are, `duration::max()` if
   * @p n exceeds the capacity (it never will be).
   */
  [[nodiscard]] duration time_until(instant now, std::uint64_t n = 1) noexcept {
    refill(now);
    if (tokens_ >= n)
      return duration{};
    if (n > capacity_)
      return duration::max();
    const std::uint64_t missing = n - tokens_;
    // Rounded up without `missing + refill_tokens_ - 1`, which wraps when refill_tokens_ is near 2^64.
    const std::uint64_t periods = missing / refill_tokens_ + (missing % refill_tokens_ != 0 ? 1U : 0U);
    // last_ marks the start of the current, partly elapsed period.
    const std::uint64_t into_period = last_ < now ? (now - last_).as_nanos() : 0;
    // into_period < period_nanos_ <= periods * period_nanos_, so the difference is never negative. A wait longer
    // than a duration holds stays max(): subtracting from a saturated value would pass for a finite wait.
    const auto whole = whole_periods(periods);
    if (!whole)
      return duration::max();
    return whole->saturating_sub(duration::from_nanos(into_period));
  }

#if RELOCO_DETAIL_INSTANT_HAS_NOW
  /** @brief `try_take(instant::now(), n)`. */
  [[nodiscard]] bool try_take(std::uint64_t n = 1) noexcept { return try_take(instant::now(), n); }
  /** @brief `available(instant::now())`. */
  [[nodiscard]] std::uint64_t available() noexcept { return available(instant::now()); }
#endif

  [[nodiscard]] std::uint64_t capacity() const noexcept { return capacity_; }

private:
  /**
   * @brief `periods * period_nanos_` nanoseconds, exact even beyond 2^64 nanoseconds (about 584 years);
   * `error::integer_overflow` if that is more than a duration holds. Splits the period into whole seconds and
   * nanoseconds, and @p periods into multiples of a billion and a remainder, so every product fits 64 bits or is
   * checked.
   */
  [[nodiscard]] result<duration> whole_periods(std::uint64_t periods) const noexcept {
    const std::uint64_t billion = duration::nanos_per_sec;
    const std::uint64_t period_secs = period_nanos_ / billion;
    const std::uint64_t period_subsec = period_nanos_ % billion; // < 2^30
    const std::uint64_t high = periods / billion;                // < 2^35
    const std::uint64_t low = periods % billion;
    const std::uint64_t low_nanos = low * period_subsec; // < 10^18
    // periods * period_subsec nanoseconds = high * period_subsec seconds + low_nanos nanoseconds.
    auto secs = checked_mul(periods, period_secs);
    if (secs)
      secs = checked_add(*secs, high * period_subsec);
    if (secs)
      secs = checked_add(*secs, low_nanos / billion);
    if (!secs)
      return reloco::unexpected(secs.error());
    return duration::from_secs(*secs).checked_add(duration::from_nanos(low_nanos % billion));
  }

  void refill(instant now) noexcept {
    if (!(last_ < now))
      return; // time did not advance (or the caller's clock went backwards): nothing to add
    const std::uint64_t elapsed = (now - last_).as_nanos();
    const std::uint64_t periods = elapsed / period_nanos_;
    if (periods == 0)
      return;
    // Keep the remainder of a partial period so no time is lost.
    last_ = last_ + duration::from_nanos(periods * period_nanos_);
    if (tokens_ >= capacity_)
      return;
    const std::uint64_t room = capacity_ - tokens_;
    // Full once periods * refill_tokens_ >= room; compared by division, since neither the product nor
    // `room + refill_tokens_ - 1` (a rounded-up quotient) may fit 64 bits.
    tokens_ = (periods >= room / refill_tokens_ + (room % refill_tokens_ != 0 ? 1U : 0U))
                  ? capacity_
                  : tokens_ + periods * refill_tokens_;
  }

  std::uint64_t capacity_{};
  std::uint64_t refill_tokens_{};
  std::uint64_t period_nanos_{};
  std::uint64_t tokens_{};
  instant last_;
};

} // namespace reloco
