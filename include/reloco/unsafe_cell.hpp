// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file unsafe_cell.hpp
 * @brief `unsafe_cell<T>`: the primitive of interior mutability (Rust's `UnsafeCell<T>`).
 *
 * C++ changes state through shared (`const`) access with `mutable`, which no check can follow. reloco follows Rust
 * instead: a value changed through shared access lives in an `unsafe_cell<T>`, and the code that reaches it through
 * a `const` reference (`get()`) is unsafe, giving the reason no other access overlaps. Safe wrappers are built on
 * it: `cell<T>` (moves the value in and out), `ref_cell<T>` (counts borrows), `guarded_mutex<T>` and `rw_lock<T>`
 * (lock around it). Exclusive access (`get_mut()` on a non-const cell, `into_inner()`) is safe, as in Rust.
 *
 * reloco-tidy reports a `mutable` field that is not marked `RELOCO_UNSAFE("why")`, except one of a synchronization
 * primitive of the standard or C library (an atomic, a mutex, a condition variable), whose operations synchronize
 * themselves. `unsafe_cell` is never `Sync`: a class that shares one between threads declares its own `is_sync`, as
 * `unsafe impl Sync` in Rust.
 */

#include "detail/compat.hpp"
#include "lifetime.hpp"
#include "relocatable.hpp"
#include "send_sync.hpp"
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class RELOCO_OWNER unsafe_cell : private detail::requires_explicit_send_sync {
public:
  constexpr unsafe_cell() noexcept(std::is_nothrow_default_constructible_v<T>) : value_() {}
  constexpr explicit unsafe_cell(T value) noexcept(std::is_nothrow_move_constructible_v<T>)
      : value_(std::move(value)) {}
  template <typename... Args>
  constexpr explicit unsafe_cell(std::in_place_t, Args &&...args) noexcept(
      std::is_nothrow_constructible_v<T, Args...>)
      : value_(std::forward<Args>(args)...) {}

  // A copy reads the value through shared access, which may overlap a change: the owner copies through get().
  unsafe_cell(const unsafe_cell &) = delete;
  unsafe_cell &operator=(const unsafe_cell &) = delete;
  constexpr unsafe_cell(unsafe_cell &&other) noexcept(std::is_nothrow_move_constructible_v<T>)
      : value_(std::move(other.value_)) {}
  constexpr unsafe_cell &operator=(unsafe_cell &&other) noexcept(std::is_nothrow_move_assignable_v<T>) {
    value_ = std::move(other.value_);
    return *this;
  }
  ~unsafe_cell() = default;

  /**
   * @brief The value, through shared access (Rust's `UnsafeCell::get`, dereferenced). The caller ensures that
   * while the reference is used no other access to the value overlaps it, unless both only read: a lock it holds,
   * a single thread with no other reference live, or a borrow count.
   */
  [[nodiscard]] RELOCO_UNSAFE("callers ensure no access to the value overlaps the reference, unless both read")
  constexpr T &get() const & noexcept RELOCO_LIFETIMEBOUND {
    return value_;
  }

  /** @brief The value, through exclusive access to the cell: nothing else can reach it (Rust's `get_mut`). */
  [[nodiscard]] constexpr T &get_mut() & noexcept RELOCO_LIFETIMEBOUND { return value_; }

  /**
   * @brief Views a value as an `unsafe_cell` (Rust's `UnsafeCell::from_mut`): shared access to the view may then
   * change it, under the rules of `get()`. @p value is lent exclusively for as long as the view lives.
   */
  [[nodiscard]] static unsafe_cell &from_mut(T &value RELOCO_LIFETIMEBOUND) noexcept {
    static_assert(sizeof(unsafe_cell) == sizeof(T) && alignof(unsafe_cell) == alignof(T) &&
                      std::is_standard_layout_v<unsafe_cell>,
                  "unsafe_cell<T> must be laid out as exactly one T");
    RELOCO_UNSAFE("unsafe_cell<T> is a standard-layout wrapper of exactly one T (checked above), so the value is "
                  "viewed in place, under the exclusive borrow of it") {
      return *reinterpret_cast<unsafe_cell *>(std::addressof(value));
    }
  }

  /** @brief Takes the value out of the cell, which no one else can reach (Rust's `into_inner`). */
  [[nodiscard]] constexpr T into_inner() && noexcept(std::is_nothrow_move_constructible_v<T>) {
    return std::move(value_);
  }

private:
  RELOCO_UNSAFE("the primitive of interior mutability: every access through shared access is in unsafe get()")
  mutable T value_;
};

template <typename T>
struct RELOCO_UNSAFE("it holds its T and nothing else, so it moves exactly as its T does")
    is_trivially_relocatable<unsafe_cell<T>> : is_trivially_relocatable<T> {};

template <typename T>
struct RELOCO_UNSAFE("it owns its T and nothing else; moved to another thread, only that thread reaches the T")
    is_send<unsafe_cell<T>> : is_send<T> {};

/** @brief Shared access may change the value without synchronization: never `Sync` (Rust's `!Sync`). */
template <typename T> struct is_sync<unsafe_cell<T>> : std::false_type {};

} // namespace reloco
