// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file latch.hpp
 * @brief `reloco::latch`: a single-use countdown on a futex word
 * (`futex.hpp`), the counterpart of C++20's `std::latch` for C++17 and
 * freestanding builds.
 *
 * The latch starts at an expected count. `count_down(n)` subtracts from
 * it; `wait()` sleeps until it reaches zero, after which every `wait()`
 * returns at once. Unlike `barrier`, it is never reset, and unlike
 * `wait_group`, it needs no allocation: the number of arrivals is known
 * up front. Counting down past zero is a bug and asserts.
 *
 * @code
 * reloco::latch ready(workers);
 * // each worker, once initialized:
 * ready.count_down();
 * // the coordinator:
 * ready.wait();
 * @endcode
 */

#include "atomic_context.hpp"
#include "detail/assert.hpp"
#include "futex.hpp"
#include "lifetime.hpp"

#include <atomic>
#include <cstdint>

namespace reloco {

/** @brief Single-use countdown latch. Not copyable or movable: threads wait on its address. */
class RELOCO_INTERIOR_MUTABLE latch {
public:
  /** @brief Starts at @p expected; a latch created at 0 is already open. */
  explicit latch(std::uint32_t expected) noexcept : count_(expected) {}

  latch(const latch &) = delete;
  latch &operator=(const latch &) = delete;

  /** @brief Subtracts @p n (default 1); the arrival that reaches zero wakes every waiter. */
  void count_down(std::uint32_t n = 1) & noexcept {
    if (n == 0)
      return;
    const std::uint32_t previous = count_.fetch_sub(n, std::memory_order_acq_rel);
    RELOCO_ASSERT(previous >= n, "latch::count_down: counted down past zero");
    if (previous == n)
      futex_wake_all(count_);
  }

  /** @brief `true` once the count has reached zero. Never blocks. */
  [[nodiscard]] bool try_wait() const noexcept { return count_.load(std::memory_order_acquire) == 0; }

  /** @brief Sleeps until the count reaches zero. */
  RELOCO_MIGHT_SLEEP void wait() const noexcept {
    for (;;) {
      const std::uint32_t current = count_.load(std::memory_order_acquire);
      if (current == 0)
        return;
      futex_wait(count_, current);
    }
  }

  /** @brief `count_down(n)`, then `wait()`. */
  RELOCO_MIGHT_SLEEP void arrive_and_wait(std::uint32_t n = 1) & noexcept {
    count_down(n);
    wait();
  }

private:
  futex_word count_{0};
};

} // namespace reloco
