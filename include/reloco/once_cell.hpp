// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file once_cell.hpp
 * @brief `once_cell<T>`, matching Rust's `std::cell::OnceCell<T>`: a
 * single-threaded cell that can be written at most once.
 *
 * It is the unsynchronized sibling of `once_lock<T>`. Without atomics or a
 * futex it costs one byte of state and no system calls, which is what you
 * want for state owned by a single thread or a single interrupt context.
 * It is never `Sync`; use `once_lock<T>` to share a cell between threads.
 *
 * Re-entrant initialization (the initializer function reading or
 * initializing the same cell) cannot produce a value, so it is caught by a
 * checked assertion instead of silently running the initializer twice.
 *
 * As in Rust, `try_set`, `get_or_try_init` and `get_or_init` take the cell
 * shared (`const`, Rust's `&self`) and lend the value shared (`const T`), so
 * two results may coexist; `get_mut` and `take` need it exclusively.
 */

#include "alignment.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "send_sync.hpp"

#include <cstdint>
#include <memory>
#include <functional>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class RELOCO_OWNER once_cell : private detail::requires_explicit_send_sync {
  static_assert(std::is_nothrow_move_constructible_v<T>, "once_cell<T>: T must be nothrow move constructible");

public:
  constexpr once_cell() noexcept = default;

  once_cell(const once_cell &) = delete;
  once_cell &operator=(const once_cell &) = delete;
  once_cell(once_cell &&) = delete;
  once_cell &operator=(once_cell &&) = delete;

  ~once_cell() noexcept {
    RELOCO_UNSAFE("state_ says storage_ holds a live T, destroyed once here") {
      if (state_ == ready)
        ptr()->~T();
    }
  }

  /** @brief The value, or `error::not_initialized` if the cell is still empty. Rust's `OnceCell::get(&self)`. */
  [[nodiscard]] result<const T &> try_get() const & noexcept RELOCO_LIFETIMEBOUND {
    if (state_ != ready)
      return reloco::unexpected(error::not_initialized);
    RELOCO_UNSAFE("state_ says storage_ holds a live T") { return *ptr(); }
  }
  [[nodiscard]] result<const T &> try_get() const && = delete;

  /** @brief Mutable access to the value, or `error::not_initialized`. Rust's `OnceCell::get_mut(&mut self)`. */
  [[nodiscard]] result<T &> try_get_mut() & noexcept RELOCO_LIFETIMEBOUND {
    if (state_ != ready)
      return reloco::unexpected(error::not_initialized);
    RELOCO_UNSAFE("state_ says storage_ holds a live T") { return *ptr(); }
  }

  /** @brief Stores `value`; fails with `error::already_exists` if the cell is
   * already set. */
  [[nodiscard]] result<void> try_set(T value) const noexcept {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      if (state_ == ready)
        return reloco::unexpected(error::already_exists);
      RELOCO_ASSERT(state_ == empty, "once_cell::try_set: called while the cell is being initialized");
      ::new (static_cast<void *>(slot())) T(std::move(value));
      state_ = ready;
      return {};
    }
  }

  /** @brief Returns the value, running the fallible initializer `f`
   * (returning `result<T>`) if the cell is empty. A failed initializer
   * leaves the cell empty so it can be retried. */
  template <typename F>
  [[nodiscard]] result<const T &>
  get_or_try_init(F &&f) const & noexcept(std::is_nothrow_invocable_v<F &>) RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      if (state_ == ready)
        return *ptr();
      RELOCO_ASSERT(state_ == empty, "once_cell::get_or_try_init: re-entrant initialization of the same cell");

      state_ = initializing;
      result<T> init_result = f();
      if (!init_result) {
        state_ = empty;
        return reloco::unexpected(init_result.error());
      }
      ::new (static_cast<void *>(slot())) T(std::move(*init_result));
      state_ = ready;
      return *ptr();
    }
  }

  /** @brief Returns the value, running the infallible initializer `f`
   * (returning `T`) if the cell is empty. */
  template <typename F>
  [[nodiscard]] const T &get_or_init(F &&f) const & noexcept(std::is_nothrow_invocable_v<F &>) RELOCO_LIFETIMEBOUND {
    auto init_result = get_or_try_init(
        [&f]() noexcept(std::is_nothrow_invocable_v<F &>) -> result<T> { return result<T>(std::forward<F>(f)()); });
    RELOCO_ASSERT(init_result.has_value(), "once_cell::get_or_init: unreachable -- wrapped closure never fails");
    return init_result.value();
  }

  /** @brief Moves the value out and leaves the cell empty;
   * `error::not_initialized` if it was empty. */
  [[nodiscard]] result<T> take() noexcept {
    if (state_ != ready)
      return reloco::unexpected(error::not_initialized);
    RELOCO_UNSAFE("state_ says storage_ holds a live T, checked above: moved out and destroyed once") {
      result<T> taken(std::move(*ptr()));
      ptr()->~T();
      state_ = empty;
      return taken;
    }
  }

  /** @brief Takes the value out of the cell, which no one else can reach (Rust's `OnceCell::into_inner`). */
  [[nodiscard]] result<T> into_inner() && noexcept { return take(); }

private:
  [[nodiscard]] RELOCO_ASSUME_ALIGNED(effective_alignment_v<T>,
                                      "storage_ is declared alignas(effective_alignment_v<T>)") T *ptr() & noexcept
      RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("only the address is taken; callers use it only while state_ says the cell is ready") {
      return std::addressof(storage_.value_);
    }
  }

  [[nodiscard]] RELOCO_ASSUME_ALIGNED(
      effective_alignment_v<T>,
      "storage_ is declared alignas(effective_alignment_v<T>)") const T *ptr() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("only the address is taken; callers use it only while state_ says the cell is ready") {
      return std::addressof(storage_.value_);
    }
  }

  [[nodiscard]] RELOCO_ASSUME_ALIGNED(
      effective_alignment_v<T>,
      "storage_ is declared alignas(effective_alignment_v<T>)") const T *ptr() const && = delete;

  // Where a shared caller constructs the value, while state_ says no value is live and no reference to one exists.
  [[nodiscard]] T *slot() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("only the address is taken; it is written only while state_ is empty or initializing") {
      return std::addressof(storage_.value_);
    }
  }

  union storage_type {
    constexpr storage_type() noexcept : dummy_('\0') {}
    ~storage_type() noexcept {}

    char dummy_;
    T value_;
  };

  static constexpr std::uint8_t empty = 0;
  static constexpr std::uint8_t initializing = 1;
  static constexpr std::uint8_t ready = 2;

  RELOCO_UNSAFE("Rust's UnsafeCell in OnceCell: written once, while state_ says no value is live; the cell is not Sync")
  alignas(effective_alignment_v<T>) mutable storage_type storage_{};
  RELOCO_UNSAFE("Rust's Cell<State> in OnceCell: a plain byte, read and written only by the owning thread")
  mutable std::uint8_t state_{empty};
};

/** @brief A `once_cell<T>` moves between threads exactly when its `T` does. */
template <typename T>
struct RELOCO_UNSAFE("it owns its T and nothing else; moved to another thread, only that thread reaches the T")
    is_send<once_cell<T>> : is_send<T> {};

/** @brief Unsynchronized interior mutability: never `Sync`. */
template <typename T> struct is_sync<once_cell<T>> : std::false_type {};

} // namespace reloco
