// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file executor.hpp
 * @brief `static_executor<N>`: runs up to N coroutine tasks with no heap and no threads (C++20).
 *
 * Why: `task<T>` (coroutines) and `waker` give you the pieces of asynchronous code, but nothing runs a task when
 * its event happens. This executor is that missing loop. It lives in a plain object (static storage is fine), holds
 * N task slots, and never allocates; the only memory it relies on is what the coroutines themselves already use for
 * their frames.
 *
 * How it works: every slot has a "ready" flag. `try_spawn` stores a task and marks it ready. `run_until_idle` walks
 * the slots; for each ready slot it clears the flag and resumes the task once, with the slot's waker (the task's
 * awaitables read it through `reloco::current_waker(handle)`, as a Rust future reads `cx.waker()`). If the task
 * suspends, it normally handed that waker to whatever it is waiting for (a timer, a device interrupt). When that event
 * happens it calls `waker::wake()`, which is a single atomic store of "ready" into the slot, so it is safe from an
 * interrupt handler. The next `run_until_idle` then resumes the task. When a task finishes, its slot is free again.
 *
 * @code
 * reloco::static_executor<4> executor;
 * reloco::timer_queue<4> timers;
 *
 * reloco::task<void> blink(const reloco::timer_queue<4> &timers) {
 *   co_await reloco::sleep_until(timers, timers.now() + 10);
 *   ...
 * }
 *
 * (void)executor.try_spawn(blink(timers));
 * while (true) {
 *   timers.advance_to(read_hardware_tick());
 *   executor.run_until_idle();
 *   wait_for_interrupt();            // your idle instruction
 * }
 * @endcode
 *
 * Results: a spawned `task<void>` reports nothing back and an error it ends with is dropped; use `block_on` to get a
 * task's `result<T>`. The executor is not thread-safe except for `waker::wake()`: call `try_spawn` and
 * `run_until_idle` from one context.
 */

#include "coroutine.hpp"

#if RELOCO_HAS_COROUTINES

#include "array.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "ptr.hpp"
#include "waker.hpp"

#include <atomic>
#include <cstddef>
#include <utility>

namespace reloco {

template <std::size_t N> class static_executor {
public:
  /** @brief Identifies a spawned task (its slot index). Ids are reused after a task finishes. */
  using task_id = std::size_t;

  static_executor() noexcept = default;
  static_executor(const static_executor &) = delete;
  static_executor &operator=(const static_executor &) = delete;

  /**
   * @brief Stores @p t and marks it ready to run. Fails with `error::capacity_exceeded` if all N slots are busy, or
   * with the task's own error if its coroutine frame could not be allocated.
   */
  [[nodiscard]] result<task_id>
  try_spawn(task<void> t RELOCO_LIFETIME_CAPTURE_BY_THIS RELOCO_STAYS_ON_THREAD) noexcept {
    if (t.done()) {
      return reloco::unexpected(t.take().error());
    }
    for (std::size_t i = 0; i < N; ++i) {
      // i stays below N, the number of slots

      if (!slots_[i].coro.has_value()) {

        slots_[i].coro.emplace(std::move(t));
        slots_[i].ready.store(true, std::memory_order_release);

        ++active_;
        return i;
      }
    }
    return reloco::unexpected(error::capacity_exceeded);
  }

  /** @brief Number of tasks spawned and not yet finished. */
  [[nodiscard]] std::size_t active() const noexcept { return active_; }

  /**
   * @brief Resumes every ready task, repeating until none is ready (a task may wake another). Returns how many
   * resumes happened. Finished tasks are destroyed and their slots freed.
   */
  std::size_t run_until_idle() noexcept {
    std::size_t resumes = 0;
    bool progressed = true;
    while (progressed) {
      progressed = false;
      for (std::size_t i = 0; i < N; ++i) {
        // i stays below N, the number of slots

        slot &s = slots_[i];
        if (!s.coro.has_value() || !s.ready.exchange(false, std::memory_order_acquire)) {
          continue;
        }
        progressed = true;
        ++resumes;
        // A raw link to s, taken before s.coro is lent for the call (Rust: `&raw mut s` is an access when made).
        const waker w(&wake_slot, ptr::from_mut(s));
        s.coro->resume(w);
        if (s.coro->done()) {
          s.coro.reset();
          --active_;
        }
      }
    }
    return resumes;
  }

  /**
   * @brief Runs @p t to completion and returns its result, driving every other spawned task meanwhile.
   * Whenever nothing is ready it calls @p idle (for example a wait-for-interrupt instruction, or a thread yield in
   * a test) and tries again; the library never sleeps on its own. Fails with `error::capacity_exceeded` if no slot
   * is free for @p t.
   */
  template <typename T, typename Idle>
  [[nodiscard]] result<T> block_on(task<T> t RELOCO_STAYS_ON_THREAD, Idle &&idle) noexcept {
    optional<result<T>> out;
    if (auto spawned = try_spawn(run_and_store<T>(std::move(t), out)); !spawned) {
      return reloco::unexpected(spawned.error());
    }
    for (;;) {
      run_until_idle();
      if (out.has_value()) {
        return std::move(*out);
      }
      idle();
    }
  }

private:
  struct slot {
    optional<task<void>> coro;
    std::atomic<bool> ready{false};
  };

  // The waker callback signature is `void (*)(void *)`
  static void wake_slot(void *data) noexcept {
    RELOCO_UNSAFE("the executor builds this waker only with the address of one of its own slots, which outlive every "
                  "task it polls") {
      static_cast<slot *>(data)->ready.store(true, std::memory_order_release);
    }
  }

  template <typename T>
  static task<void> run_and_store(task<T> t RELOCO_STAYS_ON_THREAD, optional<result<T>> &out) noexcept {
    out.emplace(co_await std::move(t));
  }

  array<slot, N> slots_{};
  std::size_t active_ = 0;
};

} // namespace reloco

#endif
