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
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class once_cell : private detail::requires_explicit_send_sync {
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

  /** @brief The value, or `nullptr` if the cell is still empty. */
  [[nodiscard]] const T *get() const & noexcept RELOCO_LIFETIMEBOUND { return state_ == ready ? ptr() : nullptr; }
  [[nodiscard]] const T *get() const && = delete;

  /** @brief Mutable access to the value, or `nullptr` if the cell is empty. */
  [[nodiscard]] T *get_mut() & noexcept RELOCO_LIFETIMEBOUND { return state_ == ready ? ptr() : nullptr; }

  /** @brief Stores `value`; fails with `error::already_exists` if the cell is
   * already set. */
  [[nodiscard]] result<void> try_set(T value) noexcept {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      if (state_ == ready)
        return reloco::unexpected(error::already_exists);
      RELOCO_ASSERT(state_ == empty, "once_cell::try_set: called while the cell is being initialized");
      ::new (static_cast<void *>(ptr())) T(std::move(value));
      state_ = ready;
      return {};
    }
  }

  /** @brief Returns the value, running the fallible initializer `f`
   * (returning `result<T>`) if the cell is empty. A failed initializer
   * leaves the cell empty so it can be retried. */
  template <typename F> [[nodiscard]] result<T *> get_or_try_init(F &&f) noexcept(std::is_nothrow_invocable_v<F &>) {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      if (state_ == ready)
        return ptr();
      RELOCO_ASSERT(state_ == empty, "once_cell::get_or_try_init: re-entrant initialization of the same cell");

      state_ = initializing;
      result<T> init_result = f();
      if (!init_result) {
        state_ = empty;
        return reloco::unexpected(init_result.error());
      }
      ::new (static_cast<void *>(ptr())) T(std::move(*init_result));
      state_ = ready;
      return ptr();
    }
  }

  /** @brief Returns the value, running the infallible initializer `f`
   * (returning `T`) if the cell is empty. */
  template <typename F>
  [[nodiscard]] T &get_or_init(F &&f) & noexcept(std::is_nothrow_invocable_v<F &>) RELOCO_LIFETIMEBOUND {
    auto init_result = get_or_try_init(
        [&f]() noexcept(std::is_nothrow_invocable_v<F &>) -> result<T> { return result<T>(std::forward<F>(f)()); });
    RELOCO_ASSERT(init_result.has_value(), "once_cell::get_or_init: unreachable -- wrapped closure never fails");
    RELOCO_UNSAFE("init_result holds a value, checked above") { return **init_result; }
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

  // NOLINTNEXTLINE(reloco-banned-low-level)
  union storage_type {
    constexpr storage_type() noexcept : dummy_('\0') {}
    ~storage_type() noexcept {}

    char dummy_;
    T value_;
  };

  static constexpr std::uint8_t empty = 0;
  static constexpr std::uint8_t initializing = 1;
  static constexpr std::uint8_t ready = 2;

  alignas(effective_alignment_v<T>) storage_type storage_{};
  std::uint8_t state_{empty};
};

/** @brief A `once_cell<T>` moves between threads exactly when its `T` does. */
template <typename T>
struct RELOCO_UNSAFE("it owns its T and nothing else; moved to another thread, only that thread reaches the T")
    is_send<once_cell<T>> : is_send<T> {};

/** @brief Unsynchronized interior mutability: never `Sync`. */
template <typename T> struct is_sync<once_cell<T>> : std::false_type {};

} // namespace reloco
