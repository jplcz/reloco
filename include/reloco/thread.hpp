// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file thread.hpp
 * @brief OS thread creation and Rust-like `thread::spawn`/`JoinHandle<T>`.
 *
 * Two layers, exactly like `mutex.hpp`/`guarded_mutex.hpp`:
 *
 * - **`thread`**: a raw, backend-selected OS thread handle. Constructed
 *   only through the fallible `try_spawn(function<void()> &&entry,
 *   allocator_ref)`, which reports a creation failure (e.g. a
 *   `pthread_create` `EAGAIN`, or `std::thread`'s constructor throwing
 *   `std::system_error`) as `result<thread>` instead of throwing or
 *   asserting -- unlike lock/unlock misuse elsewhere in `mutex.hpp`,
 *   running out of OS thread resources is a normal runtime condition, not
 *   a programming bug.
 * - **`spawn(F &&, allocator_ref)` / `join_handle<R>`**: the Rust-facing
 *   layer, matching `std::thread::spawn`/`std::thread::JoinHandle<T>`.
 *   Built generically on top of `thread` + `function<void()>` (see
 *   `function.hpp`), so it needs no backend-specific code of its own and
 *   works unchanged under a custom backend too.
 *
 * Backend selection mirrors `mutex.hpp` exactly:
 *
 * - **`RELOCO_THREAD_BACKEND_STD`**: wraps `<thread>`.
 * - **`RELOCO_THREAD_BACKEND_PTHREAD`**: wraps `<pthread.h>` directly.
 * - Neither defined: auto-selected -- `RELOCO_THREAD_BACKEND_PTHREAD` when
 *   `<pthread.h>` is available (`RELOCO_HAS_INCLUDE`), otherwise
 *   `RELOCO_THREAD_BACKEND_STD`.
 * - **`RELOCO_THREAD_BACKEND_CUSTOM`**: suppresses both built-in backends.
 *   An application/kernel targeting a platform with neither pthread nor a
 *   hosted `<thread>` -- an RTOS with its own task API, a freestanding
 *   target, ... -- supplies its own `reloco::thread`/`reloco::thread_id`/
 *   `reloco::this_thread::get_id()`/`reloco::this_thread::yield()`/
 *   `reloco::available_parallelism()` matching the same public API. As with `RELOCO_MUTEX_BACKEND_CUSTOM`
 *   (see `mutex.hpp` for the full rationale), this header `#include`s a
 *   fixed path, `detail/porting/thread.hpp`, right at the point the
 *   built-in backend would otherwise have defined these -- so correctness
 *   never depends on where else the application happens to include its
 *   replacement from. That file does not ship in this repository (only
 *   `detail/porting/thread.template.hpp`, an unused documentation-only
 *   scaffold, does); supply it yourself, most conveniently through the
 *   `JPLCZ_RELOCO_PORTING_HEADERS` CMake variable (see `CMakeLists.txt`):
 *
 * @code
 * // reloco_user_config.hpp
 * #define RELOCO_THREAD_BACKEND_CUSTOM
 *
 * // include/reloco/detail/porting/thread.hpp (this exact path/name).
 * namespace reloco {
 * class thread_id { ... };  // EqualityComparable, default-constructs to
 *                            // "no thread" (matches a default-constructed
 *                            // std::thread::id).
 * class thread {            // native_handle_type, try_spawn(function<void()>&&,
 *   ...                     // allocator_ref) -> result<thread>, joinable(),
 * };                        // join(), detach(), get_id(), native_handle().
 * namespace this_thread {
 * thread_id get_id() noexcept;
 * void yield() noexcept;
 * }
 * result<non_zero<std::size_t>> available_parallelism() noexcept;
 * } // namespace reloco
 * @endcode
 *
 * `spawn`/`join_handle<R>` only ever call that same small surface, so a
 * custom backend needs no changes to either.
 *
 * - **`thread_builder`**: matches Rust's `std::thread::Builder`, letting a
 *   caller request a thread name and/or stack size before spawning
 *   (`thread_builder().name("worker").stack_size(1 << 20).spawn(f)`).
 *   Unlike `spawn`/`join_handle<R>`, this layer is *not* backend-generic:
 *   naming a thread and sizing its stack are OS/libc-specific facilities
 *   (`pthread_attr_setstacksize`, `pthread_setname_np`/
 *   `pthread_set_name_np`) with no portable equivalent, so `thread_builder`
 *   is only defined for the built-in `PTHREAD`/`STD` backends and does not
 *   exist at all under `RELOCO_THREAD_BACKEND_CUSTOM`. This is
 *   deliberate: a kernel/RTOS providing its own thread/task backend
 *   already has its own native way to name a task and choose its stack
 *   size at creation time (often mandatory, unlike POSIX's optional
 *   attributes) -- there is no one shared shape to standardize here, so a
 *   custom backend that wants this ergonomic layer defines its own
 *   `thread_builder`-shaped type against its own task-creation API,
 *   exactly like it already does for `thread`/`thread_id` itself.
 *
 * Every fallible entry point returns `reloco::result<T>` (see `error.hpp`).
 *
 * Like `unique_ptr.hpp`/`function.hpp`/`rc.hpp`, this file keeps its raw
 * operations in narrow `RELOCO_UNSAFE("reason")` blocks: `try_spawn`'s bodies placement-new/
 * placement-destroy directly into raw allocator storage (the `PTHREAD`
 * backend additionally boxes `function<void()>` on the heap to cross
 * `pthread_create`'s `void *` boundary), which has no bounds-tracked
 * alternative. The public API itself never exposes a raw pointer or
 * caller-supplied storage.
 */

#include "atomic_context.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "function.hpp"
#include "hint.hpp"
#include "inline_string.hpp"
#include "lifetime.hpp"
#include "non_zero.hpp"
#include "optional.hpp"
#include "send_sync.hpp"
#include "shared_ptr.hpp"
#include "unique_ptr.hpp"
#include "unsafe_cell.hpp"

#include <atomic>
#include <cstddef>
#include <new>
#include <type_traits>
#include <utility>

#if !defined(RELOCO_THREAD_BACKEND_CUSTOM)

#if !defined(RELOCO_THREAD_BACKEND_STD) && !defined(RELOCO_THREAD_BACKEND_PTHREAD)
#if RELOCO_HAS_INCLUDE(<pthread.h>)
#define RELOCO_THREAD_BACKEND_PTHREAD 1
#else
#define RELOCO_THREAD_BACKEND_STD 1
#endif
#endif

// The backend's system headers, at file scope: included inside namespace reloco they would declare their names
// there.
#if defined(RELOCO_THREAD_BACKEND_PTHREAD)
#include <pthread.h>
#if defined(__FreeBSD__)
#include <pthread_np.h>
#endif
#include <sched.h>
#include <unistd.h>
#else
#include <system_error>
#include <thread>
#if RELOCO_HAS_INCLUDE(<pthread.h>) && (defined(__linux__) || defined(__FreeBSD__))
#include <pthread.h>
#if defined(__FreeBSD__)
#include <pthread_np.h>
#endif
#endif
#endif

namespace reloco {

#if defined(RELOCO_THREAD_BACKEND_PTHREAD)

/**
 * @brief Opaque, `EqualityComparable` thread identity, matching
 * `std::thread::id`. Default-constructed means "no associated thread"
 * (never equal to any real thread's id, including another default-
 * constructed `thread_id`'s -- matches `std::thread::id`'s own rule).
 */
class thread_id {
public:
  constexpr thread_id() noexcept = default;

  [[nodiscard]] static thread_id current() noexcept { return thread_id(pthread_self()); }

  [[nodiscard]] friend bool operator==(const thread_id &lhs, const thread_id &rhs) noexcept {
    if (lhs.has_value_ != rhs.has_value_)
      return false;
    if (!lhs.has_value_)
      return false; // Two "no thread" ids are never equal (matches std::thread::id).
    return pthread_equal(lhs.handle_, rhs.handle_) != 0;
  }

  [[nodiscard]] friend bool operator!=(const thread_id &lhs, const thread_id &rhs) noexcept { return !(lhs == rhs); }

private:
  friend class thread;
  explicit thread_id(pthread_t handle) noexcept : has_value_(true), handle_(handle) {}

  bool has_value_ = false;
  pthread_t handle_{};
};

namespace detail {

/** @brief Heap-boxed `function<void()>` passed through `pthread_create`'s
 * single `void *` argument, freed by the trampoline once the callable has
 * run. `name` is empty for a plain `try_spawn` and non-empty only when
 * spawned through `thread_builder::spawn` (see `try_spawn_named` below);
 * either way it costs nothing beyond a few stack-sized inline bytes since
 * `inline_string` never allocates. */
// Allocator handle is borrowed by design.
struct thread_entry_box {
  function<void()> entry;
  allocator_ref alloc;
  inline_string<15> name;
};

} // namespace detail

/**
 * @brief Raw OS thread handle backed by `pthread_t`. Move-only; asserts if
 * destroyed/reassigned while still joinable, matching `std::thread`'s own
 * "must join or detach first" contract (as an assertion trap rather than
 * an unconditional `std::terminate`, matching the rest of reloco's
 * hardened style).
 */
class thread {
public:
  using native_handle_type = pthread_t;

  constexpr thread() noexcept = default;

  thread(thread &&other) noexcept : handle_(other.handle_), joinable_(other.joinable_) { other.joinable_ = false; }

  thread &operator=(thread &&other) noexcept {
    if (this != &other) {
      RELOCO_ASSERT(!joinable_, "thread: reassigned while still joinable (call join()/detach() first)");
      handle_ = other.handle_;
      joinable_ = other.joinable_;
      other.joinable_ = false;
    }
    return *this;
  }

  thread(const thread &) = delete;
  thread &operator=(const thread &) = delete;

  ~thread() noexcept {
    RELOCO_ASSERT(!joinable_, "thread: destroyed while still joinable (call join()/detach() first)");
  }

  /**
   * @brief Spawns a new OS thread running `entry` to completion. `alloc`
   * only backs the small internal box needed to pass `entry` through
   * `pthread_create`'s `void *` argument, freed by the spawned thread
   * itself once `entry` has run.
   */
  [[nodiscard]] RELOCO_UNSAFE("callers pass an entry that is Send and borrows nothing that dies before the thread is "
                              "joined: it runs on a new thread") static RELOCO_API
      result<thread> try_spawn(function<void()> &&entry, allocator_ref alloc = default_allocator()) noexcept;

  /**
   * @brief Like `try_spawn`, but additionally applies @p stack_size (via
   * `pthread_attr_setstacksize`, if present) and @p name (via
   * `pthread_setname_np`/`pthread_set_name_np`, best-effort, applied by
   * the spawned thread to itself before running `entry`, truncated to
   * `inline_string<15>`'s 15-character capacity -- matching Linux's own
   * 16-byte-including-NUL `TASK_COMM_LEN` limit). Backs `thread_builder`;
   * not part of the minimal custom-backend surface (see this file's
   * top-level docs).
   */
  [[nodiscard]] RELOCO_UNSAFE("callers pass an entry that is Send and borrows nothing that dies before the thread is "
                              "joined: it runs on a new thread") static RELOCO_API
      result<thread> try_spawn_named(function<void()> &&entry, allocator_ref alloc, optional<std::size_t> stack_size,
                                     inline_string<15> name) noexcept;

  [[nodiscard]] bool joinable() const noexcept { return joinable_; }

  RELOCO_MIGHT_SLEEP RELOCO_API void join() & noexcept;

  RELOCO_API void detach() & noexcept;

  [[nodiscard]] thread_id get_id() const noexcept { return joinable_ ? thread_id(handle_) : thread_id(); }

  [[nodiscard]] native_handle_type native_handle() noexcept { return handle_; }

private:
  pthread_t handle_{};
  bool joinable_ = false;
};

namespace this_thread {

[[nodiscard]] inline thread_id get_id() noexcept { return thread_id::current(); }

inline void yield() noexcept {
#if defined(RELOCO_MODEL_CHECK)
  hint::spin_loop();
#else
  sched_yield();
#endif
}

} // namespace this_thread

/**
 * @brief How many threads can usefully run at once (Rust's `std::thread::available_parallelism`), as the thread
 * backend reports it. Fails with `error::unsupported_operation` when it does not know.
 */
[[nodiscard]] RELOCO_API result<non_zero<std::size_t>> available_parallelism() noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "thread_pthread.ipp"
#endif

#elif defined(RELOCO_THREAD_BACKEND_STD)

// std-interop-begin: opt-in backend wrapping <thread> directly, selected
// only when pthreads is unavailable.

/**
 * @brief Opaque, `EqualityComparable` thread identity wrapping
 * `std::thread::id` directly.
 */
class thread_id {
public:
  constexpr thread_id() noexcept = default;

  [[nodiscard]] static thread_id current() noexcept { return thread_id(std::this_thread::get_id()); }

  [[nodiscard]] friend bool operator==(const thread_id &lhs, const thread_id &rhs) noexcept {
    // Reloco contract: Two "no thread" ids are never equal.
    // std::thread::id{} is the standard's guaranteed "no thread" state.
    if (lhs.id_ == std::thread::id{})
      return false;

    return lhs.id_ == rhs.id_;
  }

  [[nodiscard]] friend bool operator!=(const thread_id &lhs, const thread_id &rhs) noexcept { return !(lhs == rhs); }

private:
  friend class thread;
  explicit thread_id(std::thread::id id) noexcept : id_(id) {}

  std::thread::id id_{};
};

/**
 * @brief Raw OS thread handle wrapping `std::thread`. Move-only; asserts if
 * destroyed/reassigned while still joinable, matching `std::thread`'s own
 * "must join or detach first" contract (as an assertion trap rather than
 * an unconditional `std::terminate`, matching the rest of reloco's
 * hardened style).
 */
class thread {
public:
  using native_handle_type = std::thread::native_handle_type;

  constexpr thread() noexcept = default;

  thread(thread &&other) noexcept = default;

  thread &operator=(thread &&other) noexcept {
    if (this != &other) {
      RELOCO_ASSERT(!handle_.joinable(), "thread: reassigned while still joinable (call join()/detach() first)");
      handle_ = std::move(other.handle_);
    }
    return *this;
  }

  thread(const thread &) = delete;
  thread &operator=(const thread &) = delete;

  ~thread() noexcept {
    RELOCO_ASSERT(!handle_.joinable(), "thread: destroyed while still joinable (call join()/detach() first)");
  }

  /**
   * @brief Spawns a new OS thread running `entry` to completion. `alloc`
   * is unused by this backend (`std::thread` manages its own internal
   * storage); accepted only to keep the same signature as the `PTHREAD`
   * backend, so `spawn`/`join_handle<R>` need no backend-specific code.
   */
  [[nodiscard]] RELOCO_UNSAFE("callers pass an entry that is Send and borrows nothing that dies before the thread is "
                              "joined: it runs on a new thread") static RELOCO_API
      result<thread> try_spawn(function<void()> &&entry, allocator_ref alloc = default_allocator()) noexcept;

  /**
   * @brief Like `try_spawn`, but additionally applies @p stack_size and
   * @p name where this backend can. `std::thread` has no portable stack-
   * size knob at all: a non-empty @p stack_size fails with
   * `error::unsupported_operation` rather than silently ignoring the
   * request. @p name is applied best-effort via `pthread_setname_np` on
   * `native_handle()` when `<pthread.h>` is available (glibc/musl's
   * `std::thread` is itself a `pthread_t` wrapper on those platforms);
   * silently skipped where it is not. Backs `thread_builder`; not part of
   * the minimal custom-backend surface (see this file's top-level docs).
   */
  [[nodiscard]] RELOCO_UNSAFE("callers pass an entry that is Send and borrows nothing that dies before the thread is "
                              "joined: it runs on a new thread") static RELOCO_API
      result<thread> try_spawn_named(function<void()> &&entry, allocator_ref alloc, optional<std::size_t> stack_size,
                                     inline_string<15> name) noexcept;

  [[nodiscard]] bool joinable() const noexcept { return handle_.joinable(); }

  RELOCO_MIGHT_SLEEP void join() & noexcept {
    RELOCO_ASSERT(handle_.joinable(), "thread: join() called on a non-joinable thread");
    handle_.join();
  }

  void detach() & noexcept {
    RELOCO_ASSERT(handle_.joinable(), "thread: detach() called on a non-joinable thread");
    handle_.detach();
  }

  [[nodiscard]] thread_id get_id() const noexcept { return thread_id(handle_.get_id()); }

  [[nodiscard]] native_handle_type native_handle() noexcept { return handle_.native_handle(); }

private:
  std::thread handle_;
};

namespace this_thread {

[[nodiscard]] inline thread_id get_id() noexcept { return thread_id::current(); }

inline void yield() noexcept {
#if defined(RELOCO_MODEL_CHECK)
  hint::spin_loop();
#else
  std::this_thread::yield();
#endif
}

} // namespace this_thread

/**
 * @brief How many threads can usefully run at once (Rust's `std::thread::available_parallelism`), as the thread
 * backend reports it. Fails with `error::unsupported_operation` when it does not know.
 */
[[nodiscard]] RELOCO_API result<non_zero<std::size_t>> available_parallelism() noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "thread_std.ipp"
#endif

// std-interop-end

#endif // RELOCO_THREAD_BACKEND_*

} // namespace reloco

#else // RELOCO_THREAD_BACKEND_CUSTOM

// See this file's top-level docs and `detail/porting/thread.template.hpp`
// for the exact API this must provide -- including opening its own
// `namespace reloco { ... }`, exactly like the built-in definitions above.
#include "detail/porting/thread.hpp"

#endif // !RELOCO_THREAD_BACKEND_CUSTOM

namespace reloco {
template <typename R> class join_handle;

template <typename F, typename R = std::invoke_result_t<std::decay_t<F> &>>
[[nodiscard]] result<join_handle<R>> spawn(F &&f RELOCO_REQUIRE_SEND RELOCO_REQUIRE_STATIC,
                                           allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept;

namespace detail {
/**
 * @brief Where a spawned thread leaves its result for `join()` (Rust's `Packet<T>`): the thread writes the value once,
 * then sets `finished`; the handle reads it after joining.
 */
template <typename R> struct thread_result_slot {
  unsafe_cell<optional<R>> value;
  // Set by the thread through its shared handle: an atomic, changed through shared access.
  mutable std::atomic<bool> finished{false};
};

template <> struct thread_result_slot<void> {
  // Set by the thread through its shared handle: an atomic, changed through shared access.
  mutable std::atomic<bool> finished{false};
};

template <typename F, typename R>
[[nodiscard]] RELOCO_UNSAFE("callers pass an f that is Send, and keep what it borrows alive until the thread finishes")
    result<join_handle<R>> spawn_unchecked(F &&f, allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                           optional<std::size_t> stack_size, const inline_string<15> *name) noexcept;
} // namespace detail

/**
 * @brief Owned handle to a spawned thread's eventual result, matching
 * Rust's `std::thread::JoinHandle<T>`. Move-only.
 *
 * Unlike Rust (where dropping a `JoinHandle` silently detaches the
 * thread), the destructor here blocks and joins if still joinable --
 * matching C++20 `std::jthread`'s safer default instead: reloco would
 * rather a caller notice an unexpectedly long-blocking destructor than
 * silently leak a still-running, unreachable thread. Call `detach()`
 * explicitly to opt in to Rust's/`std::thread`'s original behavior.
 */
template <typename R> class [[nodiscard]] RELOCO_OWNER join_handle : private detail::requires_explicit_send_sync {
public:
  constexpr join_handle() noexcept = default;

  join_handle(join_handle &&) noexcept = default;
  join_handle &operator=(join_handle &&) noexcept = default;
  join_handle(const join_handle &) = delete;
  join_handle &operator=(const join_handle &) = delete;

  ~join_handle() noexcept {
    if (thread_.joinable())
      thread_.join();
  }

  [[nodiscard]] bool joinable() const noexcept { return thread_.joinable(); }

  [[nodiscard]] thread_id get_id() const noexcept { return thread_.get_id(); }

  /**
   * @brief Blocks until the thread finishes, then moves its result out.
   * Consumes `*this`. Matches Rust's `JoinHandle::join()` (minus the
   * `Result<T, Box<dyn Any + Send>>` wrapping for a panicking thread: an
   * exception escaping `F` -- or `F` itself not being `noexcept` -- calls
   * `std::terminate` here exactly like an uncaught exception escaping any
   * other thread's entry function would).
   */
  [[nodiscard]] R join() && noexcept {
    RELOCO_ASSERT(thread_.joinable(), "join_handle: already joined/detached");
    thread_.join();
    RELOCO_UNSAFE("the thread is joined: it wrote the value and will not touch it again") {
      optional<R> &value = slot_->value.get();
      RELOCO_ASSERT(value.has_value(), "join_handle: internal error, thread produced no result");
      return std::move(value).value();
    }
  }

  /**
   * @brief Whether the thread's function has returned (Rust's `JoinHandle::is_finished`): `join()` would then not
   * block for long. Never blocks.
   */
  [[nodiscard]] bool is_finished() const noexcept {
    RELOCO_ASSERT(slot_ != nullptr, "join_handle: no thread");
    return slot_->finished.load(std::memory_order_acquire);
  }

  /** @brief Detaches the underlying thread, matching Rust's drop-without-
   * join behavior. Consumes `*this`; the result (if any) is never
   * retrievable afterward. */
  void detach() && noexcept {
    RELOCO_ASSERT(thread_.joinable(), "join_handle: already joined/detached");
    thread_.detach();
  }

private:
  template <typename F, typename R2>
  friend result<join_handle<R2>> detail::spawn_unchecked(F &&, allocator_ref, optional<std::size_t>,
                                                         const inline_string<15> *) noexcept;

  thread thread_;
  // Shared with the thread, which writes the result into it: a detached thread keeps it alive (Rust's
  // Arc<Packet<T>>).
  shared_ptr<detail::thread_result_slot<R>> slot_;
};

/** @brief `void`-returning specialization: no result slot to retrieve. */
template <> class [[nodiscard]] join_handle<void> : private detail::requires_explicit_send_sync {
public:
  constexpr join_handle() noexcept = default;

  join_handle(join_handle &&) noexcept = default;
  join_handle &operator=(join_handle &&) noexcept = default;
  join_handle(const join_handle &) = delete;
  join_handle &operator=(const join_handle &) = delete;

  ~join_handle() noexcept {
    if (thread_.joinable())
      thread_.join();
  }

  [[nodiscard]] bool joinable() const noexcept { return thread_.joinable(); }

  [[nodiscard]] thread_id get_id() const noexcept { return thread_.get_id(); }

  /** @brief Blocks until the thread finishes. Consumes `*this`. */
  RELOCO_MIGHT_SLEEP void join() && noexcept {
    RELOCO_ASSERT(thread_.joinable(), "join_handle: already joined/detached");
    thread_.join();
  }

  /** @brief Whether the thread's function has returned (Rust's `JoinHandle::is_finished`). Never blocks. */
  [[nodiscard]] bool is_finished() const noexcept {
    RELOCO_ASSERT(slot_ != nullptr, "join_handle: no thread");
    return slot_->finished.load(std::memory_order_acquire);
  }

  /** @brief Detaches the underlying thread. Consumes `*this`. */
  void detach() && noexcept {
    RELOCO_ASSERT(thread_.joinable(), "join_handle: already joined/detached");
    thread_.detach();
  }

private:
  template <typename F, typename R2>
  friend result<join_handle<R2>> detail::spawn_unchecked(F &&, allocator_ref, optional<std::size_t>,
                                                         const inline_string<15> *) noexcept;

  thread thread_;
  // Shared with the thread, which says through it that it has finished.
  shared_ptr<detail::thread_result_slot<void>> slot_;
};

namespace detail {

// Spawns `f` with no check of what it borrows (Rust's spawn_unchecked): `spawn` checks that it borrows nothing,
// `thread_scope::spawn` that its scope outlives it. A non-empty `name` or `stack_size` goes to try_spawn_named.
template <typename F, typename R>
result<join_handle<R>> spawn_unchecked(F &&f, allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                       optional<std::size_t> stack_size, const inline_string<15> *name) noexcept {
  auto start = [&](function<void()> &&entry) noexcept -> result<thread> {
    RELOCO_UNSAFE("entry runs f, which this function's callers ensure is Send and outlived by what it borrows") {
#if !defined(RELOCO_THREAD_BACKEND_CUSTOM)
      if (name || stack_size)
        return thread::try_spawn_named(std::move(entry), alloc, stack_size, name ? *name : inline_string<15>());
#endif
      return thread::try_spawn(std::move(entry), alloc);
    }
  };
  auto slot = try_allocate_combined_shared<thread_result_slot<R>>(alloc);
  if (!slot)
    return reloco::unexpected(slot.error());
  auto entry =
      function<void()>::try_allocate(alloc, [out = *slot, captured_f = std::forward<F>(f)]() mutable noexcept {
        if constexpr (std::is_void_v<R>) {
          captured_f();
        } else {
          RELOCO_UNSAFE("only this thread writes the value, before it sets finished; join() reads it after joining") {
            out->value.get().emplace(captured_f());
          }
        }
        out->finished.store(true, std::memory_order_release);
      });
  if (!entry)
    return reloco::unexpected(entry.error());
  auto spawned = start(std::move(*entry));
  if (!spawned)
    return reloco::unexpected(spawned.error());
  join_handle<R> handle;
  handle.thread_ = std::move(*spawned);
  handle.slot_ = std::move(*slot);
  return handle;
}

} // namespace detail

/**
 * @brief Spawns `f` on a new OS thread, matching Rust's
 * `std::thread::spawn`: `F` must be Send and borrow nothing that dies
 * before the program ends (`F: Send + 'static`), which reloco-tidy checks
 * at the call (`RELOCO_REQUIRE_SEND`, `RELOCO_REQUIRE_STATIC`). A
 * `join_handle` that joins when destroyed does not make borrowing sound:
 * the handle can be leaked. Threads that borrow from the caller's frame
 * run in a `scope` (`scope.hpp`), which joins them before it returns.
 * `F`'s result `R` is moved back to the joining thread by `join()`.
 */
template <typename F, typename R>
[[nodiscard]] result<join_handle<R>> spawn(F &&f RELOCO_REQUIRE_SEND RELOCO_REQUIRE_STATIC,
                                           allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  static_assert(is_send_v<std::decay_t<F>>,
                "reloco::spawn: F must be Send (see send_sync.hpp) -- it (and everything it captures) will run on "
                "another thread");
  static_assert(is_send_v<R>,
                "reloco::spawn: F's return type must be Send -- it is moved back to the joining thread by join()");
  RELOCO_UNSAFE("f is Send and borrows nothing that dies: RELOCO_REQUIRE_SEND and RELOCO_REQUIRE_STATIC check it "
                "at this call") {
    return detail::spawn_unchecked<F, R>(std::forward<F>(f), alloc, {}, nullptr);
  }
}

/**
 * @brief `join_handle<R>` is `Send` exactly when `R` is (it is moved back
 * to the joining thread by `join()`), matching Rust's `impl<T: Send> Send
 * for JoinHandle<T>`.
 */
template <typename R>
struct RELOCO_UNSAFE(
    "its R is moved to the thread that joins, so R is Send; the thread handle itself may be joined from any thread")
    is_send<join_handle<R>> : is_send<R> {};

/** @brief `join_handle<R>` is always `Sync`, regardless of `R` -- its own
 * queries (`joinable()`/`get_id()`) never touch `R` -- matching Rust's
 * `impl<T> Sync for JoinHandle<T>`. */
template <typename R>
struct RELOCO_UNSAFE(
    "through shared access it only answers queries about the thread (its id); join() takes it by value")
    is_sync<join_handle<R>> : std::true_type {};

#if !defined(RELOCO_THREAD_BACKEND_CUSTOM)

/**
 * @brief Builder for spawning a thread with a requested name and/or stack
 * size, matching Rust's `std::thread::Builder`. Only defined for the
 * built-in `PTHREAD`/`STD` backends (see this file's top-level docs for
 * why a custom/kernel backend must supply its own equivalent instead).
 *
 * @code
 * auto handle = thread_builder()
 *                   .name("worker")
 *                   .stack_size(1 << 20)
 *                   .spawn([] { ... });
 * @endcode
 *
 * Every setter is `&&`-qualified and returns `*this` by value, so calls
 * chain directly off a temporary exactly like Rust's builder -- there is
 * no way to hold a half-built `thread_builder` in a variable and reuse it
 * for more than one `spawn()` (matching `std::thread::Builder::spawn`,
 * which likewise consumes `self`).
 */
class thread_builder {
public:
  thread_builder() noexcept = default; // not constexpr: `optional` is not under sanitizers

  /**
   * @brief Requests @p requested_name for the spawned thread, truncated
   * to `inline_string<15>`'s 15-character capacity if longer (matching
   * Linux's own 16-byte-including-NUL `TASK_COMM_LEN` limit) -- an
   * oversized name is reported as `error::capacity_exceeded` from
   * `spawn()` itself rather than silently truncated, so a caller notices.
   * Best-effort at the OS level regardless: some platforms/backends
   * ignore it entirely (see `thread::try_spawn_named`).
   */
  [[nodiscard]] thread_builder &&name(basic_string_view<char> requested_name) && noexcept RELOCO_LIFETIMEBOUND {
    auto created = inline_string<15>::try_create(requested_name);
    if (!created) {
      name_error_ = true;
    } else {
      name_ = inline_string<15>(*created);
    }
    return std::move(*this);
  }

  /**
   * @brief Requests @p bytes for the spawned thread's stack. Honored by
   * the `PTHREAD` backend (via `pthread_attr_setstacksize`); the `STD`
   * backend has no portable equivalent and reports
   * `error::unsupported_operation` from `spawn()` instead of silently
   * ignoring the request.
   */
  [[nodiscard]] thread_builder &&stack_size(std::size_t bytes) && noexcept RELOCO_LIFETIMEBOUND {
    stack_size_ = bytes;
    return std::move(*this);
  }

  /**
   * @brief Spawns `f` with the requested name/stack size, matching Rust's
   * `std::thread::Builder::spawn`. Same `F`/`R` `Send` requirements as
   * the free `spawn()` function (see its docs); consumes `*this`.
   */
  template <typename F, typename R = std::invoke_result_t<std::decay_t<F> &>>
  [[nodiscard]] result<join_handle<R>>
  spawn(F &&f RELOCO_REQUIRE_SEND RELOCO_REQUIRE_STATIC,
        allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) && noexcept {
    static_assert(is_send_v<std::decay_t<F>>,
                  "thread_builder::spawn: F must be Send (see send_sync.hpp) -- it (and everything it captures) "
                  "will run on another thread");
    static_assert(is_send_v<R>, "thread_builder::spawn: F's return type must be Send -- it is moved back to the "
                                "joining thread by join()");
    if (name_error_)
      return reloco::unexpected(error::capacity_exceeded);
    RELOCO_UNSAFE("f is Send and borrows nothing that dies: RELOCO_REQUIRE_SEND and RELOCO_REQUIRE_STATIC check "
                  "it at this call") {
      return detail::spawn_unchecked<F, R>(std::forward<F>(f), alloc, stack_size_, &name_);
    }
  }

private:
  optional<std::size_t> stack_size_;
  inline_string<15> name_;
  bool name_error_ = false;
};

#endif // !RELOCO_THREAD_BACKEND_CUSTOM

} // namespace reloco

// The backend sets the thread types' layout under the same mangled names: every RELOCO_SHARED module must agree
// (detail/abi_check.hpp).
#include "detail/abi_check.hpp"
#if defined(RELOCO_THREAD_BACKEND_CUSTOM)
RELOCO_DETAIL_ABI_CHECK(thread_backend_custom);
#elif defined(RELOCO_THREAD_BACKEND_PTHREAD)
RELOCO_DETAIL_ABI_CHECK(thread_backend_pthread);
#else
RELOCO_DETAIL_ABI_CHECK(thread_backend_std);
#endif
