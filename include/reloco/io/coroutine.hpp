// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file coroutine.hpp
 * @brief Coroutines on a `reloco::io` reactor (C++20): `co_await` readiness, time and the reactor itself from a
 * `reloco::task`, and `spawn` tasks onto a reactor.
 *
 * @code
 * reloco::task<void> echo(reactor &r, int fd, reactor::cancel_signal &stop) {
 *   for (;;) {
 *     auto ev = co_await reloco::io::wait_ready(r, fd, reloco::io::interest::readable(), stop);
 *     if (!ev) co_return reloco::unexpected(ev.error()); // operation_canceled once `stop` is emitted
 *     // read and write until EAGAIN ...
 *   }
 * }
 *
 * (void)reloco::io::spawn(r, echo(r, fd, stop));
 * (void)r.run();
 * @endcode
 *
 * Each awaitable holds the reactor objects it needs (a watch, a timer, a completion, a cancel slot) inside itself,
 * that is inside the coroutine frame: waiting allocates nothing. The coroutine is resumed from the reactor
 * callback, on whichever thread runs it, and keeps running there until it next suspends.
 *
 * Every wait takes an optional `cancel_signal`. If the signal is emitted (before or during the wait), the wait
 * ends with `error::operation_canceled` and its watch or timer is cancelled. A signal can be shared by every wait of
 * a connection or a request.
 *
 * Destroying a suspended task cancels the wait it is in. With `multi_threaded`, do that only when nothing can
 * resume it concurrently (after emitting its cancel signal and letting it finish, or from the reactor's thread in a
 * single-threaded reactor).
 *
 * Empty unless `RELOCO_HAS_COROUTINES`.
 */

#include "../coroutine.hpp"

#if RELOCO_HAS_COROUTINES

#include "../value_ptr.hpp"
#include "reactor.hpp"

#include <atomic>
#include <coroutine>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail {

/**
 * @brief Who resumes a waiting coroutine. Two parties take part: the code that sets the wait up
 * (`await_suspend`) and the one event that ends it (readiness, expiry or cancellation; `claim` picks one). The
 * second of the two to finish resumes the coroutine, so an event that fires on another thread while the wait is
 * still being set up never resumes a coroutine that is not suspended yet.
 */
class wait_sync {
public:
  void set_handle(std::coroutine_handle<> h) noexcept { handle_ = h; }

  /** @brief The event side: true for the first event only. */
  [[nodiscard]] bool claim() noexcept { return !claimed_.exchange(true, std::memory_order_acq_rel); }

  /** @brief The event side, after `claim` and storing the outcome. May resume (and so destroy) the awaiter. */
  void complete() noexcept {
    const std::coroutine_handle<> h = handle_; // read before the countdown: afterwards *this may be gone
    if (parties_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      h.resume();
    }
  }

  /** @brief The setup side, last thing in `await_suspend`: true to stay suspended, false if the event already
   * completed (resume at once). */
  [[nodiscard]] bool finish_setup() noexcept { return parties_.fetch_sub(1, std::memory_order_acq_rel) != 1; }

private:
  std::coroutine_handle<> handle_{};
  std::atomic<int> parties_{2};
  std::atomic<bool> claimed_{false};
};

} // namespace detail

// ---- readiness --------------------------------------------------------------------------------------------------

/** @brief Awaitable of `wait_ready`: one oneshot watch, resumed with the events or with an error. */
template <typename Reactor> class [[nodiscard]] ready_awaiter {
public:
  using source_type = typename Reactor::platform_type::source_type;

  ready_awaiter(Reactor &r RELOCO_LIFETIMEBOUND, source_type source, interest what,
                value_ptr<typename Reactor::cancel_signal> cancel) noexcept
      : reactor_(std::addressof(r)), source_(source), what_(what), cancel_(cancel) {}
  ready_awaiter(const ready_awaiter &) = delete;
  ready_awaiter &operator=(const ready_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> h) noexcept {
    sync_.set_handle(h);
    watch_.on_ready([this](io_events ev) noexcept { on_ready(ev); });
    if (cancel_) {
      slot_.on_cancel([this]() noexcept { on_cancel(); });
      slot_.connect(*cancel_); // runs soon if already emitted
    }
    if (auto armed = watch_.arm(*reactor_, source_, what_, trigger::oneshot); !armed && sync_.claim()) {
      outcome_ = reloco::unexpected(armed.error());
      (void)slot_.disconnect();
      return false; // never suspended: nobody else will complete
    }
    return sync_.finish_setup(); // nothing of *this after this line
  }

  [[nodiscard]] result<io_events> await_resume() noexcept { return outcome_; }

private:
  void on_ready(io_events ev) noexcept {
    if (!sync_.claim()) {
      return;
    }
    outcome_ = ev;
    (void)slot_.disconnect();
    sync_.complete();
  }
  void on_cancel() noexcept {
    if (!sync_.claim()) {
      return;
    }
    outcome_ = reloco::unexpected(error::operation_canceled);
    (void)watch_.cancel();
    sync_.complete();
  }

  value_ptr<Reactor> reactor_;
  source_type source_;
  interest what_;
  value_ptr<typename Reactor::cancel_signal> cancel_;
  result<io_events> outcome_{reloco::unexpected(error::invalid_state)};
  detail::wait_sync sync_{};
  typename Reactor::watch watch_{};
  typename Reactor::cancel_slot slot_{};
};

/** @brief `co_await`: waits until @p source has one of @p what (or `error`/`hangup`). Yields the events, or
 * `operation_canceled`, or the platform's error from arming the watch. */
template <typename Reactor>
ready_awaiter<Reactor> wait_ready(Reactor &r RELOCO_LIFETIMEBOUND, typename Reactor::platform_type::source_type source,
                                  interest what) noexcept {
  return ready_awaiter<Reactor>(r, source, what, nullptr);
}
/** @brief `wait_ready` that also ends, with `operation_canceled`, when @p cancel is emitted. */
template <typename Reactor>
ready_awaiter<Reactor> wait_ready(Reactor &r RELOCO_LIFETIMEBOUND, typename Reactor::platform_type::source_type source,
                                  interest what,
                                  typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return ready_awaiter<Reactor>(r, source, what, std::addressof(cancel));
}

// ---- time -------------------------------------------------------------------------------------------------------

/** @brief Awaitable of `sleep_until`/`sleep_for`: one timer. */
template <typename Reactor> class [[nodiscard]] sleep_awaiter {
public:
  sleep_awaiter(Reactor &r RELOCO_LIFETIMEBOUND, reloco::instant deadline,
                value_ptr<typename Reactor::cancel_signal> cancel) noexcept
      : reactor_(std::addressof(r)), deadline_(deadline), cancel_(cancel) {}
  sleep_awaiter(const sleep_awaiter &) = delete;
  sleep_awaiter &operator=(const sleep_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> h) noexcept {
    sync_.set_handle(h);
    timer_.on_expiry([this]() noexcept { on_expiry(); });
    if (cancel_) {
      slot_.on_cancel([this]() noexcept { on_cancel(); });
      slot_.connect(*cancel_);
    }
    timer_.start_at(*reactor_, deadline_);
    return sync_.finish_setup();
  }

  [[nodiscard]] result<void> await_resume() noexcept { return outcome_; }

private:
  void on_expiry() noexcept {
    if (!sync_.claim()) {
      return;
    }
    outcome_ = {};
    (void)slot_.disconnect();
    sync_.complete();
  }
  void on_cancel() noexcept {
    if (!sync_.claim()) {
      return;
    }
    outcome_ = reloco::unexpected(error::operation_canceled);
    (void)timer_.cancel();
    sync_.complete();
  }

  value_ptr<Reactor> reactor_;
  reloco::instant deadline_;
  value_ptr<typename Reactor::cancel_signal> cancel_;
  result<void> outcome_{reloco::unexpected(error::invalid_state)};
  detail::wait_sync sync_{};
  typename Reactor::timer timer_{};
  typename Reactor::cancel_slot slot_{};
};

/** @brief `co_await`: resumes at @p deadline on the reactor's clock. Yields success or `operation_canceled`. */
template <typename Reactor>
sleep_awaiter<Reactor> sleep_until(Reactor &r RELOCO_LIFETIMEBOUND, reloco::instant deadline) noexcept {
  return sleep_awaiter<Reactor>(r, deadline, nullptr);
}
template <typename Reactor>
sleep_awaiter<Reactor> sleep_until(Reactor &r RELOCO_LIFETIMEBOUND, reloco::instant deadline,
                                   typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return sleep_awaiter<Reactor>(r, deadline, std::addressof(cancel));
}
/** @brief `co_await`: resumes after @p d. */
template <typename Reactor> sleep_awaiter<Reactor> sleep_for(Reactor &r RELOCO_LIFETIMEBOUND, duration d) noexcept {
  return sleep_awaiter<Reactor>(r, r.now() + d, nullptr);
}
template <typename Reactor>
sleep_awaiter<Reactor> sleep_for(Reactor &r RELOCO_LIFETIMEBOUND, duration d,
                                 typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return sleep_awaiter<Reactor>(r, r.now() + d, std::addressof(cancel));
}

// ---- schedule ---------------------------------------------------------------------------------------------------

/** @brief Awaitable of `schedule`: one completion. */
template <typename Reactor> class [[nodiscard]] schedule_awaiter {
public:
  explicit schedule_awaiter(Reactor &r RELOCO_LIFETIMEBOUND) noexcept : completion_(r) {}
  schedule_awaiter(const schedule_awaiter &) = delete;
  schedule_awaiter &operator=(const schedule_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }
  void await_suspend(std::coroutine_handle<> h) noexcept {
    completion_.on_run([h]() noexcept { h.resume(); });
    (void)completion_.post(); // nothing of *this afterwards: it may already have run
  }
  void await_resume() const noexcept {}

private:
  typename Reactor::completion completion_;
};

/**
 * @brief `co_await`: continues the coroutine from the reactor: on one of its threads, after the callbacks already
 * queued. Use it to move onto the reactor from elsewhere, or to let other work run in a long computation.
 */
template <typename Reactor> schedule_awaiter<Reactor> schedule(Reactor &r RELOCO_LIFETIMEBOUND) noexcept {
  return schedule_awaiter<Reactor>(r);
}

// ---- spawn ------------------------------------------------------------------------------------------------------

namespace detail {

/** @brief A fire-and-forget coroutine: starts at once, frees its own frame when it ends. */
struct detached {
  struct promise_type : reloco::detail::coro_promise_base {
    detached get_return_object() noexcept { return detached{true}; }
    static detached get_return_object_on_allocation_failure() noexcept { return detached{false}; }
    std::suspend_never initial_suspend() noexcept { return {}; }
    std::suspend_never final_suspend() noexcept { return {}; }
    void return_void() noexcept {}
    [[noreturn]] void unhandled_exception() noexcept { RELOCO_TRAP(); }
  };
  bool started{false};
};

struct ignore_result {
  template <typename R> void operator()(R &&) const noexcept {}
};

template <typename Reactor, typename T, typename Done>
detached run_detached(Reactor &r, reloco::task<T> t, Done done) noexcept {
  typename Reactor::work_guard guard(r); // run() keeps going while the task lives, whatever it waits for
  co_await schedule(r);                  // start on the reactor
  auto outcome = co_await std::move(t);
  done(std::move(outcome));
}

} // namespace detail

/**
 * @brief Runs @p t on @p r, detached: it starts from the reactor (not inside this call), keeps `run` from
 * returning until it finishes, and then calls @p done with its `result<T>` (on the reactor) and frees itself.
 * @return `allocation_failed` if the frame could not be allocated (the task is then dropped unrun).
 */
template <typename Reactor, typename T, typename Done = detail::ignore_result>
result<void> spawn(Reactor &r, reloco::task<T> t, Done done = {}) noexcept {
  static_assert(std::is_nothrow_invocable_v<Done &, result<T> &&>,
                "io::spawn: `done` must be callable noexcept with result<T>");
  if (!detail::run_detached(r, std::move(t), std::move(done)).started) {
    return reloco::unexpected(error::allocation_failed);
  }
  return {};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES
