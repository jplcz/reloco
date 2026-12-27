// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file retry.hpp
 * @brief Tries an operation again until it succeeds, on a reactor: with growing pauses, a time limit for each attempt
 * and for all of them, and a circuit breaker; see `reloco/retry.hpp` for these.
 *
 * @code
 * reloco::retry_options options;
 * options.attempt_timeout = reloco::duration::from_secs(2);
 * options.deadline = reloco::duration::from_secs(20);
 *
 * // C++20
 * auto stream = co_await io::retry(r, options, [&](const auto &stop) noexcept {
 *   return io::async_tcp_connect(r, address, stop);         // anything one can await that gives a result
 * }, shutdown);
 *
 * // C++17: each attempt gets a handle, and says when it is done
 * io::retry_operation<io::reactor, reloco::net::tcp_stream> op(r);
 * op.start(options, [&](auto attempt) noexcept {
 *   io::async_tcp_connect(connect, address, [attempt](auto s) noexcept { attempt.finish(std::move(s)); },
 *                         attempt.signal());
 * }, [](reloco::result<reloco::net::tcp_stream> s) noexcept { ... });
 * @endcode
 *
 * - An attempt has to end soon after its signal is emitted, whatever the reason: only then does it go on. If it was the
 *   time, the error is `timed_out`.
 * - With an open circuit breaker it ends at once, with `try_again` and without an attempt. Only errors that are worth
 *   another attempt count against the server: `not_found` is an answer.
 * - The outcome is that of the last attempt.
 */

#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../instant.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../retry.hpp"
#include "../send_sync.hpp"
#include "../value_ptr.hpp"
#include "coroutine.hpp"
#include "reactor.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail {
/** @brief Tells the clients of one program from those of another, which is all that jitter needs. */
[[nodiscard]] inline std::uint64_t retry_seed(const void *where, instant now) noexcept {
  std::uint64_t address = 0;
  RELOCO_UNSAFE("only the number of the address is used") { address = reinterpret_cast<std::uintptr_t>(where); }
  return address ^ static_cast<std::uint64_t>(now.abs_diff(instant()).as_nanos());
}
} // namespace detail

/** @brief One task that may take several attempts; see the file comment. @p T is what an attempt gives. */
template <typename Reactor, typename T = void> class retry_operation {
public:
  using value_type = T;
  using cancel_signal = typename Reactor::cancel_signal;
  using handler_type = inplace_function<void(result<T>), RELOCO_IO_HANDLER_CAPACITY>;

  /** @brief What an attempt is given; copy it into its handler. */
  class RELOCO_POINTER attempt {
  public:
    /** @brief Says what came of it. Once, on any thread the reactor allows; also before the function returns. */
    void finish(result<T> r) const noexcept {
      RELOCO_UNSAFE("the operation outlives its attempts (see start)") { self_->finished(std::move(r)); }
    }
    /** @brief To be given to what the attempt starts: emitted when the time is up, or when nobody wants it any more. */
    [[nodiscard]] const cancel_signal &signal() const noexcept {
      RELOCO_UNSAFE("the operation outlives its attempts (see start)") { return self_->signal_; }
    }

  private:
    friend class retry_operation;
    explicit attempt(detail::pinned_self<retry_operation> self) noexcept : self_(self) {}
    detail::pinned_self<retry_operation> self_;
  };

  explicit retry_operation(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), strand_(r), signal_(r), step_(r, strand_), done_(r) {
    // The handlers reach this operation through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("an operation does not move, and what holds its handlers dies with it, so they never run on a dead "
                  "one") {
      const detail::pinned_self<retry_operation> self(this);
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept { self->tick(); });
      step_.on_run([self]() noexcept { self->step(); });
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->cancel(); });
    }
  }
  retry_operation(const retry_operation &) = delete;
  retry_operation &operator=(const retry_operation &) = delete;
  /** @brief The handler does not run. No attempt may be going on, so destroy what they use first. */
  ~retry_operation() = default;

  /**
   * @brief Calls @p make with an `attempt` for each attempt, and @p handler with the `result<T>` in the end, both on
   * the reactor. Not while `busy()`. Ends with `operation_canceled` when @p cancel is emitted. @p breaker outlives
   * this.
   */
  template <typename Make, typename Handler>
  void start(const retry_options &options, Make &&make RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt,
             optional<const circuit_breaker &> breaker RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    begin(options, std::forward<Make>(make), std::forward<Handler>(handler), cancel.as_ptr(), breaker.as_ptr());
  }
  /** @brief Ends it with `operation_canceled`, unless the attempt that is going on succeeds. Any thread. */
  void cancel() noexcept {
    if (busy()) {
      cancel_requested_.store(true, std::memory_order_release);
      (void)step_.post();
    }
  }
  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  using make_type = inplace_function<void(attempt), RELOCO_IO_HANDLER_CAPACITY>;
  enum class phase : std::uint8_t { idle, trying, pausing };

  template <typename Make, typename Handler>
  void begin(const retry_options &options, Make &&make, Handler &&handler, value_ptr<const cancel_signal> cancel,
             value_ptr<const circuit_breaker> breaker RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    static_assert(std::is_nothrow_invocable_v<Make &, attempt>,
                  "io: the function that begins an attempt must be callable noexcept with it");
    static_assert(std::is_nothrow_invocable_v<Handler &, result<T>>,
                  "io: the handler must be callable noexcept with the result of an attempt");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    const instant now = time();
    policy_.emplace(options, now, detail::retry_seed(std::addressof(strand_), now));
    make_ = std::forward<Make>(make);
    handler_ = std::forward<Handler>(handler);
    breaker_ = breaker;
    cancel_requested_.store(false, std::memory_order_relaxed);
    ended_.store(false, std::memory_order_relaxed);
    busy_.store(true, std::memory_order_release);
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null (checked above) and is the signal start() captured, which outlives this; the "
                    "slot disconnects when it ends or dies") {
        slot_.connect(*cancel);
      }
    }
    begun_.store(true, std::memory_order_release); // hands the fields above to the strand
    (void)step_.post();
  }
  [[nodiscard]] instant time() const noexcept {
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { return reactor_->now(); }
  }
  /** @brief On whatever thread the attempt ends. */
  void finished(result<T> &&r) noexcept {
    outcome_.emplace(std::move(r));
    ended_.store(true, std::memory_order_release); // hands it to the strand
    (void)step_.post();
  }

  // Everything from here to deliver() runs on the strand, one at a time.

  void step() noexcept {
    const bool canceled = cancel_requested_.load(std::memory_order_acquire);
    if (begun_.exchange(false, std::memory_order_acq_rel)) {
      if (canceled) {
        give_up(error::operation_canceled);
      } else {
        try_once();
      }
      return;
    }
    if (phase_ == phase::trying && ended_.exchange(false, std::memory_order_acq_rel)) {
      judge(canceled);
    } else if (phase_ == phase::trying && canceled) {
      (void)signal_.emit(); // and wait for its end
    } else if (phase_ == phase::pausing && canceled) {
      give_up(error::operation_canceled);
    }
  }
  void tick() noexcept {
    if (phase_ == phase::idle || time() < due_) {
      return; // from before
    }
    if (phase_ == phase::pausing) {
      try_once();
    } else {
      late_ = true;
      (void)signal_.emit();
    }
  }

  void try_once() noexcept {
    const instant now = time();
    if (breaker_) {
      RELOCO_UNSAFE("not null (checked above); the one of start(), which outlives this") {
        if (!breaker_->allow(now)) {
          give_up(error::try_again);
          return;
        }
      }
    }
    phase_ = phase::trying;
    late_ = false;
    signal_.reset();
    if (const auto limit = policy_->limit(now); limit.has_value()) {
      wait_until(*limit);
    }
    RELOCO_UNSAFE("as in the constructor; what the attempt starts ends before this does (see the destructor)") {
      make_(attempt(detail::pinned_self<retry_operation>(this)));
    }
  }
  /** @brief After an attempt: is that all? */
  void judge(bool canceled) noexcept {
    (void)timer_.cancel();
    const instant now = time();
    if (*outcome_) {
      if (breaker_) {
        RELOCO_UNSAFE("as in try_once()") { breaker_->succeeded(); }
      }
      end();
      return;
    }
    error e = outcome_->error();
    if (canceled) {
      give_up(error::operation_canceled);
      return;
    }
    if (late_ && e == error::operation_canceled) {
      e = error::timed_out;
      outcome_.emplace(reloco::unexpected(e));
    }
    const auto pause = policy_->next(e, now);
    if (breaker_) {
      RELOCO_UNSAFE("as in try_once()") {
        if (is_transient(e)) {
          breaker_->failed(now);
        } else {
          breaker_->succeeded(); // it has answered
        }
      }
    }
    if (!pause.has_value()) {
      end();
      return;
    }
    phase_ = phase::pausing;
    wait_until(now + *pause);
  }
  void wait_until(instant when) noexcept {
    due_ = when;
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { timer_.start_at(*reactor_, when); }
  }
  void give_up(error e) noexcept {
    outcome_.emplace(reloco::unexpected(e));
    end();
  }
  void end() noexcept {
    phase_ = phase::idle;
    (void)timer_.cancel();
    (void)done_.post(); // nothing of *this after this line
  }

  /** @brief Not on the strand, so that the handler may destroy this. Nothing of *this is touched after it is called. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    make_ = make_type{};
    optional<result<T>> outcome = std::exchange(outcome_, optional<result<T>>());
    handler_type handler = std::exchange(handler_, handler_type{});
    busy_.store(false, std::memory_order_release);
    handler(std::move(*outcome));
  }

  value_ptr<const Reactor> reactor_;
  value_ptr<const circuit_breaker> breaker_{};
  optional<retry_policy> policy_{};
  make_type make_{};
  handler_type handler_{};
  optional<result<T>> outcome_{};
  instant due_{};
  phase phase_{phase::idle};
  bool late_{false};
  std::atomic<bool> begun_{false};
  std::atomic<bool> ended_{false};
  std::atomic<bool> cancel_requested_{false};
  std::atomic<bool> busy_{false};
  typename Reactor::strand strand_; // destroyed after everything that runs on it
  cancel_signal signal_;            // of the attempt that is going on
  typename Reactor::timer timer_{};
  typename Reactor::completion step_;
  typename Reactor::completion done_;
  typename Reactor::cancel_slot slot_{};
  typename Reactor::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

} // namespace reloco::io

namespace reloco {
template <typename Platform, typename T>
struct RELOCO_UNSAFE("under a multi-threaded reactor the callbacks run one at a time, on the operation's strand, which "
                     "begun_, ended_ and done_ order with its owner and its attempts; the functions are Send (start "
                     "requires it), and the reactor and the breaker are Sync and outlive it")
    is_send<io::retry_operation<io::basic_reactor<Platform, io::multi_threaded>, T>> : is_send<T> {};
template <typename Platform>
struct RELOCO_UNSAFE("as above, with no value")
    is_send<io::retry_operation<io::basic_reactor<Platform, io::multi_threaded>, void>> : std::true_type {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::retry_operation<io::basic_reactor<Platform, io::multi_threaded>, T>> : std::true_type {};
} // namespace reloco

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

namespace detail {
template <typename Reactor, typename Make>
using retried_value_t =
    typename std::decay_t<decltype(std::declval<timeout_inner_t<Reactor, Make> &>().await_resume())>::value_type;
}

/**
 * @brief `co_await`: awaits what @p make gives for a cancel signal, again and again until it succeeds; see the file
 * comment. The task's value is that of the attempt. Ends with `operation_canceled` when @p cancel is emitted.
 */
template <typename Reactor, typename Make>
reloco::task<detail::retried_value_t<Reactor, Make>, !handlers_cross_threads<Reactor>>
retry(const Reactor &r, retry_options options, Make make,
      optional<const typename Reactor::cancel_signal &> cancel = nullopt,
      optional<const circuit_breaker &> breaker = nullopt) {
  using outcome_type = result<detail::retried_value_t<Reactor, Make>>;
  const instant begun = r.now();
  const auto seed = detail::retry_seed(std::addressof(options), begun);
  retry_policy policy(options, begun, seed);
  const typename Reactor::cancel_signal never(r);
  for (;;) {
    if (breaker.has_value() && !breaker->allow(r.now())) {
      co_return co_await outcome_type(reloco::unexpected(error::try_again));
    }
    const auto limit = policy.limit(r.now());
    outcome_type outcome = reloco::unexpected(error::operation_canceled);
    if (limit.has_value()) {
      outcome = co_await with_deadline(r, *limit, [&make](const auto &stop) noexcept { return make(stop); }, cancel);
    } else {
      outcome = co_await make(cancel.has_value() ? *cancel : never);
    }
    if (outcome) {
      if (breaker.has_value()) {
        breaker->succeeded();
      }
      co_return co_await std::move(outcome);
    }
    if (cancel.has_value() && cancel->emitted()) {
      co_return co_await outcome_type(reloco::unexpected(error::operation_canceled));
    }
    const instant now = r.now();
    const error e = outcome.error();
    if (breaker.has_value()) {
      if (is_transient(e)) {
        breaker->failed(now);
      } else {
        breaker->succeeded(); // it has answered
      }
    }
    const auto pause = policy.next(e, now);
    if (!pause.has_value()) {
      co_return co_await std::move(outcome);
    }
    co_await co_await sleep_for(r, *pause, cancel);
  }
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES
