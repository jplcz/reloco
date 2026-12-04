// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file condvar.hpp
 * @brief Rust `std::sync::Condvar` equivalent: waiting on a condition
 * protected by a `guarded_mutex<T>`.
 *
 * Why: `guarded_mutex<T>` only lets you reach `T` through a `guard`, so
 * "sleep until the value satisfies a condition" (a queue becomes
 * non-empty, a flag flips) cannot be written with a bare
 * `condition_variable`, which wants a `unique_lock<mutex>` instead of a
 * `guard`. `condvar`'s waiting methods take the `guard` *by value* (the
 * lock is released while the thread sleeps, and no stale guard can reach
 * the value meanwhile) and return a fresh `guard` once the lock has been
 * re-acquired, exactly like Rust's `Condvar::wait(guard) -> guard`.
 *
 * How:
 * @code
 * reloco::guarded_mutex<std::deque<int>> queue;
 * reloco::condvar not_empty;
 *
 * // consumer: `pred` returns true while we must keep waiting
 * auto g = not_empty.wait_while(queue.lock(), [](auto &q) { return q.empty(); });
 * int v = g->front();
 *
 * // producer: notify while the lock is held
 * auto g = queue.lock();
 * g->push_back(1);
 * not_empty.notify_one(g);
 * @endcode
 *
 * `notify_one`/`notify_all` take the live `guard`: notifying must happen
 * with the mutex held (some backends, e.g. the FreeBSD kernel, panic
 * otherwise), so it is enforced by the signature.
 *
 * Differences from Rust: no lock poisoning (so no `LockResult` -- the
 * guard is returned directly, like `guarded_mutex::lock()`), timeouts are
 * `reloco::duration`, and the timeout variants return a
 * `wait_timeout_result` struct rather than a tuple. Plain `wait` and
 * `wait_timeout` can wake spuriously; re-check the condition in a loop or
 * use the `*_while` forms. Using one `condvar` with several different
 * `guarded_mutex`es at the same time is undefined, as in POSIX.
 *
 * Only `guarded_mutex<T, mutex>` is supported: `condition_variable` itself
 * works only with `mutex` (a `recursive_mutex` would release just one
 * recursion level).
 */

#include "atomic_context.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "duration.hpp"
#include "guarded_mutex.hpp"
#include "mutex.hpp"
#include "unique_lock.hpp"

#include <type_traits>
#include <utility>

namespace reloco {

/** @brief Rust's `(MutexGuard, WaitTimeoutResult)` pair. */
template <typename Guard> struct wait_timeout_result {
  Guard guard;    ///< The re-acquired lock; always valid.
  bool timed_out; ///< `true` if the wait ended because the timeout elapsed.
};

class condvar {
public:
  condvar() noexcept = default;
  condvar(const condvar &) = delete;
  condvar &operator=(const condvar &) = delete;

  /**
   * @brief Wakes one waiting thread, if any. Requires a live guard: notifying must happen with the mutex held
   * (some backends, e.g. the FreeBSD kernel, panic otherwise), so unlike Rust the call cannot be made without one.
   */
  template <typename Guard> void notify_one(const Guard &g) & noexcept {
    check_guard<Guard>();
    RELOCO_ASSERT(g.cell_ != nullptr, "condvar::notify_one: guard used after being moved from");
    cv_.notify_one();
  }

  /** @brief Wakes every waiting thread. Requires a live guard, like `notify_one`. */
  template <typename Guard> void notify_all(const Guard &g) & noexcept {
    check_guard<Guard>();
    RELOCO_ASSERT(g.cell_ != nullptr, "condvar::notify_all: guard used after being moved from");
    cv_.notify_all();
  }

  /**
   * @brief Releases the lock, sleeps until notified (or spuriously woken), and returns the re-acquired guard.
   */
  template <typename Guard>
  [[nodiscard]] RELOCO_MIGHT_SLEEP Guard wait(Guard g) & noexcept RELOCO_NO_THREAD_SAFETY_ANALYSIS {
    check_guard<Guard>();
    auto *cell = take(g);
    unique_lock<mutex> lk(cell->mutex_, adopt_lock);
    auto r = cv_.wait(lk);
    RELOCO_ASSERT(r.has_value(), "condvar::wait: condition_variable::wait failed");
    (void)lk.release();
    return Guard(cell);
  }

  /**
   * @brief Sleeps while `pred(T&)` returns `true` (Rust's `wait_while`), then returns the re-acquired guard.
   * `pred` always runs with the lock held and may modify the value.
   */
  template <typename Guard, typename Pred>
  [[nodiscard]] RELOCO_MIGHT_SLEEP Guard wait_while(Guard g, Pred pred) & noexcept RELOCO_NO_THREAD_SAFETY_ANALYSIS {
    check_guard<Guard>();
    auto *cell = take(g);
    unique_lock<mutex> lk(cell->mutex_, adopt_lock);
    auto r = cv_.wait(lk, [&] { return !pred(cell->value_); });
    RELOCO_ASSERT(r.has_value(), "condvar::wait_while: condition_variable::wait failed");
    (void)lk.release();
    return Guard(cell);
  }

  /**
   * @brief Like `wait`, but gives up after @p timeout (Rust's `wait_timeout`). `timed_out` is `true` only if the
   * timeout elapsed; the wait can also end spuriously, so re-check the condition.
   */
  template <typename Guard>
  [[nodiscard]] RELOCO_MIGHT_SLEEP wait_timeout_result<Guard>
  wait_timeout(Guard g, duration timeout) & noexcept RELOCO_NO_THREAD_SAFETY_ANALYSIS {
    check_guard<Guard>();
    auto *cell = take(g);
    unique_lock<mutex> lk(cell->mutex_, adopt_lock);
    auto r = cv_.wait_for(lk, timeout);
    RELOCO_ASSERT(r.has_value(), "condvar::wait_timeout: condition_variable::wait_for failed");
    (void)lk.release();
    return wait_timeout_result<Guard>{Guard(cell), !*r};
  }

  /**
   * @brief Sleeps while `pred(T&)` returns `true`, for at most @p timeout (Rust's `wait_timeout_while`).
   * `timed_out` is `true` only if the timeout elapsed with `pred` still returning `true`.
   */
  template <typename Guard, typename Pred>
  [[nodiscard]] RELOCO_MIGHT_SLEEP wait_timeout_result<Guard>
  wait_timeout_while(Guard g, duration timeout, Pred pred) & noexcept RELOCO_NO_THREAD_SAFETY_ANALYSIS {
    check_guard<Guard>();
    auto *cell = take(g);
    unique_lock<mutex> lk(cell->mutex_, adopt_lock);
    auto r = cv_.wait_for(lk, timeout, [&] { return !pred(cell->value_); });
    RELOCO_ASSERT(r.has_value(), "condvar::wait_timeout_while: condition_variable::wait_for failed");
    (void)lk.release();
    return wait_timeout_result<Guard>{Guard(cell), !*r};
  }

private:
  template <typename Guard> static constexpr void check_guard() noexcept {
    static_assert(std::is_same_v<typename Guard::mutex_type, mutex>,
                  "condvar works only with guarded_mutex<T, reloco::mutex>");
  }

  // Disarms `g` (its destructor must not unlock: the lock is handed to the wait) and returns the owning cell.
  template <typename Guard> static auto *take(Guard &g) noexcept {
    RELOCO_ASSERT(g.cell_ != nullptr, "condvar: guard used after being moved from");
    auto *cell = g.cell_;
    g.cell_ = nullptr;
    return cell;
  }

  condition_variable cv_;
};

} // namespace reloco
