// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file backoff.hpp
 * @brief Waiting policies: `backoff` for spin loops, `retry_backoff` for retry delays.
 *
 * - `backoff` thins out a spin-wait loop: each `spin()` issues a burst of `hint::spin_loop()` calls that doubles
 *   up to a cap, so a contended lock or flag is polled less and less often. It has no clock and never sleeps, so it
 *   works anywhere, interrupt context included. (Moved down from structo's `sync::backoff`.)
 * - `retry_backoff` produces the delays between attempts of an operation that may fail transiently (a network
 *   request, a device that is not ready): exponential growth from an initial delay to a cap, optionally a limited
 *   number of attempts, and optional "full jitter" (a uniform random delay up to the current one) so that many
 *   clients retrying together spread out. It only computes durations; the caller sleeps however it sleeps.
 *
 * @code
 * reloco::backoff bo;
 * while (!flag.load(std::memory_order_acquire))
 *   bo.spin();
 *
 * reloco::retry_backoff delays(reloco::duration::from_millis(10), reloco::duration::from_secs(5), 8);
 * while (auto r = send(request); !r) {
 *   auto delay = delays.next();
 *   if (!delay) return r; // out of attempts
 *   sleep_for(*delay);
 * }
 * @endcode
 */

#include "duration.hpp"
#include "hint.hpp"
#include "optional.hpp"
#include "random.hpp"

#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief Exponential spin-wait backoff. Stack-only state; not thread-safe (one per waiting thread). */
class backoff {
public:
  /**
   * @param initial_spins `hint::spin_loop()` calls the first `spin()` performs.
   * @param max_spins Cap the burst never grows past.
   */
  explicit constexpr backoff(std::uint32_t initial_spins = 1, std::uint32_t max_spins = 1024) noexcept
      : initial_spins_(initial_spins), max_spins_(max_spins), spins_(initial_spins) {}

  /** @brief One backoff step: spins for the current burst, then doubles it (capped at `max_spins`). */
  void spin() noexcept {
#if defined(RELOCO_MODEL_CHECK)
    hint::spin_loop(); // each lets the others go on, so one is as good as many
#else
    for (std::uint32_t i = 0; i < spins_; ++i)
      hint::spin_loop();
#endif
    if (spins_ < max_spins_)
      spins_ = (spins_ > max_spins_ / 2) ? max_spins_ : spins_ * 2;
  }

  /** @brief Starts over at `initial_spins`, for a new, unrelated wait. */
  void reset() noexcept { spins_ = initial_spins_; }

  /** @brief The burst the next `spin()` performs. */
  [[nodiscard]] constexpr std::uint32_t pending_spins() const noexcept { return spins_; }

  /** @brief Whether the burst reached its cap: a caller that can sleep might switch to sleeping now. */
  [[nodiscard]] constexpr bool is_saturated() const noexcept { return spins_ >= max_spins_; }

  /** @brief Spins, backing off, until @p pred returns `true`. */
  template <typename Pred> static void spin_until(Pred &&pred) noexcept(std::is_nothrow_invocable_v<Pred &>) {
    backoff bo;
    while (!pred())
      bo.spin();
  }

private:
  std::uint32_t initial_spins_{};
  std::uint32_t max_spins_{};
  std::uint32_t spins_{};
};

/** @brief Exponential delays between retries, capped, optionally limited in count and jittered. */
class retry_backoff {
public:
  /** @brief No limit on the number of attempts. */
  static constexpr std::uint32_t unlimited = 0;

  /**
   * @param initial The first delay.
   * @param max The largest delay; growth stops there.
   * @param max_retries How many delays `next()` hands out before it returns none; `unlimited` for no limit.
   */
  constexpr retry_backoff(duration initial, duration max, std::uint32_t max_retries = unlimited) noexcept
      : initial_(initial < max ? initial : max), max_(max), current_(initial_), max_retries_(max_retries) {}

  /** @brief The next delay, then doubles it for the time after. None once `max_retries` delays were handed out. */
  [[nodiscard]] optional<duration> next() noexcept {
    if (exhausted())
      return nullopt;
    const duration delay = current_;
    advance();
    return delay;
  }

  /**
   * @brief Like `next()`, but returns a uniformly random delay between zero and the current one ("full jitter").
   * @p rng is any `random.hpp` generator, or any UniformRandomBitGenerator with 64-bit output.
   */
  template <typename Rng> [[nodiscard]] optional<duration> next_jittered(Rng &rng) noexcept {
    if (exhausted())
      return nullopt;
    const std::uint64_t nanos = current_.as_nanos();
    const std::uint64_t pick = nanos == UINT64_MAX ? next_u64(rng) : uniform_below(rng, nanos + 1);
    advance();
    return duration::from_nanos(pick);
  }

  /** @brief Starts over at the initial delay with every retry available again (after a success). */
  constexpr void reset() noexcept {
    current_ = initial_;
    retries_ = 0;
  }

  /** @brief Delays handed out since construction or `reset()`. */
  [[nodiscard]] constexpr std::uint32_t retries() const noexcept { return retries_; }

  /** @brief Whether `next()` would return none. */
  [[nodiscard]] constexpr bool exhausted() const noexcept {
    return max_retries_ != unlimited && retries_ >= max_retries_;
  }

private:
  constexpr void advance() noexcept {
    ++retries_;
    const duration doubled = current_ + current_; // saturates
    current_ = doubled < max_ ? doubled : max_;
  }

  duration initial_{};
  duration max_{};
  duration current_{};
  std::uint32_t max_retries_{};
  std::uint32_t retries_ = 0;
};

} // namespace reloco
