// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file event.hpp
 * @brief `reloco::event` and `reloco::auto_reset_event`: one-bit signals on a futex word (`futex.hpp`).
 *
 * Both replace the mutex, condition variable and flag that a "wait until something happened" needs otherwise.
 *
 * - `event` (manual reset): `set()` releases every waiter, present and future, until `reset()`. Use it for state
 *   that stays true: "initialization finished", "shutdown requested".
 * - `auto_reset_event`: `set()` lets exactly one wait through and clears the signal as that wait returns. Signals
 *   do not accumulate: setting an already set event does nothing. Use it to wake one worker when there is work;
 *   for counted wakeups use `semaphore`.
 *
 * Like `semaphore`, both keep a waiter count, so `set()` makes no system call when nobody sleeps. Neither is
 * copyable or movable: threads wait on its address.
 *
 * @code
 * reloco::event ready;
 * // producer                // any number of consumers
 * publish(config);           ready.wait();
 * ready.set();               use(config);
 * @endcode
 */

#include "atomic_context.hpp"
#include "duration.hpp"
#include "futex.hpp"
#include "instant.hpp"
#include "lifetime.hpp"
#include "sync_atomic.hpp"

#include <atomic>
#include <cstdint>

namespace reloco {

namespace detail {

/** @brief The futex word plus waiter count both events share. */
class event_word {
public:
  explicit event_word(bool set) noexcept : state_(set ? 1U : 0U) {}

  [[nodiscard]] bool is_set() const noexcept { return state_.load(std::memory_order_acquire) != 0; }

  // Sleeps while the word is 0. Waiters announce themselves before the final check (sequentially consistent on both
  // sides), so a set() either is seen here or sees the waiter and wakes it.
  RELOCO_MIGHT_SLEEP void sleep_while_clear() const noexcept {
    waiters_.fetch_add(1, std::memory_order_seq_cst);
    if (state_.load(std::memory_order_seq_cst) == 0)
      futex_wait(state_, 0);
    waiters_.fetch_sub(1, std::memory_order_relaxed);
  }

#if RELOCO_DETAIL_INSTANT_HAS_NOW
  RELOCO_MIGHT_SLEEP void sleep_while_clear_for(duration timeout) const noexcept {
    waiters_.fetch_add(1, std::memory_order_seq_cst);
    if (state_.load(std::memory_order_seq_cst) == 0)
      (void)futex_wait_timeout(state_, 0, timeout);
    waiters_.fetch_sub(1, std::memory_order_relaxed);
  }
#endif

  [[nodiscard]] bool has_waiters() const noexcept { return waiters_.load(std::memory_order_seq_cst) != 0; }

  mutable futex_word state_{0};

private:
  mutable sync_atomic<std::uint32_t> waiters_{0};
};

} // namespace detail

/** @brief Manual-reset event: once set, every wait returns until `reset()`. */
class event {
public:
  explicit event(bool initially_set = false) noexcept : word_(initially_set) {}

  event(const event &) = delete;
  event &operator=(const event &) = delete;

  /** @brief Sets the event and wakes every waiter. Writes made before `set()` are visible after a wait returns. */
  void set() const noexcept {
    if (word_.state_.exchange(1, std::memory_order_seq_cst) == 0 && word_.has_waiters())
      futex_wake_all(word_.state_);
  }

  /** @brief Clears the event; later waits block until the next `set()`. */
  void reset() const noexcept { word_.state_.store(0, std::memory_order_relaxed); }

  /** @brief Whether the event is set right now. */
  [[nodiscard]] bool is_set() const noexcept { return word_.is_set(); }

  /** @brief Sleeps until the event is set. */
  RELOCO_MIGHT_SLEEP void wait() const noexcept {
    while (!word_.is_set())
      word_.sleep_while_clear();
  }

#if RELOCO_DETAIL_INSTANT_HAS_NOW
  /** @brief Sleeps at most @p timeout for the event. `true` if it is set. */
  [[nodiscard]] RELOCO_MIGHT_SLEEP bool wait_for(duration timeout) const noexcept {
    const instant start = instant::now();
    while (!word_.is_set()) {
      const duration waited = start.elapsed();
      if (!(waited < timeout))
        return false;
      word_.sleep_while_clear_for(timeout.saturating_sub(waited));
    }
    return true;
  }
#endif

private:
  detail::event_word word_;
};

/** @brief Auto-reset event: each `set()` lets one wait through. */
class auto_reset_event {
public:
  explicit auto_reset_event(bool initially_set = false) noexcept : word_(initially_set) {}

  auto_reset_event(const auto_reset_event &) = delete;
  auto_reset_event &operator=(const auto_reset_event &) = delete;

  /** @brief Signals the event and wakes one waiter. Does nothing if the event is already signaled. */
  void set() const noexcept {
    if (word_.state_.exchange(1, std::memory_order_seq_cst) == 0 && word_.has_waiters())
      futex_wake_one(word_.state_);
  }

  /** @brief Clears a pending signal without consuming it in a wait. */
  void reset() const noexcept { word_.state_.store(0, std::memory_order_relaxed); }

  /** @brief Consumes the signal if there is one, without blocking. */
  [[nodiscard]] bool try_wait() const noexcept {
    std::uint32_t expected = 1;
    return word_.state_.compare_exchange_strong(expected, 0, std::memory_order_acquire, std::memory_order_relaxed);
  }

  /** @brief Sleeps until signaled, consuming the signal. */
  RELOCO_MIGHT_SLEEP void wait() const noexcept {
    while (!try_wait())
      word_.sleep_while_clear();
  }

#if RELOCO_DETAIL_INSTANT_HAS_NOW
  /** @brief Sleeps at most @p timeout for a signal, consuming it. `true` if one arrived. */
  [[nodiscard]] RELOCO_MIGHT_SLEEP bool wait_for(duration timeout) const noexcept {
    const instant start = instant::now();
    while (!try_wait()) {
      const duration waited = start.elapsed();
      if (!(waited < timeout))
        return false;
      word_.sleep_while_clear_for(timeout.saturating_sub(waited));
    }
    return true;
  }
#endif

private:
  detail::event_word word_;
};

} // namespace reloco
