// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file coroutine.hpp
 * @brief `reloco::task<T>`: a lazy, move-only coroutine type whose result
 * is a `reloco::result<T>` and whose frame is allocated through
 * `reloco::default_allocator()`.
 *
 * C++20 and later only, GCC/Clang only; on anything older (or without
 * `-fcoroutines`-style support) this header is empty and
 * `RELOCO_HAS_COROUTINES` is 0.
 *
 * ## Design
 *
 * - **No exceptions.** Failure is carried by `reloco::result`, never by
 *   `throw`. A coroutine body must not let an exception escape
 *   (`unhandled_exception` traps), so build coroutine code with
 *   `-fno-exceptions` or keep it `noexcept`-clean.
 * - **No hidden heap.** The coroutine frame is allocated from
 *   `default_allocator()`, so a platform chooses the frame allocator once
 *   through the `RELOCO_DEFAULT_ALLOCATOR_CUSTOM` hook (see
 *   `default_allocator.hpp`); there is no per-coroutine allocator, no
 *   thread-local state and no per-frame header. Allocation failure never
 *   throws or crashes: the returned task is
 *   already finished and yields `error::allocation_failed`.
 * - **Errors propagate with `co_await`.** Awaiting a `result<U>` inside a
 *   `task` unwraps the value or, on error, ends the coroutine with that
 *   error and resumes the awaiting parent (the coroutine analogue of
 *   `RELOCO_TRY`; locals are destroyed normally).
 * - **Lazy.** A task does nothing until it is awaited or `resume()`d.
 */

#include "detail/compat.hpp"

#if RELOCO_CXX20 && defined(__cpp_impl_coroutine)
#define RELOCO_HAS_COROUTINES 1

#include "allocator.hpp"
#include "default_allocator.hpp"
#include "error.hpp"
#include "expected.hpp"

#include "lifetime.hpp"
#include "optional.hpp"
#include "send_sync.hpp"
#include "waker.hpp"
#include <coroutine>
#include <cstddef>
#include <new>
#include <type_traits>
#include <utility>

// Keeps the frame allocator out of the ramp function: once inlined, GCC sees
// the underlying free() paired with the class operator new and reports
// -Wmismatched-new-delete in user code, where it cannot be silenced.
#if defined(__GNUC__) || defined(__clang__)
#define RELOCO_CORO_NOINLINE __attribute__((noinline))
#else
#define RELOCO_CORO_NOINLINE
#endif

namespace reloco {

template <typename T = void, bool Local = false> class task;

/**
 * @brief A task that never leaves the thread that runs it, as a Rust future that is not Send, run on a `LocalSet`:
 * its coroutine may not await anything that resumes it on another thread (reloco-tidy checks the body), so a
 * coroutine awaiting one stays where it is even when it cannot see that coroutine (a function pointer, a vtable).
 * It is not Send.
 */
template <typename T = void> using local_task = task<T, true>;

namespace detail {

// Allocation and continuation bookkeeping shared by every task_promise<T>.
class coro_promise_base {
public:
  // Frames always come from default_allocator(). Only plain (non-template)
  // operator new/delete are declared on purpose: a variadic placement
  // operator new (needed to receive per-coroutine arguments such as an
  // allocator) makes GCC report a bogus -Wmismatched-new-delete against the
  // plain operator delete the compiler must call from the ramp's cleanup
  // path, and that diagnostic lands in user code where it cannot be silenced.
  RELOCO_CORO_NOINLINE static void *operator new(std::size_t size) noexcept {
    RELOCO_UNSAFE("the default allocator is a process-wide Sync context; the frame is released through the sized "
                  "operator delete below") {
      auto block = default_allocator().allocate(size, alignof(std::max_align_t));
      return block ? block.value().ptr : nullptr;
    }
  }

  // Sized form: the compiler passes the frame size, so no header is stored.
  RELOCO_CORO_NOINLINE static void operator delete(void *frame, std::size_t size) noexcept {
    RELOCO_UNSAFE("frame is null or the frame operator new above took from the default allocator, and the compiler "
                  "passes its size") {
      if (frame)
        default_allocator().deallocate(frame, size);
    }
  }

  void set_continuation(std::coroutine_handle<> cont RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { cont_ = cont; }

  // The task this one is currently awaiting (if any), so `task::resume()` can restart the innermost suspended
  // coroutine instead of the outermost one.
  void set_child(std::coroutine_handle<> handle RELOCO_LIFETIME_CAPTURE_BY_THIS,
                 coro_promise_base *promise RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    child_handle_ = handle;
    child_promise_ = promise;
  }
  void clear_child() noexcept {
    child_handle_ = {};
    child_promise_ = nullptr;
  }
  [[nodiscard]] std::coroutine_handle<> child_handle() const noexcept { return child_handle_; }
  [[nodiscard]] coro_promise_base *child_promise() const noexcept { return child_promise_; }

  // The waker of the poll in progress (Rust's `Context`): set by whoever resumes the task, inherited by the tasks
  // it awaits, read by leaf awaitables through `reloco::current_waker(handle)`.
  void set_waker(const waker &w) noexcept { waker_ = w; }
  [[nodiscard]] waker current_waker() const noexcept { return waker_; }

protected:
  [[nodiscard]] std::coroutine_handle<> continuation() const noexcept { return cont_ ? cont_ : std::noop_coroutine(); }

private:
  std::coroutine_handle<> cont_{};
  std::coroutine_handle<> child_handle_{};
  coro_promise_base *child_promise_ = nullptr; // Non-owning link to a child frame
  waker waker_;
};

// Everything except `return_value`/`return_void`, which a promise must not
// declare both of and so live in the `task_promise<T>` / `task_promise<void>`
// wrappers below. `Derived` is that wrapper (the real promise type).
template <typename T, typename Derived, bool Local = false> class task_promise_core : public coro_promise_base {
public:
  task_promise_core() noexcept {}
  task_promise_core(const task_promise_core &) = delete;
  task_promise_core &operator=(const task_promise_core &) = delete;
  ~task_promise_core() {
    RELOCO_UNSAFE("r_ holds a constructed result exactly when has_ is set, and is destroyed once here") {
      if (has_)
        r_.~result<T>();
    }
  }

  RELOCO_CORO_WRAPPER [[nodiscard]] task<T, Local> get_return_object() noexcept;

  std::suspend_always initial_suspend() noexcept { return {}; }

  struct final_awaiter {
    bool await_ready() const noexcept { return false; }
    std::coroutine_handle<> await_suspend(std::coroutine_handle<Derived> self) const noexcept {
      return self.promise().continuation();
    }
    void await_resume() const noexcept {}
  };
  final_awaiter final_suspend() noexcept { return {}; }

  // Exceptions are out of scope for reloco.
  [[noreturn]] void unhandled_exception() noexcept { RELOCO_TRAP(); }

  // ---- co_await support -------------------------------------------------

  // Awaiting a result<U> yields its value; an error ends this coroutine with it. The result is taken out once, as
  // Rust's `Ready(Option<T>)` future takes its value in `poll`.
  template <typename U> struct try_awaiter {
    optional<result<U>> r;
    task_promise_core *self;
    bool await_ready() const noexcept { return r.value().has_value(); }
    std::coroutine_handle<> await_suspend(std::coroutine_handle<>) noexcept {
      RELOCO_UNSAFE(
          "self is the promise whose await_transform built this awaiter; the awaiter lives in its suspended frame") {
        return self->abandon(r.value().error());
      }
    }
    U await_resume() noexcept {
      if constexpr (!std::is_void_v<U>)
        return r.take().value().value();
    }
  };

  struct fail_awaiter {
    error err;
    task_promise_core *self;
    bool await_ready() const noexcept { return false; }
    std::coroutine_handle<> await_suspend(std::coroutine_handle<>) noexcept {
      RELOCO_UNSAFE(
          "self is the promise whose await_transform built this awaiter; the awaiter lives in its suspended frame") {
        return self->abandon(err);
      }
    }
    void await_resume() const noexcept {}
  };

  template <typename U> try_awaiter<U> await_transform(result<U> &&r) noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE(
        "the awaiter is built inside this promise's own co_await and lives in its frame, so this outlives it") {
      return try_awaiter<U>{std::move(r), this};
    }
  }

  fail_awaiter await_transform(reloco::unexpected<error> &&err) noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE(
        "the awaiter is built inside this promise's own co_await and lives in its frame, so this outlives it") {
      return fail_awaiter{err.value(), this};
    }
  }

  // Any other awaitable (e.g. another task, a user event) is awaited as is.
  template <typename A> A &&await_transform(A &&a RELOCO_LIFETIMEBOUND) & noexcept { return static_cast<A &&>(a); }

  // ---- state ------------------------------------------------------------

  [[nodiscard]] bool finished() const noexcept { return has_; }

  result<T> take() noexcept {
    if (!has_)
      return reloco::unexpected(error::invalid_state);
    RELOCO_UNSAFE("has_ is set (checked above), so r_ holds a constructed result") { return std::move(r_); }
  }

protected:
  template <typename... Args> void emplace_result(Args &&...args) noexcept {
    RELOCO_UNSAFE("the result is stored once per coroutine: by return_value/return_void at its end, or by abandon, "
                  "after which the frame is never resumed; so r_ is not yet constructed") {
      new (&r_) result<T>(std::forward<Args>(args)...);
    }
    has_ = true;
  }

  void emplace_error(error e) noexcept { emplace_result(reloco::unexpected(e)); }

private:
  // Finishes the coroutine early from a suspension point with `e` and hands
  // control to whoever awaits it; the frame is destroyed by the owning task.
  std::coroutine_handle<> abandon(error e) noexcept {
    emplace_error(e);
    return continuation();
  }

  union {
    result<T> r_;
  };
  bool has_ = false;
};

template <typename T, bool Local = false>
class task_promise : public task_promise_core<T, task_promise<T, Local>, Local> {
public:
  // Not a result<bool> into a task<bool>: that would co_return its has_value() (detail::converts_to_value_v).
  template <typename U = T, std::enable_if_t<detail::converts_to_value_v<T, U, void>, int> = 0>
  void return_value(U &&value) noexcept {
    this->emplace_result(std::forward<U>(value));
  }

  void return_value(reloco::unexpected<error> &&err) noexcept { this->emplace_error(err.value()); }

  // Declared on the promise itself (not the CRTP base): some front ends only
  // accept the hook when it is a member of the exact promise type.
  RELOCO_CORO_WRAPPER static task<T, Local> get_return_object_on_allocation_failure() noexcept;
};

template <bool Local>
class task_promise<void, Local> : public task_promise_core<void, task_promise<void, Local>, Local> {
public:
  void return_void() noexcept { this->emplace_result(); }

  RELOCO_CORO_WRAPPER static task<void, Local> get_return_object_on_allocation_failure() noexcept;
};

} // namespace detail

/**
 * @brief Lazy, move-only coroutine returning `result<T>`.
 *
 * @code
 * reloco::task<int> parse(int v) {
 *   // A result<U> awaited here yields U, or ends this coroutine with the error.
 *   int checked = co_await validate(v);
 *   // `co_return` a plain T for success...
 *   if (checked > 100)
 *     co_return reloco::unexpected(reloco::error::out_of_range); // ...or an error.
 *   co_return checked;
 * }
 *
 * reloco::task<void> run() {
 *   // Awaiting a task yields its result<T>; await that again to propagate errors.
 *   auto r = co_await parse(7);
 *   int v = co_await std::move(r);
 *   (void)v;
 * }
 * @endcode
 *
 * Drive a top-level task with `resume()` until `done()`, then `take()`.
 * Dropping a task destroys its frame (including a suspended one).
 */
template <typename T, bool Local> class [[nodiscard]] RELOCO_CORO_LIFETIMEBOUND RELOCO_STAYS_ON_THREAD_IF(Local) task {
public:
  using promise_type = detail::task_promise<T, Local>;
  using value_type = T;

  task() noexcept = default;
  task(const task &) = delete;
  task &operator=(const task &) = delete;
  task(task &&other) noexcept : h_(std::exchange(other.h_, {})), err_(other.err_) {}
  task &operator=(task &&other) noexcept {
    if (this != &other) {
      reset();
      h_ = std::exchange(other.h_, {});
      err_ = other.err_;
    }
    return *this;
  }
  ~task() { reset(); }

  /** @brief True once a result (value or error) is available, or if frame allocation failed. */
  [[nodiscard]] bool done() const noexcept { return !h_ || h_.promise().finished(); }

  /**
   * @brief Runs the coroutine until it next suspends or finishes (Rust's `Future::poll`). No-op if already done.
   * @p w is the waker of this poll: the task and every task it is awaiting see it through
   * `reloco::current_waker(handle)`, so a leaf awaitable can keep a copy and wake the task later.
   */
  void resume(const waker &w) noexcept {
    if (done()) {
      return;
    }
    // A task awaiting another task is suspended inside the innermost one; resume that frame.
    std::coroutine_handle<> target = h_;
    RELOCO_UNSAFE("h_ is a live handle (done() checked above); each child link is set by await_suspend while the child "
                  "frame is suspended inside it") {
      detail::coro_promise_base *p = &h_.promise();
      p->set_waker(w);
      for (; p->child_handle(); p = p->child_promise()) {
        target = p->child_handle();
        p->child_promise()->set_waker(w);
      }
    }
    target.resume();
  }

  /** @brief `resume` with a no-op waker: for a caller that resumes the task by hand rather than on a wake. */
  void resume() noexcept { resume(waker()); }

  /**
   * @brief Moves the outcome out; call after `done()`.
   * Fails with `error::allocation_failed` if the frame could not be allocated,
   * or `error::invalid_state` if the task has not finished.
   */
  [[nodiscard]] result<T> take() noexcept {
    if (!h_)
      return reloco::unexpected(err_);
    return h_.promise().take();
  }

  struct awaiter {
    task t;
    detail::coro_promise_base *parent_promise = nullptr; // Non-owning link
    bool await_ready() const noexcept { return t.done(); }
    template <typename P>
    std::coroutine_handle<> await_suspend(std::coroutine_handle<P> parent) noexcept RELOCO_LIFETIMEBOUND {
      t.h_.promise().set_continuation(parent);
      if constexpr (std::is_base_of_v<detail::coro_promise_base, P>) {
        t.h_.promise().set_waker(parent.promise().current_waker()); // the awaited task runs in the parent's poll
        parent.promise().set_child(t.h_, &t.h_.promise());
        parent_promise = &parent.promise();
      }
      return t.h_;
    }
    result<T> await_resume() noexcept {
      if (parent_promise != nullptr) {
        RELOCO_UNSAFE("parent_promise was set in await_suspend to the awaiting coroutine's promise, which is running "
                      "this await_resume") {
          parent_promise->clear_child();
        }
      }
      return t.take();
    }
  };

  /** @brief Awaiting a task starts it and yields its `result<T>`. */
  [[nodiscard]] awaiter operator co_await() && noexcept { return awaiter{std::move(*this)}; }

private:
  friend class detail::task_promise_core<T, detail::task_promise<T, Local>, Local>;
  friend class detail::task_promise<T, Local>;

  explicit task(std::coroutine_handle<promise_type> h) noexcept : h_(h) {}
  explicit task(error err) noexcept : err_(err) {}

  void reset() noexcept {
    if (h_) {
      h_.destroy();
      h_ = nullptr;
    }
  }

  std::coroutine_handle<promise_type> h_{};
  error err_ = error::invalid_state;
};

/**
 * @brief The waker of the poll that is running the task suspending on @p h (Rust's `cx.waker()`): what a leaf
 * awaitable keeps, in `await_suspend`, to wake the task when its event happens. A copy: copies are free.
 * Only a `reloco::task` coroutine has one.
 */
template <typename P> [[nodiscard]] waker current_waker(std::coroutine_handle<P> h) noexcept {
  static_assert(std::is_base_of_v<detail::coro_promise_base, P>,
                "current_waker: only a reloco::task coroutine carries the waker of its poll");
  return h.promise().current_waker();
}

namespace detail {
template <typename T, typename D, bool Local>
RELOCO_CORO_WRAPPER task<T, Local> task_promise_core<T, D, Local>::get_return_object() noexcept {
  RELOCO_UNSAFE("*this is the promise of a coroutine of type D (task_promise_core is only a base of D), so "
                "from_promise gets its frame") {
    return task<T, Local>(std::coroutine_handle<D>::from_promise(static_cast<D &>(*this)));
  }
}
template <typename T, bool Local>
RELOCO_CORO_WRAPPER task<T, Local> task_promise<T, Local>::get_return_object_on_allocation_failure() noexcept {
  return task<T, Local>(error::allocation_failed);
}
template <bool Local>
RELOCO_CORO_WRAPPER task<void, Local> task_promise<void, Local>::get_return_object_on_allocation_failure() noexcept {
  return task<void, Local>(error::allocation_failed);
}
} // namespace detail

/** @brief A `local_task` stays on its thread: it is neither Send nor Sync (Rust: a future that is not Send). */
template <typename T> struct is_send<task<T, true>> : std::false_type {};
template <typename T> struct is_sync<task<T, true>> : std::false_type {};

} // namespace reloco

#else
#define RELOCO_HAS_COROUTINES 0
#endif
