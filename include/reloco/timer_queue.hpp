// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file timer_queue.hpp
 * @brief `timer_queue<N>`: a fixed-capacity set of "wake me at tick T" requests, plus the `sleep_until` awaiter.
 *
 * Why: a coroutine that wants to wait for time to pass needs something that remembers its waker and calls it when
 * the time comes. This is that something, with no heap, no threads and no clock of its own.
 *
 * Time is a plain `std::uint64_t` tick count that YOU supply (a hardware timer interrupt, a monotonic counter, a
 * test's fake clock). The library never reads a clock, so it works in kernels and in deterministic tests, and it
 * uses no floating point. Ticks mean whatever you decide (microseconds, milliseconds, timer cycles).
 *
 * How:
 * @code
 * reloco::timer_queue<8> timers;
 * // in a coroutine:  auto r = co_await reloco::sleep_until(timers, executor.current_waker(), timers.now() + 100);
 * // from your timer interrupt or main loop:
 * timers.advance_to(current_tick);   // wakes every sleeper that is due
 * executor.run_until_idle();         // lets the woken tasks continue
 * @endcode
 *
 * Thread safety: none. Register from tasks and call `advance_to` from the same execution context, or guard both
 * with your own lock or by masking the timer interrupt.
 *
 * (Called a "queue", not a "wheel", on purpose: it is a flat table scanned in O(N), which is the right trade for
 * the handful of timers a small system has. A hashed timing wheel is the upgrade if N grows large.)
 */

#include "array.hpp"
#include "coroutine.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "value_ptr.hpp"
#include "waker.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

template <std::size_t N> class timer_queue {
public:
  /** @brief The tick last given to `advance_to` (starts at 0). */
  [[nodiscard]] std::uint64_t now() const noexcept { return now_; }

  /** @brief How many sleepers are registered. */
  [[nodiscard]] std::size_t size() const noexcept { return count_; }

  /** @brief The earliest registered deadline, if any; use it to program the hardware timer. */
  [[nodiscard]] optional<std::uint64_t> next_deadline() const noexcept {
    optional<std::uint64_t> best;
    for (std::size_t i = 0; i < N; ++i) {

      if (entries_[i].used && (!best.has_value() || entries_[i].deadline < *best)) {
        best.emplace(entries_[i].deadline);
      }
    }
    return best;
  }

  /**
   * @brief Asks for @p w to be woken once `now() >= deadline`. Fails with `error::capacity_exceeded` if all N slots
   * are taken. A deadline that has already passed is woken by the next `advance_to`.
   */
  [[nodiscard]] result<void> try_register(std::uint64_t deadline, const waker &w) noexcept {
    for (std::size_t i = 0; i < N; ++i) {

      if (!entries_[i].used) {
        entries_[i] = entry{deadline, w, true};
        ++count_;
        return {};
      }
    }
    return reloco::unexpected(error::capacity_exceeded);
  }

  /**
   * @brief Moves the clock forward to @p tick (it never goes backwards) and wakes every sleeper whose deadline has
   * been reached. Returns how many were woken.
   */
  std::size_t advance_to(std::uint64_t tick) noexcept {
    if (tick > now_) {
      now_ = tick;
    }
    std::size_t woken = 0;
    for (std::size_t i = 0; i < N; ++i) {

      if (entries_[i].used && entries_[i].deadline <= now_) {

        const waker w = entries_[i].w;
        entries_[i].used = false;
        --count_;
        ++woken;
        w.wake();
      }
    }
    return woken;
  }

private:
  struct RELOCO_POINTER entry {
    std::uint64_t deadline = 0;
    waker w;
    bool used = false;
  };

  array<entry, N> entries_{};
  std::uint64_t now_ = 0;
  std::size_t count_ = 0;
};

#if RELOCO_HAS_COROUTINES

/**
 * @brief Awaiter returned by `sleep_until`. Suspends the coroutine until the queue's clock reaches the deadline.
 * `co_await` yields a `result<void>`: `error::capacity_exceeded` if the timer table was full (the coroutine then
 * does not sleep at all), success otherwise.
 */
template <std::size_t N> class RELOCO_POINTER sleep_awaiter {
public:
  sleep_awaiter(timer_queue<N> &queue, const waker &w, std::uint64_t deadline) noexcept
      : queue_(&queue), waker_(w), deadline_(deadline) {}

  [[nodiscard]] bool await_ready() const noexcept {
    RELOCO_UNSAFE("@@REASON@@") { return queue_->now() >= deadline_; }
  }

  [[nodiscard]] bool await_suspend(std::coroutine_handle<>) noexcept {
    RELOCO_UNSAFE("@@REASON@@") { status_ = queue_->try_register(deadline_, waker_); }
    return status_.has_value();
  }

  [[nodiscard]] result<void> await_resume() const noexcept { return status_; }

private:
  value_ptr<timer_queue<N>> queue_;
  waker waker_;
  std::uint64_t deadline_;
  result<void> status_;
};

/**
 * @brief `co_await sleep_until(queue, slot, deadline)`: sleeps until `queue.now() >= deadline`.
 * @p current is the waker of the task being polled (`static_executor::current_waker()`);
 * it is copied when the coroutine suspends.
 */
template <std::size_t N>
[[nodiscard]] sleep_awaiter<N> sleep_until(timer_queue<N> &queue, const waker &current,
                                           std::uint64_t deadline) noexcept {
  return sleep_awaiter<N>(queue, current, deadline);
}

#endif

} // namespace reloco
