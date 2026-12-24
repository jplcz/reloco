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
 * callback, on whichever thread runs it, and keeps running there until it next suspends. With `multi_threaded` the
 * coroutine therefore moves between threads and must be Send, as Rust requires of a future spawned on a
 * multi-threaded runtime: nothing it holds across a `co_await` may be tied to one thread (an `rc`, a lock guard, a
 * raw pointer into thread-local data). reloco-tidy checks it (rule T4): each awaiter here states on its handle
 * parameter that a multi-threaded reactor resumes the coroutine on another thread, and what the coroutine holds
 * across that `co_await` must be Send.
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

#include "../array.hpp"
#include "../lifetime.hpp"
#include "../tuple.hpp"
#include "../value_ptr.hpp"
#include "reactor.hpp"

#include <atomic>
#include <coroutine>
#include <cstddef>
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
  void set_handle(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { handle_ = h; }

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
template <typename Reactor> class [[nodiscard]] RELOCO_POINTER ready_awaiter {
public:
  using source_type = typename Reactor::platform_type::source_type;

  ready_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, source_type source, interest what,
                value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), source_(source), what_(what), cancel_(cancel) {}
  ready_awaiter(const ready_awaiter &) = delete;
  ready_awaiter &operator=(const ready_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    // The handlers reach this awaiter through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this awaiter does not move while suspended (its coroutine frame holds it), and what holds its handlers dies "
        "with it, so they never run on a dead awaiter") {
      const detail::pinned_self<ready_awaiter> self(this);
      watch_.on_ready([self](io_events ev) noexcept { self->on_ready(ev); });
      if (cancel_) {
        slot_.on_cancel([self]() noexcept { self->on_cancel(); });
      }
    }
    if (cancel_) {
      RELOCO_UNSAFE(
          "cancel_ is not null (checked above) and is the signal wait_ready/sleep_until took by lifetimebound "
          "reference, which outlives this awaiter; the slot disconnects when the awaiter settles or dies") {
        slot_.connect(*cancel_);
      } // runs soon if already emitted
    }
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which is lifetimebound to this awaiter") {
      if (auto armed = watch_.arm(*reactor_, source_, what_, trigger::oneshot); !armed && sync_.claim()) {
        outcome_ = reloco::unexpected(armed.error());
        (void)slot_.disconnect();
        return false; // never suspended: nobody else will complete
      }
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

  value_ptr<const Reactor> reactor_;
  source_type source_;
  interest what_;
  value_ptr<const typename Reactor::cancel_signal> cancel_;
  result<io_events> outcome_{reloco::unexpected(error::invalid_state)};
  detail::wait_sync sync_{};
  typename Reactor::watch watch_{};
  typename Reactor::cancel_slot slot_{};
};

/** @brief `co_await`: waits until @p source has one of @p what (or `error`/`hangup`). Yields the events, or
 * `operation_canceled`, or the platform's error from arming the watch. */
template <typename Reactor>
ready_awaiter<Reactor> wait_ready(const Reactor &r RELOCO_LIFETIMEBOUND,
                                  typename Reactor::platform_type::source_type source, interest what) noexcept {
  return ready_awaiter<Reactor>(r, source, what, nullptr);
}
/** @brief `wait_ready` that also ends, with `operation_canceled`, when @p cancel is emitted. */
template <typename Reactor>
ready_awaiter<Reactor> wait_ready(const Reactor &r RELOCO_LIFETIMEBOUND,
                                  typename Reactor::platform_type::source_type source, interest what,
                                  const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return ready_awaiter<Reactor>(r, source, what, std::addressof(cancel));
}

// ---- time -------------------------------------------------------------------------------------------------------

/** @brief Awaitable of `sleep_until`/`sleep_for`: one timer. */
template <typename Reactor> class [[nodiscard]] RELOCO_POINTER sleep_awaiter {
public:
  sleep_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, reloco::instant deadline,
                value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), deadline_(deadline), cancel_(cancel) {}
  sleep_awaiter(const sleep_awaiter &) = delete;
  sleep_awaiter &operator=(const sleep_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    // The handlers reach this awaiter through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this awaiter does not move while suspended (its coroutine frame holds it), and what holds its handlers dies "
        "with it, so they never run on a dead awaiter") {
      const detail::pinned_self<sleep_awaiter> self(this);
      timer_.on_expiry([self]() noexcept { self->on_expiry(); });
      if (cancel_) {
        slot_.on_cancel([self]() noexcept { self->on_cancel(); });
      }
    }
    if (cancel_) {
      RELOCO_UNSAFE(
          "cancel_ is not null (checked above) and is the signal wait_ready/sleep_until took by lifetimebound "
          "reference, which outlives this awaiter; the slot disconnects when the awaiter settles or dies") {
        slot_.connect(*cancel_);
      }
    }
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which is lifetimebound to this awaiter") {
      timer_.start_at(*reactor_, deadline_);
    }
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

  value_ptr<const Reactor> reactor_;
  reloco::instant deadline_;
  value_ptr<const typename Reactor::cancel_signal> cancel_;
  result<void> outcome_{reloco::unexpected(error::invalid_state)};
  detail::wait_sync sync_{};
  typename Reactor::timer timer_{};
  typename Reactor::cancel_slot slot_{};
};

/** @brief `co_await`: resumes at @p deadline on the reactor's clock. Yields success or `operation_canceled`. */
template <typename Reactor>
sleep_awaiter<Reactor> sleep_until(const Reactor &r RELOCO_LIFETIMEBOUND, reloco::instant deadline) noexcept {
  return sleep_awaiter<Reactor>(r, deadline, nullptr);
}
template <typename Reactor>
sleep_awaiter<Reactor> sleep_until(const Reactor &r RELOCO_LIFETIMEBOUND, reloco::instant deadline,
                                   const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return sleep_awaiter<Reactor>(r, deadline, std::addressof(cancel));
}
/** @brief `co_await`: resumes after @p d. */
template <typename Reactor>
sleep_awaiter<Reactor> sleep_for(const Reactor &r RELOCO_LIFETIMEBOUND, duration d) noexcept {
  return sleep_awaiter<Reactor>(r, r.now() + d, nullptr);
}
template <typename Reactor>
sleep_awaiter<Reactor> sleep_for(const Reactor &r RELOCO_LIFETIMEBOUND, duration d,
                                 const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return sleep_awaiter<Reactor>(r, r.now() + d, std::addressof(cancel));
}

// ---- event ------------------------------------------------------------------------------------------------------

/** @brief Awaitable of `wait_event`: one event waiter. */
template <typename Reactor> class [[nodiscard]] RELOCO_POINTER event_awaiter {
public:
  event_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, const typename Reactor::event &ev RELOCO_LIFETIMEBOUND,
                value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : event_(std::addressof(ev)), cancel_(cancel), waiter_(r) {}
  event_awaiter(const event_awaiter &) = delete;
  event_awaiter &operator=(const event_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept {
    RELOCO_UNSAFE("event_ was taken from wait_event's lifetimebound event, which outlives this awaiter") {
      return event_->is_set();
    }
  }

  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    // The handlers reach this awaiter through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this awaiter does not move while suspended (its coroutine frame holds it), and what holds its handlers dies "
        "with it, so they never run on a dead awaiter") {
      const detail::pinned_self<event_awaiter> self(this);
      waiter_.on_set([self]() noexcept { self->on_set(); });
      if (cancel_) {
        slot_.on_cancel([self]() noexcept { self->on_cancel(); });
      }
    }
    if (cancel_) {
      RELOCO_UNSAFE("cancel_ is not null (checked above) and is the signal wait_event took by lifetimebound "
                    "reference, which outlives this awaiter; the slot disconnects when the awaiter settles or dies") {
        slot_.connect(*cancel_);
      }
    }
    RELOCO_UNSAFE("event_ was taken from wait_event's lifetimebound event, which outlives this awaiter") {
      waiter_.wait(*event_);
    }
    return sync_.finish_setup();
  }

  [[nodiscard]] result<void> await_resume() noexcept { return outcome_; }

private:
  void on_set() noexcept {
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
    (void)waiter_.cancel();
    sync_.complete();
  }

  value_ptr<const typename Reactor::event> event_;
  value_ptr<const typename Reactor::cancel_signal> cancel_;
  result<void> outcome_{};
  detail::wait_sync sync_{};
  typename Reactor::event_waiter waiter_;
  typename Reactor::cancel_slot slot_{};
};

/** @brief `co_await`: resumes once @p ev is set (at once if it already is). Yields success or
 * `operation_canceled`. For a time limit: `with_timeout(r, d, [&](auto &sig) { return wait_event(r, ev, sig); })`. */
template <typename Reactor>
event_awaiter<Reactor> wait_event(const Reactor &r RELOCO_LIFETIMEBOUND,
                                  const typename Reactor::event &ev RELOCO_LIFETIMEBOUND) noexcept {
  return event_awaiter<Reactor>(r, ev, nullptr);
}
/** @brief `wait_event` that also ends, with `operation_canceled`, when @p cancel is emitted. */
template <typename Reactor>
event_awaiter<Reactor> wait_event(const Reactor &r RELOCO_LIFETIMEBOUND,
                                  const typename Reactor::event &ev RELOCO_LIFETIMEBOUND,
                                  const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return event_awaiter<Reactor>(r, ev, std::addressof(cancel));
}

// ---- schedule ---------------------------------------------------------------------------------------------------

/** @brief Awaitable of `schedule`: one completion. */
template <typename Reactor> class [[nodiscard]] schedule_awaiter {
public:
  explicit schedule_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : completion_(r) {}
  schedule_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND,
                   const typename Reactor::strand &s RELOCO_LIFETIMEBOUND) noexcept
      : completion_(r, s) {}
  schedule_awaiter(const schedule_awaiter &) = delete;
  schedule_awaiter &operator=(const schedule_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }
  void await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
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
template <typename Reactor> schedule_awaiter<Reactor> schedule(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept {
  return schedule_awaiter<Reactor>(r);
}

/**
 * @brief `co_await`: continues the coroutine on @p s. The code from here to the coroutine's next suspension runs
 * as a callback of the strand, so never concurrently with the strand's other objects, or with another coroutine
 * doing the same. After the next `co_await` it is off the strand again: `schedule(r, s)` once more to get back.
 */
template <typename Reactor>
schedule_awaiter<Reactor> schedule(const Reactor &r RELOCO_LIFETIMEBOUND,
                                   const typename Reactor::strand &s RELOCO_LIFETIMEBOUND) noexcept {
  return schedule_awaiter<Reactor>(r, s);
}

// ---- timeouts ---------------------------------------------------------------------------------------------------

/**
 * @brief Awaitable of `with_timeout`/`with_deadline`: a private cancel signal, a timer that emits it at the
 * deadline, and the wrapped awaitable, built by the caller's function around that signal.
 */
template <typename Reactor, typename Inner> class [[nodiscard]] RELOCO_POINTER timeout_awaiter {
public:
  template <typename Make>
  timeout_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, reloco::instant deadline, Make &make,
                  value_ptr<const typename Reactor::cancel_signal> outer RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), deadline_(deadline), outer_(outer), signal_(r), inner_(make(signal_)) {}
  timeout_awaiter(const timeout_awaiter &) = delete;
  timeout_awaiter &operator=(const timeout_awaiter &) = delete;
  timeout_awaiter(timeout_awaiter &&) = delete;
  timeout_awaiter &operator=(timeout_awaiter &&) = delete;
  ~timeout_awaiter() = default;

  [[nodiscard]] bool await_ready() noexcept {
    // The handlers reach this awaiter through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this awaiter does not move while suspended (its coroutine frame holds it), and what holds its handlers dies "
        "with it, so they never run on a dead awaiter") {
      const detail::pinned_self<timeout_awaiter> self(this);
      timer_.on_expiry([self]() noexcept {
        self->expired_.store(true, std::memory_order_release);
        (void)self->signal_.emit();
      });
      if (outer_) {
        outer_slot_.on_cancel([self]() noexcept { (void)self->signal_.emit(); });
      }
    }
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which is lifetimebound to this awaiter") {
      timer_.start_at(*reactor_, deadline_);
    }
    if (outer_) {
      RELOCO_UNSAFE("outer_ is not null (checked above) and is the signal timeout took by lifetimebound reference, "
                    "which outlives this awaiter") {
        outer_slot_.connect(*outer_);
      }
    }
    return inner_.await_ready();
  }

  template <typename H>
  decltype(auto) await_suspend(H h RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    return inner_.await_suspend(h);
  }

  /** @brief The wrapped awaitable's result, with `operation_canceled` turned into `timed_out` when the deadline
   * passed first. */
  [[nodiscard]] auto await_resume() noexcept {
    auto r = inner_.await_resume();
    if (!r && r.error() == error::operation_canceled && expired_.load(std::memory_order_acquire)) {
      return decltype(r)(reloco::unexpected(error::timed_out));
    }
    return r;
  }

private:
  // Destroyed in reverse: the wrapped awaitable (and its slot on signal_) first, signal_ last.
  value_ptr<const Reactor> reactor_;
  reloco::instant deadline_;
  value_ptr<const typename Reactor::cancel_signal> outer_;
  std::atomic<bool> expired_{false};
  typename Reactor::cancel_signal signal_;
  typename Reactor::timer timer_{};
  typename Reactor::cancel_slot outer_slot_{};
  Inner inner_;
};

namespace detail {
template <typename Reactor, typename Make>
using timeout_inner_t = std::invoke_result_t<Make &, const typename Reactor::cancel_signal &>;
}

/**
 * @brief `co_await`: the awaitable that @p make builds around a cancel signal, ended with `timed_out` if it has not
 * finished by @p deadline.
 *
 * @code
 * auto n = co_await io::with_timeout(r, reloco::duration::from_secs(5),
 *                                    [&](auto &sig) noexcept { return io::async_read_some(r, fd, buf, sig); });
 * @endcode
 *
 * @p make is called once, at once, with the signal; the wrapped wait must take it (every reactor wait does).
 */
template <typename Reactor, typename Make>
timeout_awaiter<Reactor, detail::timeout_inner_t<Reactor, Make>>
with_deadline(const Reactor &r RELOCO_LIFETIMEBOUND, reloco::instant deadline, Make make) noexcept {
  return {r, deadline, make, nullptr};
}
/** @brief `with_deadline` that also ends, with `operation_canceled`, when @p cancel is emitted. */
template <typename Reactor, typename Make>
timeout_awaiter<Reactor, detail::timeout_inner_t<Reactor, Make>>
with_deadline(const Reactor &r RELOCO_LIFETIMEBOUND, reloco::instant deadline, Make make,
              const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return {r, deadline, make, std::addressof(cancel)};
}
/** @brief `with_deadline(r, r.now() + d, make)`. */
template <typename Reactor, typename Make>
timeout_awaiter<Reactor, detail::timeout_inner_t<Reactor, Make>> with_timeout(const Reactor &r RELOCO_LIFETIMEBOUND,
                                                                              duration d, Make make) noexcept {
  return {r, r.now() + d, make, nullptr};
}
template <typename Reactor, typename Make>
timeout_awaiter<Reactor, detail::timeout_inner_t<Reactor, Make>>
with_timeout(const Reactor &r RELOCO_LIFETIMEBOUND, duration d, Make make,
             const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return {r, r.now() + d, make, std::addressof(cancel)};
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

template <typename Reactor, typename T, bool Local, typename Done>
detached run_detached(const Reactor &r,
                      reloco::task<T, Local> t RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)
                          RELOCO_MAY_MIGRATE_IF(handlers_cross_threads<Reactor>),
                      Done done RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  typename Reactor::work_guard guard(r); // run() keeps going while the task lives, whatever it waits for
  co_await schedule(r);                  // start on the reactor
  auto outcome = co_await std::move(t);
  done(std::move(outcome));
}

} // namespace detail

/**
 * @brief Runs @p t on @p r, detached: it starts from the reactor (not inside this call), keeps `run` from
 * returning until it finishes, and then calls @p done with its `result<T>` (on the reactor) and frees itself.
 * A `local_task` (one that never leaves its thread) runs only on a single-threaded reactor.
 * @return `allocation_failed` if the frame could not be allocated (the task is then dropped unrun).
 */
template <typename Reactor, typename T, bool Local, typename Done = detail::ignore_result>
result<void> spawn(const Reactor &r,
                   reloco::task<T, Local> t RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)
                       RELOCO_MAY_MIGRATE_IF(handlers_cross_threads<Reactor>),
                   Done done RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>) = {}) noexcept {
  static_assert(std::is_nothrow_invocable_v<Done &, result<T> &&>,
                "io::spawn: `done` must be callable noexcept with result<T>");
  static_assert(!Local || !handlers_cross_threads<Reactor>,
                "io::spawn: a local_task stays on one thread; run it on a single-threaded reactor");
  if (!detail::run_detached(r, std::move(t), std::move(done)).started) {
    return reloco::unexpected(error::allocation_failed);
  }
  return {};
}

// ---- task handle ------------------------------------------------------------------------------------------------

/**
 * @brief A task the caller owns while it runs on a single-threaded reactor (tokio's `JoinHandle` with `abort`, on a
 * `LocalSet`): `spawn` starts it from the reactor, `join` waits for its `result<T>`, and `abort` ends it early.
 *
 * `abort` destroys the suspended task from the reactor loop, never from inside the task: the waits it was in are
 * cancelled (their awaiters cancel their watches and timers), its locals are destroyed, and it finishes with
 * `operation_canceled`. While a task runs, the handle keeps `run` from returning. The handle must outlive the task
 * or end it: destroying a handle whose task still runs destroys the task at once, so do not destroy the handle from
 * inside its own task.
 */
template <typename Reactor, typename T = void> class RELOCO_POINTER task_handle {
  static_assert(!handlers_cross_threads<Reactor>,
                "io::task_handle: a handle ends its task from the reactor's own thread; single-threaded reactors only");

public:
  explicit task_handle(const Reactor &r RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : reactor_(std::addressof(r)), start_(r), reap_(r), finished_(r) {
    // The handlers reach this handle through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("a task_handle does not move (it is neither copyable nor movable), and its start_ and reap_ "
                  "callbacks die with it, so they never run on a dead handle") {
      auto *const self = this;
      start_.on_run([self]() noexcept { self->driver_.resume(); });
      reap_.on_run([self]() noexcept { self->reap(); });
    }
  }
  ~task_handle() { driver_ = reloco::local_task<void>{}; } // a running task is destroyed with it
  task_handle(const task_handle &) = delete;
  task_handle &operator=(const task_handle &) = delete;

  /** @brief Runs @p t (from the reactor, not inside this call). `busy` if a task still runs;
   * `allocation_failed` if the frame that drives it could not be allocated. */
  template <bool Local> [[nodiscard]] result<void> spawn(reloco::task<T, Local> t) noexcept {
    if (running_) {
      return reloco::unexpected(error::busy);
    }
    driver_ = drive<Local>(this, std::move(t));
    if (driver_.done()) {
      return reloco::unexpected(error::allocation_failed);
    }
    outcome_ = reloco::unexpected(error::invalid_state);
    finished_.reset();
    running_ = true;
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which the handle borrows") {
      guard_.emplace(*reactor_);
    }
    (void)start_.post();
    return {};
  }

  /** @brief Started and not yet finished. */
  [[nodiscard]] bool running() const noexcept { return running_; }

  /** @brief Ends the task from the reactor loop with `operation_canceled`, if it has not finished by then. */
  void abort() const noexcept {
    if (running_) {
      (void)reap_.post();
    }
  }

  /** @brief Ends the task now, like `abort` but at once: for code outside the task (never the task itself, nor
   * anything it calls), which needs it gone before going on (a `stop()` followed by a new `spawn`). */
  void abort_now() noexcept { reap(); }

  /** @brief Set when the task finishes; for a C++17 `event_waiter`. */
  [[nodiscard]] const typename Reactor::event &finished() const & noexcept RELOCO_LIFETIMEBOUND { return finished_; }

  /** @brief The outcome, once finished (moved out: a second call yields `invalid_state`). */
  [[nodiscard]] result<T> take() noexcept { return std::exchange(outcome_, reloco::unexpected(error::invalid_state)); }

  /** @brief `co_await`: waits until the task finishes, and yields its outcome (`take`). */
  [[nodiscard]] reloco::local_task<T> join() noexcept {
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which the handle borrows") {
      auto w = co_await wait_event(*reactor_, finished_);
      co_await std::move(w);
    }
    auto r = take();
    co_return co_await std::move(r); // the task's error ends join() with it
  }

private:
  template <bool Local> static reloco::local_task<void> drive(task_handle *self, reloco::task<T, Local> t) noexcept {
    auto outcome = co_await std::move(t);
    RELOCO_UNSAFE("self is the handle that owns this driver, and the handle destroys the driver before it dies") {
      self->end(std::move(outcome));
    }
  }

  /** @brief From the driver, as the task finishes (the driver then runs to its end; it is destroyed later). */
  void end(result<T> &&outcome) noexcept {
    running_ = false;
    outcome_ = std::move(outcome);
    guard_.reset();
    finished_.set();
  }
  /** @brief From the reactor loop, never inside the task: destroys the suspended task and the waits it is in. */
  void reap() noexcept {
    if (!running_) {
      return; // finished before the abort ran
    }
    (void)start_.cancel();
    driver_ = reloco::local_task<void>{};
    end(reloco::unexpected(error::operation_canceled));
  }

  value_ptr<const Reactor> reactor_;
  reloco::local_task<void> driver_{};
  result<T> outcome_{reloco::unexpected(error::invalid_state)};
  reloco::optional<typename Reactor::work_guard> guard_{};
  typename Reactor::completion start_;
  typename Reactor::completion reap_;
  typename Reactor::event finished_;
  bool running_{false};
};

// ---- when_all / when_any ---------------------------------------------------------------------------------------

namespace detail {

/** @brief Counts children still running, plus one for the parent's setup; whoever brings it to zero resumes the
 * parent. */
class join_counter {
public:
  void start(std::coroutine_handle<> parent RELOCO_LIFETIME_CAPTURE_BY_THIS, std::size_t children) noexcept {
    parent_ = parent;
    pending_.store(children + 1, std::memory_order_relaxed);
  }
  void arrive() noexcept {
    const std::coroutine_handle<> parent = parent_;
    if (pending_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      parent.resume();
    }
  }
  /** @brief The parent's setup is done: true to stay suspended. */
  [[nodiscard]] bool setup_done() noexcept { return pending_.fetch_sub(1, std::memory_order_acq_rel) != 1; }

private:
  std::coroutine_handle<> parent_{};
  std::atomic<std::size_t> pending_{0};
};

/**
 * @brief A task `when_all` or `when_any` hands to the child coroutine that runs it. The child cannot see where the
 * task was made; the `co_await` on the group could, and checked every task Send where one of them may finish on
 * another thread (rule T4). This type carries that to the child.
 */
// Name Task when making one: clang deduces it only since version 17.
template <typename Task> struct joined_task {
  Task task;
};

template <std::size_t I, typename State, typename T>
detached when_all_child(State &st, joined_task<reloco::task<T>> t) noexcept {
  auto r = co_await std::move(t.task);
  st.results.template get<I>() = std::move(r);
  st.join.arrive();
}

template <typename... T> struct when_all_state {
  tuple<result<T>...> results{result<T>(reloco::unexpected(error::invalid_state))...};
  join_counter join{};
};

} // namespace detail

/** @brief Awaitable of `when_all`. */
template <typename... T> class [[nodiscard]] when_all_awaiter {
public:
  explicit when_all_awaiter(reloco::task<T> &&...tasks) noexcept : tasks_(std::move(tasks)...) {}
  when_all_awaiter(const when_all_awaiter &) = delete;
  when_all_awaiter &operator=(const when_all_awaiter &) = delete;
  when_all_awaiter(when_all_awaiter &&) = delete;
  when_all_awaiter &operator=(when_all_awaiter &&) = delete;
  ~when_all_awaiter() = default;

  [[nodiscard]] bool await_ready() const noexcept { return sizeof...(T) == 0; }
  bool await_suspend(std::coroutine_handle<> parent RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    state_.join.start(parent, sizeof...(T));
    start_all(std::index_sequence_for<T...>{});
    return state_.join.setup_done();
  }
  [[nodiscard]] tuple<result<T>...> await_resume() noexcept {
    RELOCO_UNSAFE("the coroutine resumes its awaiter once: the results are taken once, and nothing reads them after") {
      return std::move(state_.results);
    }
  }

private:
  template <std::size_t... I> void start_all(std::index_sequence<I...>) noexcept { (start<I>(), ...); }
  template <std::size_t I> void start() noexcept {
    bool started = false;
    RELOCO_UNSAFE("await_suspend runs once: each task is handed to its child once, and tasks_ is not used after") {
      started =
          detail::when_all_child<I>(state_,
                                    detail::joined_task<std::remove_reference_t<decltype(tasks_.template get<I>())>>{
                                        std::move(tasks_.template get<I>())})
              .started;
    }
    if (!started) {
      state_.results.template get<I>() = reloco::unexpected(error::allocation_failed);
      state_.join.arrive();
    }
  }

  tuple<reloco::task<T>...> tasks_;
  detail::when_all_state<T...> state_{};
};

/**
 * @brief `co_await`: runs every task at once and yields a `tuple` of their `result`s when all have finished.
 *
 * The tasks start inside the `co_await`, on the awaiting thread, and each runs until it first suspends; the
 * awaiting coroutine resumes on the thread that finishes the last one. Each task needs a small frame of its own to
 * be watched in (`allocation_failed` in its slot if that cannot be allocated). Not tied to a reactor.
 *
 * @code
 * auto [a, b] = co_await io::when_all(fetch(r, x), fetch(r, y));
 * @endcode
 */
template <typename... T> when_all_awaiter<T...> when_all(reloco::task<T>... tasks) noexcept {
  return when_all_awaiter<T...>(std::move(tasks)...);
}

/** @brief What `when_any` yields: which task finished first, and its result. */
template <typename T> struct when_any_result {
  std::size_t index;
  result<T> value;
};

namespace detail {

template <typename Signal, typename T> struct RELOCO_POINTER when_any_state {
  static constexpr std::size_t none = ~std::size_t{0};
  value_ptr<Signal> signal{};
  std::atomic<std::size_t> winner{none};
  result<T> value{reloco::unexpected(error::invalid_state)};
  join_counter join{};
};

template <typename State, typename T>
detached when_any_child(State &st, joined_task<reloco::task<T>> t, std::size_t i) noexcept {
  auto r = co_await std::move(t.task);
  std::size_t expected = State::none;
  if (st.winner.compare_exchange_strong(expected, i, std::memory_order_acq_rel)) {
    st.value = std::move(r);
    RELOCO_UNSAFE("st.signal is the signal when_any_awaiter's constructor took by lifetimebound reference; the awaiter "
                  "waits on st.join until every child has arrived") {
      (void)st.signal->emit();
    } // tell the others to stop
  }
  st.join.arrive();
}

} // namespace detail

/** @brief Awaitable of `when_any`. */
template <typename Signal, typename T, std::size_t N> class [[nodiscard]] RELOCO_POINTER when_any_awaiter {
public:
  template <typename... Tasks>
  explicit when_any_awaiter(Signal &signal RELOCO_LIFETIMEBOUND, Tasks &&...tasks) noexcept
      : tasks_{std::move(tasks)...} {
    state_.signal = std::addressof(signal);
  }
  when_any_awaiter(const when_any_awaiter &) = delete;
  when_any_awaiter &operator=(const when_any_awaiter &) = delete;
  when_any_awaiter(when_any_awaiter &&) = delete;
  when_any_awaiter &operator=(when_any_awaiter &&) = delete;
  ~when_any_awaiter() = default;

  [[nodiscard]] bool await_ready() const noexcept { return false; }
  bool await_suspend(std::coroutine_handle<> parent RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    state_.join.start(parent, N);
    for (std::size_t i = 0; i < N; ++i) {
      // i stays below the number of tasks, the size of tasks_

      bool started = false;
      RELOCO_UNSAFE("await_suspend runs once: each task is handed to its child once, and tasks_ is not used after") {
        started = detail::when_any_child(state_, detail::joined_task<reloco::task<T>>{std::move(tasks_[i])}, i).started;
      }
      if (!started) {
        state_.join.arrive();
      }
    }
    return state_.join.setup_done();
  }
  [[nodiscard]] when_any_result<T> await_resume() noexcept {
    const std::size_t w = state_.winner.load(std::memory_order_acquire);
    if (w == state_type::none) {
      return when_any_result<T>{w, result<T>(reloco::unexpected(error::allocation_failed))};
    }
    RELOCO_UNSAFE("the coroutine resumes its awaiter once: the winner's value is taken once") {
      return when_any_result<T>{w, std::move(state_.value)};
    }
  }

private:
  using state_type = detail::when_any_state<Signal, T>;
  array<reloco::task<T>, N> tasks_;
  state_type state_{};
};

/**
 * @brief `co_await`: runs every task at once, and when the first finishes, emits @p stop and yields its index and
 * result. It still waits for the others to end, so they must stop when @p stop is emitted: give it to their waits.
 *
 * @code
 * reactor::cancel_signal stop(r);
 * auto first = co_await io::when_any(stop, read_from(r, a, stop), read_from(r, b, stop));
 * @endcode
 *
 * Use a signal of its own: `when_any` emits it, and it stays emitted until `reset()`. All tasks yield the same
 * `T`. Starting and resuming work as for `when_all`.
 */
template <typename Signal, typename T, typename... More>
when_any_awaiter<Signal, T, 1 + sizeof...(More)> when_any(Signal &stop RELOCO_LIFETIMEBOUND, reloco::task<T> first,
                                                          More... more) noexcept {
  static_assert((std::is_same_v<More, reloco::task<T>> && ...), "io::when_any: every task must yield the same type");
  return when_any_awaiter<Signal, T, 1 + sizeof...(More)>(stop, std::move(first), std::move(more)...);
}

} // namespace reloco::io

namespace reloco {

template <typename Task>
struct RELOCO_UNSAFE("made only by when_all and when_any from the tasks they were given; where one of them may finish "
                     "on another thread, the co_await on the group checked every task Send as it was made (rule T4)")
    is_send<io::detail::joined_task<Task>> : std::true_type {};
template <typename... T>
struct RELOCO_UNSAFE("each child writes only its own result slot, before it arrives at the atomic join counter; the "
                     "parent reads them after the count reaches zero, and its co_await checked them Send as the value "
                     "it yields; the parent handle is the awaiting coroutine, checked at that co_await (rule T4)")
    is_send<io::detail::when_all_state<T...>> : std::true_type {};
template <typename Signal, typename T>
struct RELOCO_UNSAFE("the winner is picked by an atomic exchange and only it writes value, before it arrives at the "
                     "atomic join counter; the parent reads it after the count reaches zero, and its co_await checked "
                     "it Send as the value it yields, and the signal Send as an argument (rule T4)")
    is_send<io::detail::when_any_state<Signal, T>> : std::true_type {};

template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the awaiter's callbacks run on whichever thread drives it, one at "
                     "a time: wait_sync's countdown orders the setup and the one event that ends the wait; the "
                     "borrowed reactor and cancel signal are Sync and outlive the awaiter; the coroutine it resumes "
                     "was checked Send where it suspended (await_suspend requires it, rule T4)")
    is_send<io::ready_awaiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the awaiter's callbacks run on whichever thread drives it, one at "
                     "a time: wait_sync's countdown orders the setup and the one event that ends the wait; the "
                     "borrowed reactor and cancel signal are Sync and outlive the awaiter; the coroutine it resumes "
                     "was checked Send where it suspended (await_suspend requires it, rule T4)")
    is_sync<io::ready_awaiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the awaiter's callbacks run on whichever thread drives it, one at "
                     "a time: wait_sync's countdown orders the setup and the one event that ends the wait; the "
                     "borrowed reactor and cancel signal are Sync and outlive the awaiter; the coroutine it resumes "
                     "was checked Send where it suspended (await_suspend requires it, rule T4)")
    is_send<io::sleep_awaiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the awaiter's callbacks run on whichever thread drives it, one at "
                     "a time: wait_sync's countdown orders the setup and the one event that ends the wait; the "
                     "borrowed reactor and cancel signal are Sync and outlive the awaiter; the coroutine it resumes "
                     "was checked Send where it suspended (await_suspend requires it, rule T4)")
    is_sync<io::sleep_awaiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the awaiter's callbacks run on whichever thread drives it, one at "
                     "a time: wait_sync's countdown orders the setup and the one event that ends the wait; the "
                     "borrowed event and cancel signal are Sync and outlive the awaiter; the coroutine it resumes "
                     "was checked Send where it suspended (await_suspend requires it, rule T4)")
    is_send<io::event_awaiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the awaiter's callbacks run on whichever thread drives it, one at "
                     "a time: wait_sync's countdown orders the setup and the one event that ends the wait; the "
                     "borrowed event and cancel signal are Sync and outlive the awaiter; the coroutine it resumes "
                     "was checked Send where it suspended (await_suspend requires it, rule T4)")
    is_sync<io::event_awaiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform, typename Inner>
struct RELOCO_UNSAFE(
    "its own callbacks only set an atomic flag and emit a signal, which any thread may do; the borrowed "
    "reactor and signal are Sync and outlive it; the rest is the wrapped awaitable")
    is_send<io::timeout_awaiter<io::basic_reactor<Platform, io::multi_threaded>, Inner>> : is_send<Inner> {};

} // namespace reloco

#endif // RELOCO_HAS_COROUTINES
