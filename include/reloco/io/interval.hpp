// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file interval.hpp
 * @brief Ticks at a steady rate on a reactor, and what to do about the ones that were missed (tokio's `interval`).
 *
 * @code
 * io::interval<reactor> every_second(r, duration::from_secs(1), io::missed_ticks::skip);
 * for (;;) {
 *   auto t = co_await io::tick(every_second, stop);   // the first one at once
 *   if (!t) break;                                    // operation_canceled
 *   report();
 * }
 * @endcode
 *
 * In C++17, `on_tick` and `start` call a handler instead. Ticks are counted from the first one, not from when the work
 * for the last one ended, so they do not drift. `interval_schedule` is the arithmetic alone, for clocks of your own.
 */

#include "../duration.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../instant.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../value_ptr.hpp"
#include "coroutine.hpp"
#include "reactor.hpp"

#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

/** @brief What happens after work took so long that whole ticks passed meanwhile. */
enum class missed_ticks : std::uint8_t {
  burst, ///< They all come, one right after the other, until the schedule is met again.
  delay, ///< They are dropped, and the ticks go on one period from now.
  skip,  ///< They are dropped, and the ticks go on at the next time that was planned anyway.
};

/** @brief One tick: when it was due, and how many before it were dropped. */
struct interval_tick {
  reloco::instant due;
  std::uint64_t missed;
};

/** @brief When the ticks of an interval are due. */
class interval_schedule {
public:
  /** @brief The first tick is due at @p first. @p period must not be 0. */
  interval_schedule(reloco::instant first, duration period, missed_ticks policy) noexcept
      : next_(first), period_(period), policy_(policy) {
    RELOCO_ASSERT(!period.is_zero(), "io: interval with a zero period");
  }

  [[nodiscard]] reloco::instant next() const noexcept { return next_; }
  [[nodiscard]] duration period() const noexcept { return period_; }

  /** @brief Takes the tick that is due at @p now, which is not before `next()`, and plans the one after it. */
  [[nodiscard]] interval_tick take(reloco::instant now) noexcept {
    RELOCO_DEBUG_ASSERT(!(now < next_), "io: interval tick taken before it is due");
    interval_tick t{next_, 0};
    const std::uint64_t late = policy_ == missed_ticks::burst ? 0 : (now - next_).as_nanos() / period_.as_nanos();
    if (late == 0) {
      next_ = next_ + period_;
      return t;
    }
    t.missed = late;
    t.due = next_ + duration::from_nanos(period_.as_nanos() * late); // at most now
    next_ = (policy_ == missed_ticks::delay ? now : t.due) + period_;
    return t;
  }
  /** @brief Starts over: the next tick is due at @p first. */
  void restart(reloco::instant first) noexcept { next_ = first; }

private:
  reloco::instant next_;
  duration period_;
  missed_ticks policy_;
};

/** @brief Ticks at a steady rate. Use it in one way at a time: `start`, or `co_await tick(...)`. */
template <typename Reactor> class interval {
public:
  using handler_type = inplace_function<void(interval_tick), RELOCO_IO_HANDLER_CAPACITY>;

  /** @brief The first tick is due at once. */
  interval(const Reactor &r RELOCO_LIFETIMEBOUND, duration period, missed_ticks policy = missed_ticks::burst) noexcept
      : interval(r, r.now(), period, policy) {}
  /** @brief The first tick is due at @p first. */
  interval(const Reactor &r RELOCO_LIFETIMEBOUND, reloco::instant first, duration period,
           missed_ticks policy = missed_ticks::burst) noexcept
      : reactor_(std::addressof(r)), schedule_(first, period, policy) {}
  interval(const interval &) = delete;
  interval &operator=(const interval &) = delete;
  ~interval() = default;

  /** @brief The handler, `void(interval_tick) noexcept`. It may call `stop`, but not destroy the interval. Before
   * `start`. */
  template <typename F> void on_tick(F &&f RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    static_assert(std::is_nothrow_invocable_v<F &, interval_tick>,
                  "io: the handler must be callable noexcept with interval_tick");
    handler_ = std::forward<F>(f);
    // The handler reaches this interval through a raw pointer, as its member holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE("an interval does not move, and timer_ dies with it, so its handler never runs on a dead one") {
      const detail::pinned_self<interval> self(this);
      timer_.on_expiry([self]() noexcept { self->expired(); });
    }
  }
  /** @brief Calls the handler at every tick from now on, on the reactor. */
  void start() noexcept {
    RELOCO_ASSERT(static_cast<bool>(handler_), "io: interval started without a handler");
    arm();
  }
  /** @brief No more ticks. Does not wait for a handler running on another thread, which plans the next tick before it
   * begins: from there, call it inside the handler. */
  void stop() const noexcept { (void)timer_.cancel(); }

  /** @brief When the next tick is due. */
  [[nodiscard]] reloco::instant next_due() const noexcept { return schedule_.next(); }
  [[nodiscard]] interval_schedule &schedule() & noexcept RELOCO_LIFETIMEBOUND { return schedule_; }
  /** @brief The next tick is due one period from now. */
  void reset() noexcept { schedule_.restart(get_reactor().now() + schedule_.period()); }
  [[nodiscard]] const Reactor &get_reactor() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which outlives the interval") {
      return *reactor_;
    }
  }

private:
  void arm() noexcept { timer_.start_at(get_reactor(), schedule_.next()); }
  void expired() noexcept {
    const interval_tick t = schedule_.take(get_reactor().now());
    arm(); // first, so that the handler can stop it
    handler_(t);
  }

  value_ptr<const Reactor> reactor_;
  interval_schedule schedule_;
  handler_type handler_{};
  typename Reactor::timer timer_{}; // destroyed first
};

} // namespace reloco::io

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief Awaitable of `tick`. */
template <typename Reactor> class [[nodiscard]] RELOCO_POINTER tick_awaiter {
public:
  tick_awaiter(interval<Reactor> &of RELOCO_LIFETIMEBOUND) noexcept
      : of_(std::addressof(of)), sleep_(sleep_until(of.get_reactor(), of.next_due())) {}
  tick_awaiter(interval<Reactor> &of RELOCO_LIFETIMEBOUND,
               const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept
      : of_(std::addressof(of)), sleep_(sleep_until(of.get_reactor(), of.next_due(), cancel)) {}
  tick_awaiter(const tick_awaiter &) = delete;
  tick_awaiter &operator=(const tick_awaiter &) = delete;

  [[nodiscard]] bool await_ready() noexcept { return sleep_.await_ready(); }
  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    return sleep_.await_suspend(h);
  }
  [[nodiscard]] result<interval_tick> await_resume() noexcept {
    if (auto r = sleep_.await_resume(); !r) {
      return reloco::unexpected(r.error()); // the tick is still to come
    }
    RELOCO_UNSAFE("of_ is the interval tick() took by lifetimebound reference, which outlives this awaiter") {
      return of_->schedule().take(of_->get_reactor().now());
    }
  }

private:
  value_ptr<interval<Reactor>> of_;
  sleep_awaiter<Reactor> sleep_;
};

/** @brief `co_await`: waits for the next tick of @p of. */
template <typename Reactor> tick_awaiter<Reactor> tick(interval<Reactor> &of RELOCO_LIFETIMEBOUND) noexcept {
  return tick_awaiter<Reactor>(of);
}
/** @brief `tick`, ending with `operation_canceled` when @p cancel is emitted; the tick is then still to come. */
template <typename Reactor>
tick_awaiter<Reactor> tick(interval<Reactor> &of RELOCO_LIFETIMEBOUND,
                           const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return tick_awaiter<Reactor>(of, cancel);
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES
