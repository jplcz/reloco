// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file op.hpp
 * @brief Whole operations carried out by the kernel, on the platforms that take them (`uring_platform`,
 * `iocp_platform`): `io_op` runs a request and calls a handler (C++17), `submit` is the same wait for a coroutine
 * (C++20).
 *
 * @code
 * using request = reactor::platform_type::request_type;
 * io::io_op<reactor> op(r);
 * op.start(request::read(file, buf, 4096), [](reloco::result<std::size_t> n) noexcept { ... });
 *
 * auto n = co_await io::submit(r, request::read(file, buf, 4096)); // in a task
 * @endcode
 *
 * The outcome is what the request yields: the bytes moved, or the accepted socket. Unlike the operations of
 * `fd_ops.hpp`, the buffer belongs to the kernel until the request ends. Cancelling, or destroying the `io_op` or the
 * suspended coroutine, takes it back first and may wait for that, so the buffer only has to outlive the `io_op` or
 * the `co_await`. Nothing is allocated.
 *
 * A cancelled request that had finished anyway reports its real outcome: data already moved is never thrown away.
 */

#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../value_ptr.hpp"
#include "reactor.hpp"

#include <atomic>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail {
/** @brief The outcome of a request whose watch ended: its own, or `operation_canceled` if it never started. */
template <typename Request> [[nodiscard]] result<std::size_t> outcome_of(Request &request) noexcept {
  auto r = request.take_outcome();
  if (!r && r.error() == error::invalid_state) {
    return reloco::unexpected(error::operation_canceled);
  }
  return r;
}
} // namespace detail

/**
 * @brief Runs one request at a time and hands its outcome to a handler. The handler runs exactly once per `start`,
 * always from the reactor, and may start the next request or destroy the `io_op`.
 */
template <typename Reactor> class io_op {
public:
  using request_type = typename Reactor::platform_type::request_type;
  using handler_type = inplace_function<void(result<std::size_t>), RELOCO_IO_HANDLER_CAPACITY>;

  explicit io_op(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(std::addressof(r)), completion_(r) {
    init();
  }
  /** @brief The handler, and the operation's own steps, run on @p s. */
  io_op(const Reactor &r RELOCO_LIFETIMEBOUND, const typename Reactor::strand &s RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), completion_(r, s) {
    watch_.set_strand(s);
    slot_.set_strand(s);
    init();
  }
  ~io_op() = default;
  io_op(const io_op &) = delete;
  io_op &operator=(const io_op &) = delete;

  /** @brief Hands @p request to the kernel. Not while the previous one is `busy()`. */
  template <typename Handler>
  void start(request_type request RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    begin(std::move(request), std::forward<Handler>(handler), nullptr);
  }
  /** @brief `start`, cancelled when @p cancel is emitted. */
  template <typename Handler>
  void start(request_type request RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    begin(std::move(request), std::forward<Handler>(handler), std::addressof(cancel));
  }

  /** @brief Asks the request to stop; the handler still runs. When this returns the kernel no longer uses the
   * buffer, unless another thread is inside `start` or `cancel`. */
  void cancel() noexcept {
    int s = state_.load(std::memory_order_acquire);
    while (s == starting || s == running) {
      if (state_.compare_exchange_weak(s, s == starting ? early : done, std::memory_order_acq_rel)) {
        if (s == running) {
          end();
        }
        return;
      }
    }
  }

  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  // early: the end came while start() was still arming, which then finishes the operation itself.
  enum : int { starting, running, early, done };

  void init() noexcept {
    // The handlers reach this operation through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("an io_op does not move, and its watch, completion and slot die with it, so their handlers never run "
                  "on a dead operation") {
      const detail::pinned_self<io_op> self(this);
      watch_.on_ready([self](io_events) noexcept { self->on_ready(); });
      completion_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->cancel(); });
    }
  }

  template <typename Handler>
  void begin(request_type &&request, Handler &&handler,
             value_ptr<const typename Reactor::cancel_signal> cancel) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<std::size_t>>,
                  "io: the handler must be callable noexcept with result<std::size_t>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    (void)watch_.cancel(); // detached from the previous request, which goes away
    request_.emplace(std::move(request));
    handler_ = std::forward<Handler>(handler);
    busy_.store(true, std::memory_order_release);
    state_.store(starting, std::memory_order_release);
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null (checked above) and is the signal start() captured, which outlives the "
                    "operation; the slot disconnects when the operation ends or dies") {
        slot_.connect(*cancel);
      }
    }
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which is lifetimebound to this operation") {
      if (auto armed = watch_.arm(*reactor_, typename Reactor::platform_type::source_type(*request_),
                                  interest::readable(), trigger::oneshot);
          !armed) {
        state_.store(done, std::memory_order_release);
        outcome_ = reloco::unexpected(armed.error());
        (void)completion_.post();
        return;
      }
    }
    int expected = starting;
    if (!state_.compare_exchange_strong(expected, running, std::memory_order_acq_rel)) {
      state_.store(done, std::memory_order_release);
      end();
    }
    // Nothing of *this here: once running, the handler may have destroyed it.
  }

  /** @brief Already decided: takes the request back from the kernel and posts its outcome. */
  void end() noexcept {
    (void)watch_.cancel();
    outcome_ = detail::outcome_of(*request_);
    (void)completion_.post();
  }

  void on_ready() noexcept {
    int s = state_.load(std::memory_order_acquire);
    while (s == starting || s == running) {
      if (state_.compare_exchange_weak(s, s == starting ? early : done, std::memory_order_acq_rel)) {
        if (s == running) {
          outcome_ = detail::outcome_of(*request_);
          deliver(); // already on the reactor: no need to post
        }
        return;
      }
    }
  }

  /** @brief Nothing of *this is touched after the handler is called. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    result<std::size_t> outcome = std::exchange(outcome_, reloco::unexpected(error::invalid_state));
    handler_type handler = std::exchange(handler_, handler_type{});
    busy_.store(false, std::memory_order_release);
    if (handler) {
      handler(std::move(outcome));
    }
  }

  // The request before the watch: the watch, destroyed first, takes it back from the kernel.
  value_ptr<const Reactor> reactor_;
  optional<request_type> request_{};
  handler_type handler_{};
  result<std::size_t> outcome_{reloco::unexpected(error::invalid_state)};
  std::atomic<int> state_{done};
  std::atomic<bool> busy_{false};
  typename Reactor::watch watch_{};
  typename Reactor::completion completion_;
  typename Reactor::cancel_slot slot_{};
};

} // namespace reloco::io

namespace reloco {

template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the operation's steps run on whichever thread drives it, one at "
                     "a time: state_ decides which side touches the plain fields, the handler is Send (start requires "
                     "it), and the borrowed reactor is Sync and outlives it")
    is_send<io::io_op<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the operation's steps run on whichever thread drives it, one at "
                     "a time: state_ decides which side touches the plain fields, the handler is Send (start requires "
                     "it), and the borrowed reactor is Sync and outlives it")
    is_sync<io::io_op<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};

} // namespace reloco

#include "coroutine.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief Awaitable of `submit`: the request and a watch on it. */
template <typename Reactor> class [[nodiscard]] RELOCO_POINTER submit_awaiter {
public:
  using request_type = typename Reactor::platform_type::request_type;

  submit_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, request_type request RELOCO_LIFETIMEBOUND,
                 value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), cancel_(cancel), request_(std::move(request)) {}
  submit_awaiter(const submit_awaiter &) = delete;
  submit_awaiter &operator=(const submit_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    // The handlers reach this awaiter through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this awaiter does not move while suspended (its coroutine frame holds it), and what holds its handlers dies "
        "with it, so they never run on a dead awaiter") {
      const detail::pinned_self<submit_awaiter> self(this);
      watch_.on_ready([self](io_events) noexcept { self->on_end(); });
      if (cancel_) {
        slot_.on_cancel([self]() noexcept { self->on_end(); });
      }
    }
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which is lifetimebound to this awaiter") {
      if (auto armed = watch_.arm(*reactor_, typename Reactor::platform_type::source_type(request_),
                                  interest::readable(), trigger::oneshot);
          !armed) {
        failed_ = armed.error();
        return false; // the slot is not connected yet: nobody else will complete
      }
    }
    if (cancel_) {
      // After arming, so that a cancellation finds something to cancel. A request that ended meanwhile leaves this
      // awaiter alone until finish_setup().
      RELOCO_UNSAFE("cancel_ is not null (checked above) and is the signal submit took by lifetimebound reference, "
                    "which outlives this awaiter; the slot disconnects when the awaiter dies") {
        slot_.connect(*cancel_);
      }
    }
    return sync_.finish_setup(); // nothing of *this after this line
  }

  [[nodiscard]] result<std::size_t> await_resume() noexcept {
    if (failed_.has_value()) {
      return reloco::unexpected(*failed_);
    }
    (void)slot_.disconnect();
    (void)watch_.cancel(); // cancelled: waits until the kernel is done with the buffer
    return detail::outcome_of(request_);
  }

private:
  void on_end() noexcept {
    if (sync_.claim()) {
      sync_.complete();
    }
  }

  // The request before the watch: the watch, destroyed first, takes it back from the kernel.
  value_ptr<const Reactor> reactor_;
  value_ptr<const typename Reactor::cancel_signal> cancel_;
  request_type request_;
  optional<error> failed_{};
  detail::wait_sync sync_{};
  typename Reactor::watch watch_{};
  typename Reactor::cancel_slot slot_{};
};

/** @brief `co_await`: has the kernel carry out @p request, and yields its outcome. */
template <typename Reactor>
submit_awaiter<Reactor> submit(const Reactor &r RELOCO_LIFETIMEBOUND,
                               typename Reactor::platform_type::request_type request RELOCO_LIFETIMEBOUND) noexcept {
  return submit_awaiter<Reactor>(r, std::move(request), nullptr);
}
/** @brief `submit`, cancelled when @p cancel is emitted. */
template <typename Reactor>
submit_awaiter<Reactor> submit(const Reactor &r RELOCO_LIFETIMEBOUND,
                               typename Reactor::platform_type::request_type request RELOCO_LIFETIMEBOUND,
                               const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return submit_awaiter<Reactor>(r, std::move(request), std::addressof(cancel));
}

} // namespace reloco::io

namespace reloco {

template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the awaiter's callbacks run on whichever thread drives it, one at "
                     "a time: wait_sync's countdown orders the setup and the one event that ends the wait; the "
                     "borrowed reactor and cancel signal are Sync and outlive the awaiter; the coroutine it resumes "
                     "was checked Send where it suspended (await_suspend requires it, rule T4)")
    is_send<io::submit_awaiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the awaiter's callbacks run on whichever thread drives it, one at "
                     "a time: wait_sync's countdown orders the setup and the one event that ends the wait; the "
                     "borrowed reactor and cancel signal are Sync and outlive the awaiter; the coroutine it resumes "
                     "was checked Send where it suspended (await_suspend requires it, rule T4)")
    is_sync<io::submit_awaiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};

} // namespace reloco

#endif // RELOCO_HAS_COROUTINES
