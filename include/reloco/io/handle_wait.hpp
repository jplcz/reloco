// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file handle_wait.hpp
 * @brief Waits on a reactor until a Windows handle is signaled: a process or thread ends, an event is set, ...
 * `handle_waiter` with a handler (C++17), `wait_handle` in a coroutine (C++20).
 *
 * @code
 * io::handle_waiter<reactor> w(r);
 * w.start(process, [process](reloco::result<void> ended) noexcept {
 *   DWORD code = 0;
 *   if (ended) (void)GetExitCodeProcess(process, &code);
 * });
 *
 * auto ended = co_await io::wait_handle(r, process, stop);
 * @endcode
 *
 * It uses the thread pool of Windows (`SetThreadpoolWait`), one thread for some 60 handles, and works on any
 * platform. The handle needs `SYNCHRONIZE` access and must stay open until the wait ends.
 *
 * A wait takes the signal of an auto-reset event or a semaphore, as `WaitForSingleObject` does. One cancelled at that
 * moment ends as signaled, so the signal is not lost, except on Wine, whose thread pool can take a signal and forget
 * the wait. Destroying a waiter loses a signal it took. Do not wait for a mutex: the pool's thread would own it.
 *
 * Empty except on Windows.
 */

#include "iocp_platform.hpp"

#if RELOCO_IO_HAS_IOCP

#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../value_ptr.hpp"
#include "detail/item_wait.hpp"
#include "reactor.hpp"

#include <atomic>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail::windows {

/** @brief A registered wait: calls `on_signal(context)` once on a thread of the system's pool. */
class registered_wait {
public:
  registered_wait() noexcept = default;
  registered_wait(const registered_wait &) = delete;
  registered_wait &operator=(const registered_wait &) = delete;
  ~registered_wait() { stop(); }

  RELOCO_UNSAFE("context stays valid until stop() returns, and on_signal may be called with it from another thread")
  RELOCO_API result<void> start(HANDLE h, void (*on_signal)(void *) noexcept, void *context) noexcept;
  /** @brief Ends the wait, letting a call in progress return first. */
  RELOCO_API void stop() noexcept;

private:
  RELOCO_API static void CALLBACK thunk(PTP_CALLBACK_INSTANCE, void *self, PTP_WAIT, TP_WAIT_RESULT) noexcept;

  PTP_WAIT wait_{nullptr};
  void (*on_signal_)(void *) noexcept {nullptr};
  void *context_{nullptr};
};

} // namespace detail::windows

/** @brief Runs one wait at a time. The handler runs exactly once per `start`, always from the reactor, and may start
 * the next wait or destroy the waiter. */
template <typename Reactor> class handle_waiter {
public:
  using handler_type = inplace_function<void(result<void>), RELOCO_IO_HANDLER_CAPACITY>;
  using cancel_signal = typename Reactor::cancel_signal;

  explicit handle_waiter(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), wait_(r, *this) {}
  ~handle_waiter() = default;
  handle_waiter(const handle_waiter &) = delete;
  handle_waiter &operator=(const handle_waiter &) = delete;

  /** @brief Waits for @p h; @p handler runs once it is signaled, or with the error that kept it from waiting. */
  template <typename Handler>
  void start(HANDLE h, Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    register_for(h);
    wait_.start(std::forward<Handler>(handler), nullptr);
  }
  /** @brief `start`, ending with `operation_canceled` when @p cancel is emitted. */
  template <typename Handler>
  void start(HANDLE h, Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             const cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    register_for(h);
    wait_.start(std::forward<Handler>(handler), std::addressof(cancel));
  }

  /** @brief Ends the wait with `operation_canceled`, unless the handle was signaled. */
  void cancel() noexcept { wait_.cancel(); }
  [[nodiscard]] bool busy() const noexcept { return wait_.busy(); }

private:
  friend class detail::item_wait<Reactor, void, handle_waiter>;

  void register_for(HANDLE h) noexcept {
    RELOCO_ASSERT(!busy(), "io: wait started while the previous one is still running");
    signaled_.store(false, std::memory_order_relaxed);
    RELOCO_UNSAFE("reactor_ is the constructor's, which outlives this waiter; this waiter does not move, and "
                  "registered_, destroyed first, waits for its callback") {
      keep_running_.emplace(*reactor_);
      started_ = registered_.start(h, &handle_waiter::on_signal, this);
    }
  }

  /** @brief On a thread of the system's pool. Takes no lock: `registered_.stop()` waits for it with one held. */
  static void on_signal(void *context) noexcept {
    RELOCO_UNSAFE("context is the waiter that registered this, which stops the wait before it goes away") {
      auto &self = *static_cast<handle_waiter *>(context);
      self.signaled_.store(true, std::memory_order_release);
      self.wait_.poke();
    }
  }

  [[nodiscard]] optional<result<void>> take_item() noexcept {
    if (started_ && !signaled_.load(std::memory_order_acquire)) {
      return nullopt;
    }
    registered_.stop();
    keep_running_ = nullopt;
    return optional<result<void>>(started_);
  }
  [[nodiscard]] optional<result<void>> last_item() noexcept {
    registered_.stop(); // from here on signaled_ does not change
    keep_running_ = nullopt;
    return take_item();
  }

  value_ptr<const Reactor> reactor_;
  optional<typename Reactor::work_guard> keep_running_{};
  result<void> started_{};
  std::atomic<bool> signaled_{false};
  detail::item_wait<Reactor, void, handle_waiter> wait_;
  detail::windows::registered_wait registered_{}; // destroyed first: its callback uses wait_
};

} // namespace reloco::io

namespace reloco {

template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the waiter's callbacks run one at a time, the handler is Send "
                     "(start requires it), and the pool's thread only sets an atomic and posts")
    is_send<io::handle_waiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};

} // namespace reloco

#include "coroutine.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief Awaitable of `wait_handle`. */
template <typename Reactor> class [[nodiscard]] RELOCO_POINTER handle_awaiter {
public:
  handle_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, HANDLE h RELOCO_LIFETIMEBOUND,
                 value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : handle_(h), cancel_(cancel), waiter_(r) {}
  handle_awaiter(const handle_awaiter &) = delete;
  handle_awaiter &operator=(const handle_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }
  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    RELOCO_UNSAFE("this awaiter does not move while suspended (its coroutine frame holds it), and waiter_ dies with "
                  "it, so its handler never runs on a dead awaiter; cancel_ outlives it") {
      const detail::pinned_self<handle_awaiter> self(this);
      auto handler = [self](result<void> v) noexcept {
        self->outcome_ = v;
        self->sync_.complete(); // may resume, and so destroy, the awaiter
      };
      if (cancel_) {
        waiter_.start(handle_, handler, *cancel_);
      } else {
        waiter_.start(handle_, handler);
      }
    }
    return sync_.finish_setup(); // nothing of *this after this line
  }
  [[nodiscard]] result<void> await_resume() noexcept { return outcome_; }

private:
  HANDLE handle_;
  value_ptr<const typename Reactor::cancel_signal> cancel_;
  result<void> outcome_{};
  detail::wait_sync sync_{};
  handle_waiter<Reactor> waiter_;
};

/** @brief `co_await`: waits until @p h is signaled. */
template <typename Reactor>
handle_awaiter<Reactor> wait_handle(const Reactor &r RELOCO_LIFETIMEBOUND, HANDLE h RELOCO_LIFETIMEBOUND) noexcept {
  return handle_awaiter<Reactor>(r, h, nullptr);
}
/** @brief `wait_handle` that also ends, with `operation_canceled`, when @p cancel is emitted. */
template <typename Reactor>
handle_awaiter<Reactor> wait_handle(const Reactor &r RELOCO_LIFETIMEBOUND, HANDLE h RELOCO_LIFETIMEBOUND,
                                    const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return handle_awaiter<Reactor>(r, h, std::addressof(cancel));
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "handle_wait.ipp"
#endif

#endif // RELOCO_IO_HAS_IOCP
