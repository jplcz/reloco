// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file guarded_mutex.hpp
 * @brief Rust `std::sync::Mutex<T>` equivalent: a mutex that owns the
 * value it protects, instead of C++'s usual convention of pairing a bare
 * `std::mutex` with a separately-declared variable the caller has to
 * remember to lock before touching.
 *
 * `mutex.hpp`'s `mutex`/`recursive_mutex`/`shared_mutex` protect nothing
 * by themselves -- there is nothing stopping code from reading or writing
 * the guarded variable without holding the lock at all. `guarded_mutex<T>`
 * closes that gap: the protected `T` lives inside the `guarded_mutex<T>`
 * itself, and the only way to reach it is through the RAII `guard`
 * returned by `lock()`/`try_lock()`, which releases the lock automatically
 * on destruction. This mirrors Rust's `Mutex<T>`/`MutexGuard<'a, T>`
 * exactly, and is the thread-safe counterpart of `cell.hpp`'s single-
 * threaded `ref_cell<T>`/`mut_guard`.
 *
 * `T` must satisfy `is_send_v<T>` (see `send_sync.hpp`): the mutex
 * synchronizes every access, matching Rust's `unsafe impl<T: Send> Sync
 * for Mutex<T>` bound (`is_sync_v<T>` is not required).
 */

#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "mutex.hpp"
#include "send_sync.hpp"
#include "tuple.hpp"
#include "unsafe_cell.hpp"

#include <cstddef>
#include <type_traits>
#include <utility>

namespace reloco {

class condvar;

/**
 * @brief A mutex that owns the value it protects, matching Rust's
 * `std::sync::Mutex<T>`. `MutexT` must provide `lock()`/`unlock()`/
 * `try_lock()` with the same signatures as `reloco::mutex` (the default);
 * `recursive_mutex` and `shared_mutex` both satisfy this too, though
 * `shared_mutex`'s `lock_shared()`/`unlock_shared()` are not exposed here
 * -- only exclusive access is modeled, matching Rust's `Mutex<T>` (see
 * `mutex.hpp` directly for reader/writer locking without an owned value).
 */
template <typename T, typename MutexT = mutex> class RELOCO_OWNER RELOCO_CAPABILITY("mutex") guarded_mutex {
  static_assert(is_send_v<T>, "guarded_mutex<T>: T must be Send (see send_sync.hpp) -- the mutex synchronizes every "
                              "access, matching Rust's `unsafe impl<T: Send> Sync for Mutex<T>`, but a value that is "
                              "unsound to transfer to another thread at all (e.g. rc<U>/weak_rc<U>) is still unsound "
                              "to guard here, since lock()/try_lock() hand it to whichever thread acquires the lock");

public:
  /**
   * @brief A live exclusive lock on the protected value. Move-only;
   * releases the lock automatically on destruction, matching Rust's
   * `MutexGuard<'a, T>`.
   */
  class guard;

  /**
   * @brief A guard narrowed to a projection of the protected value, made by
   * `guard::map`. Holds the lock until destroyed. It can be waited on with a
   * `condvar` like a `guard`; the predicate of `wait_while` then receives the
   * narrowed value.
   */
  template <typename U> class RELOCO_POINTER RELOCO_SCOPED_CAPABILITY mapped_guard {
  public:
    using value_type = U;
    using mutex_type = MutexT;
    using cell_type = void; ///< Unused: a mapped guard keeps the mutex and the value directly.
    static constexpr bool is_mapped = true;

    mapped_guard(mapped_guard &&other) noexcept : mutex_(other.mutex_), value_(other.value_) {
      other.mutex_ = nullptr;
      other.value_ = nullptr;
    }
    mapped_guard(const mapped_guard &) = delete;
    mapped_guard &operator=(const mapped_guard &) = delete;
    mapped_guard &operator=(mapped_guard &&) = delete;

    ~mapped_guard() noexcept RELOCO_RELEASE() {
      RELOCO_UNSAFE("mutex_ is null (moved from) or the mutex this guard took over from the guard it was mapped from, "
                    "released once here") {
        if (mutex_ != nullptr)
          mutex_->unlock();
      }
    }

    [[nodiscard]] U &operator*() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(mutex_ != nullptr, "mapped_guard used after being moved from");
      RELOCO_UNSAFE(
          "mutex_ is not null (asserted above), so the lock is held and value_ points into the value it guards") {
        return *value_;
      }
    }

    [[nodiscard]] U *operator->() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(mutex_ != nullptr, "mapped_guard used after being moved from");
      return value_;
    }

    [[nodiscard]] U &get_mut() const & noexcept RELOCO_LIFETIMEBOUND { return **this; }

  private:
    friend class guard;
    friend class condvar;
    mapped_guard(MutexT *mutex RELOCO_LIFETIMEBOUND, U *value RELOCO_LIFETIMEBOUND) noexcept
        : mutex_(mutex), value_(value) {}
    MutexT *mutex_;
    U *value_;
  };

  class RELOCO_POINTER RELOCO_SCOPED_CAPABILITY guard {
  public:
    using value_type = T;
    using mutex_type = MutexT;
    using cell_type = guarded_mutex;
    static constexpr bool is_mapped = false;

    guard(guard &&other) noexcept : cell_(other.cell_) { other.cell_ = nullptr; }
    guard(const guard &) = delete;
    /** @brief Releases the lock this guard still holds (if any), then takes over @p other's; enables Rust's
     * `g = cv.wait(g)` idiom, where the guard was moved out and is empty at assignment time. */
    guard &operator=(guard &&other) noexcept RELOCO_NO_THREAD_SAFETY_ANALYSIS {
      if (this != &other) {
        RELOCO_UNSAFE("cell_ is null (moved from) or the mutex this guard holds, released once before taking other's") {
          if (cell_ != nullptr)
            cell_->mutex_.unlock();
        }
        cell_ = other.cell_;
        other.cell_ = nullptr;
      }
      return *this;
    }
    guard &operator=(const guard &) = delete;

    ~guard() noexcept RELOCO_RELEASE() {
      RELOCO_UNSAFE("cell_ is null (moved from) or the mutex this guard holds, released once here") {
        if (cell_ != nullptr)
          cell_->mutex_.unlock();
      }
    }

    [[nodiscard]] T &operator*() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(cell_ != nullptr, "guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above, never disabled) and is the mutex this guard holds, so no other "
                    "guard reaches the value") {
        return cell_->value_.get();
      }
    }

    [[nodiscard]] T *operator->() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(cell_ != nullptr, "guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above, never disabled) and is the mutex this guard holds, so no other "
                    "guard reaches the value") {
        return &cell_->value_.get();
      }
    }

    /** @brief Read-only access to the protected value; equivalent to `*this` with `const` emphasized at the call site.
     */
    [[nodiscard]] const T &get() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(cell_ != nullptr, "guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above, never disabled) and is the mutex this guard holds, so no other "
                    "guard reaches the value") {
        return cell_->value_.get();
      }
    }

    /** @brief Mutable access to the protected value; equivalent to `*this`, spelled out for parity with `get()`. */
    [[nodiscard]] T &get_mut() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(cell_ != nullptr, "guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above, never disabled) and is the mutex this guard holds, so no other "
                    "guard reaches the value") {
        return cell_->value_.get();
      }
    }

    /**
     * @brief Narrows this guard to a part of the protected value (Rust's
     * `MutexGuard::map`). `f` receives `T &` and returns a reference to a
     * field or element of it; the result keeps the mutex locked and
     * unlocks it on destruction. Consumes this guard.
     *
     * Use it to return "a lock on just this field" from a function
     * without exposing the rest of the protected value.
     */
    template <typename F, typename U = std::remove_reference_t<std::invoke_result_t<F, T &>>,
              typename = std::enable_if_t<std::is_lvalue_reference_v<std::invoke_result_t<F, T &>>>>
    [[nodiscard]] mapped_guard<U>
    map(F &&f) && noexcept(std::is_nothrow_invocable_v<F, T &>) RELOCO_NO_THREAD_SAFETY_ANALYSIS {
      RELOCO_ASSERT(cell_ != nullptr, "guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above, never disabled) and is the mutex this guard holds, so no other "
                    "guard reaches the value; the lock passes to the mapped guard (this guard is consumed), which "
                    "keeps projected only while it holds it") {
        U &projected = std::forward<F>(f)(cell_->value_.get());
        mapped_guard<U> result(&cell_->mutex_, &projected);
        cell_ = nullptr;
        return result;
      }
    }

  private:
    friend class guarded_mutex;
    friend class condvar;
    explicit guard(const guarded_mutex *cell RELOCO_LIFETIMEBOUND) noexcept : cell_(cell) {}
    const guarded_mutex *cell_;
  };

  // constexpr, as far as T and MutexT are: a global one behind a spin_lock needs no code to run at the start.
  constexpr guarded_mutex() noexcept(std::is_nothrow_default_constructible_v<T>) : value_() {}
  constexpr explicit guarded_mutex(T value) noexcept(std::is_nothrow_move_constructible_v<T>)
      : value_(std::move(value)) {}

  /** @brief Constructs `T` in place from `args...`, with a default-constructed mutex. */
  template <typename... Args, typename = std::enable_if_t<std::is_constructible_v<T, Args...>>>
  constexpr explicit guarded_mutex(std::in_place_t,
                                   Args &&...args) noexcept(std::is_nothrow_constructible_v<T, Args...>)
      : value_(std::in_place, std::forward<Args>(args)...) {}

  /**
   * @brief Constructs `T` from the elements of `value_args` and the mutex from the elements of `mutex_args`
   * (like `std::pair`'s piecewise constructor). Use `reloco::forward_as_tuple(...)` to pass arguments by reference.
   */
  template <typename... VArgs, typename... MArgs>
  constexpr guarded_mutex(std::piecewise_construct_t, tuple<VArgs...> value_args,
                          tuple<MArgs...> mutex_args) noexcept(std::is_nothrow_constructible_v<T, VArgs...> &&
                                                               std::is_nothrow_constructible_v<MutexT, MArgs...>)
      : guarded_mutex(std::move(value_args), std::index_sequence_for<VArgs...>{}, std::move(mutex_args),
                      std::index_sequence_for<MArgs...>{}) {}

  guarded_mutex(const guarded_mutex &) = delete;
  guarded_mutex &operator=(const guarded_mutex &) = delete;

  /**
   * @brief Blocks until the lock is acquired, then returns a `guard`
   * granting exclusive access to the protected value.
   */
  [[nodiscard]] guard lock() const & noexcept RELOCO_LIFETIMEBOUND RELOCO_ACQUIRE() {
    mutex_.lock();
    return guard(this);
  }

  /**
   * @brief Attempts to acquire the lock without blocking. Fails with
   * `error::busy` if it is already held elsewhere, matching Rust's
   * `Mutex::try_lock() -> Result<MutexGuard<T>, TryLockError<...>>`.
   */
  [[nodiscard]] result<guard> try_lock() const & noexcept RELOCO_LIFETIMEBOUND RELOCO_TRY_ACQUIRE(true) {
    if (!mutex_.try_lock())
      return reloco::unexpected(error::busy);
    return guard(this);
  }

  /**
   * @brief Direct, unguarded mutable access -- sound exactly when the
   * caller already holds an exclusive `guarded_mutex&` (matching Rust's
   * `Mutex::get_mut()`, which borrows `&mut self` at compile time instead
   * of taking the lock at runtime). Unlike Rust, C++ has no borrow
   * checker to enforce that exclusivity, so this is named and annotated
   * `unsafe_`: nothing stops a caller from also holding a `guard` live at
   * the same time, racing this access against it.
   */
  /**
   * @brief Consumes the mutex and returns the protected value (Rust's
   * `Mutex::into_inner`). Safe without locking because an rvalue mutex
   * cannot be locked by anyone else.
   */
  [[nodiscard]] T into_inner() && noexcept(std::is_nothrow_move_constructible_v<T>) {
    return std::move(value_).into_inner();
  }

  [[nodiscard]] RELOCO_UNSAFE("callers ensure no other thread accesses the value meanwhile")
      T &unsafe_get_mut() & noexcept RELOCO_LIFETIMEBOUND {
    return value_.get_mut();
  }

private:
  friend class condvar;

  template <typename... VArgs, std::size_t... VI, typename... MArgs, std::size_t... MI>
  constexpr guarded_mutex(tuple<VArgs...> &&vt, std::index_sequence<VI...>, tuple<MArgs...> &&mt,
                          std::index_sequence<MI...>) noexcept(std::is_nothrow_constructible_v<T, VArgs...> &&
                                                               std::is_nothrow_constructible_v<MutexT, MArgs...>)
      : value_(std::in_place, std::move(vt).template get<VI>()...), mutex_(std::move(mt).template get<MI>()...) {}

  // Changed through shared access only under the lock, which the guards hold (Rust's Mutex<T> holds an
  // UnsafeCell<T>).
  unsafe_cell<T> value_;
  RELOCO_UNSAFE("a lock: the guards lock and unlock it through shared access, and its own operations synchronize")
  mutable MutexT mutex_;
};

/** @brief Moves to another thread with its value and its lock (Rust's `impl<T: Send> Send for Mutex<T>`). */
template <typename T, typename MutexT>
struct RELOCO_UNSAFE("it owns its value and its lock; moved to another thread, only that thread reaches them")
    is_send<guarded_mutex<T, MutexT>> : std::bool_constant<is_send_v<T> && is_send_v<MutexT>> {};

/** @brief Shared between threads when its value may move between them: only the thread holding the lock reaches
 * the value (Rust's `unsafe impl<T: Send> Sync for Mutex<T>`). */
template <typename T, typename MutexT>
struct RELOCO_UNSAFE("the value is reached only through a guard, which holds the lock: one thread at a time, and the "
                     "value may be used by any of them because it is Send")
    is_sync<guarded_mutex<T, MutexT>> : std::bool_constant<is_send_v<T> && is_sync_v<MutexT>> {};

} // namespace reloco
