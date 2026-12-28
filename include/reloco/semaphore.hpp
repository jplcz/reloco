// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file semaphore.hpp
 * @brief `reloco::semaphore`: a counting semaphore on a futex word
 * (`futex.hpp`), the counterpart of C++20's `std::counting_semaphore`
 * for C++17 and freestanding builds.
 *
 * The count is the futex word itself. `acquire()` takes one unit, sleeping
 * while the count is zero; `release(n)` adds `n` units and wakes sleepers.
 * A separate waiter counter lets `release` skip the wake call entirely
 * when nobody sleeps, so an uncontended acquire/release pair is two atomic
 * read-modify-writes and no system call.
 *
 * The semaphore makes no fairness promise: a thread arriving while units
 * are available may take one ahead of a sleeper that was just woken.
 *
 * @code
 * reloco::semaphore slots(4); // at most four concurrent users
 *
 * void use_device() noexcept {
 *   slots.acquire();
 *   talk_to_device();
 *   slots.release();
 * }
 * @endcode
 */

#include "atomic_context.hpp"
#include "detail/assert.hpp"
#include "duration.hpp"
#include "futex.hpp"
#include "instant.hpp"
#include "lifetime.hpp"
#include "sync_atomic.hpp"

#include <atomic>
#include <cstdint>

namespace reloco {

/** @brief Counting semaphore. Not copyable or movable: threads wait on its address. */
class semaphore {
public:
  /** @brief The largest count `release` may reach. */
  static constexpr std::uint32_t max_count = UINT32_MAX;

  /** @brief Starts with @p initial units available. */
  explicit semaphore(std::uint32_t initial) noexcept : count_(initial) {}

  semaphore(const semaphore &) = delete;
  semaphore &operator=(const semaphore &) = delete;

  /** @brief Takes one unit if one is available, without blocking. */
  [[nodiscard]] bool try_acquire() const & noexcept {
    std::uint32_t current = count_.load(std::memory_order_relaxed);
    while (current != 0) {
      if (count_.compare_exchange_weak(current, current - 1, std::memory_order_acquire, std::memory_order_relaxed))
        return true;
    }
    return false;
  }

  /** @brief Takes one unit, sleeping until one is available. */
  RELOCO_MIGHT_SLEEP void acquire() const & noexcept {
    while (!try_acquire()) {
      // Announce the sleep before checking the count again inside futex_wait (which only sleeps while the count is
      // still 0); release() adds to the count before reading waiters_. Both sides are sequentially consistent, so
      // either this thread sees the new units or release() sees the waiter and wakes it.
      waiters_.fetch_add(1, std::memory_order_seq_cst);
      if (count_.load(std::memory_order_seq_cst) == 0)
        futex_wait(count_, 0);
      waiters_.fetch_sub(1, std::memory_order_relaxed);
    }
  }

#if RELOCO_DETAIL_INSTANT_HAS_NOW
  /** @brief Takes one unit, sleeping at most @p timeout for one to become available. `false` if none did. */
  [[nodiscard]] RELOCO_MIGHT_SLEEP bool try_acquire_for(duration timeout) const & noexcept {
    const instant start = instant::now();
    while (!try_acquire()) {
      const duration waited = start.elapsed();
      if (!(waited < timeout))
        return false;
      waiters_.fetch_add(1, std::memory_order_seq_cst);
      if (count_.load(std::memory_order_seq_cst) == 0)
        (void)futex_wait_timeout(count_, 0, timeout.saturating_sub(waited));
      waiters_.fetch_sub(1, std::memory_order_relaxed);
    }
    return true;
  }
#endif

  /** @brief Adds @p n units (default 1) and wakes sleepers. The count must stay within `max_count`. */
  void release(std::uint32_t n = 1) const & noexcept {
    if (n == 0)
      return;
    const std::uint32_t previous = count_.fetch_add(n, std::memory_order_seq_cst);
    RELOCO_ASSERT(previous <= max_count - n, "semaphore::release: count overflow");
    (void)previous;
    if (waiters_.load(std::memory_order_seq_cst) == 0)
      return;
    if (n == 1)
      futex_wake_one(count_);
    else
      futex_wake_all(count_);
  }

  /** @brief The units available right now: a snapshot, stale as soon as it returns. For diagnostics only. */
  [[nodiscard]] std::uint32_t available() const noexcept { return count_.load(std::memory_order_relaxed); }

private:
  mutable futex_word count_{0};
  mutable sync_atomic<std::uint32_t> waiters_{0};
};

} // namespace reloco
