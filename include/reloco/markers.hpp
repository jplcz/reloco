// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file markers.hpp
 * @brief `manually_drop<T>` and `phantom_data<T>`, matching Rust's
 * `std::mem::ManuallyDrop<T>` and `std::marker::PhantomData<T>`.
 *
 * `manually_drop<T>` holds a live `T` but never runs its destructor on its
 * own, so ownership can be handed to hardware, another core or a C API
 * without the compiler cleaning up behind your back. `phantom_data<T>` is a
 * zero-size member that makes a type "mention" `T` (for typed handles such as
 * `handle<Tag>`) without storing one.
 */

#include "detail/assert.hpp"
#include "lifetime.hpp"

#include <new>
#include <type_traits>
#include <utility>

namespace reloco {

/**
 * @brief Owns a `T` whose destructor is never run automatically.
 *
 * The value is constructed with the wrapper and is always accessible. Leaving
 * scope does nothing to it: call `drop()` exactly once to destroy it, or
 * `into_inner()` to take it back as a normal owned value. Forgetting both
 * leaks the value on purpose (Rust's `mem::forget`). Calling `drop()` twice,
 * or touching the value after `drop()`, is a bug, exactly as in Rust.
 */
template <typename T> class RELOCO_OWNER manually_drop {
public:
  template <typename... Args, typename = std::enable_if_t<std::is_constructible_v<T, Args &&...>>>
  explicit manually_drop(Args &&...args) noexcept(std::is_nothrow_constructible_v<T, Args &&...>) {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      ::new (static_cast<void *>(&slot_.value)) T(std::forward<Args>(args)...);
    }
  }

  manually_drop(const manually_drop &other) noexcept(std::is_nothrow_copy_constructible_v<T>) {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      static_assert(std::is_copy_constructible_v<T>, "manually_drop<T> copy requires a copyable T");
      ::new (static_cast<void *>(&slot_.value)) T(other.get());
    }
  }

  manually_drop(manually_drop &&other) noexcept(std::is_nothrow_move_constructible_v<T>) {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      ::new (static_cast<void *>(&slot_.value)) T(std::move(other.get()));
    }
  }

  manually_drop &operator=(const manually_drop &other) noexcept(std::is_nothrow_copy_assignable_v<T>) {
    get() = other.get();
    return *this;
  }

  manually_drop &operator=(manually_drop &&other) noexcept(std::is_nothrow_move_assignable_v<T>) {
    get() = std::move(other.get());
    return *this;
  }

  // Intentionally empty: the whole point of this type.
  ~manually_drop() noexcept = default;

  [[nodiscard]] T &get() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("every constructor constructs the value, and only the unsafe drop() ends it") { return slot_.value; }
  }
  [[nodiscard]] const T &get() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("every constructor constructs the value, and only the unsafe drop() ends it") { return slot_.value; }
  }
  T &get() && = delete;
  const T &get() const && = delete;

  [[nodiscard]] T &operator*() & noexcept RELOCO_LIFETIMEBOUND { return get(); }
  [[nodiscard]] const T &operator*() const & noexcept RELOCO_LIFETIMEBOUND { return get(); }
  T &operator*() && = delete;
  const T &operator*() const && = delete;

  [[nodiscard]] T *operator->() & noexcept RELOCO_LIFETIMEBOUND { return &get(); }
  [[nodiscard]] const T *operator->() const & noexcept RELOCO_LIFETIMEBOUND { return &get(); }
  T *operator->() && = delete;
  const T *operator->() const && = delete;

  /** @brief Runs `T`'s destructor now. Must be called at most once; the value must not be used afterwards. */
  RELOCO_UNSAFE("callers ensure the value is alive, and is neither used nor dropped again afterwards")
  void drop() & noexcept { get().~T(); }

  /** @brief Moves the value out and returns it as an ordinary owned value (which will be destroyed normally). */
  [[nodiscard]] T into_inner() && noexcept(std::is_nothrow_move_constructible_v<T>) {
    T out(std::move(get()));
    get().~T();
    return out;
  }

private:
  // A union member is never destroyed implicitly, which is exactly the behaviour wanted here.
  // NOLINTNEXTLINE(reloco-banned-low-level): not punning; the union only suppresses the implicit destructor
  union slot {
    slot() noexcept {}
    ~slot() noexcept {}
    T value;
  } slot_;
};

/**
 * @brief Zero-size marker that makes a type depend on `T` without storing one.
 *
 * Typical use is a typed handle: `struct handle { int id; phantom_data<Tag> tag; };`
 * makes `handle<A>` and `handle<B>` different types that cost nothing extra.
 * All instances compare equal.
 */
template <typename T> struct phantom_data {
  constexpr phantom_data() noexcept = default;

  [[nodiscard]] friend constexpr bool operator==(phantom_data, phantom_data) noexcept { return true; }
  [[nodiscard]] friend constexpr bool operator!=(phantom_data, phantom_data) noexcept { return false; }
};

} // namespace reloco
