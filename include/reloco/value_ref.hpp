// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file value_ref.hpp
 * @brief Safe non-null reference wrapper rejecting rvalues and temporaries. */

#include "lifetime.hpp"
#include "send_sync.hpp"
#include "value_ptr.hpp"
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco {

/**
 * @brief Type-safe reference wrapper that rejects temporary objects.
 *
 * `value_ref<T>` preserves mutable access, while `value_ref<const T>` is
 * read-only. The referenced object must outlive the wrapper. Use
 * @ref value_ptr when the borrow may be null.
 */
template <typename T> class RELOCO_POINTER value_ref {
public:
  /**
   * @brief Constructs a reference wrapper from a persistent lvalue reference.
   * @param val Stable, non-temporary object.
   */
  template <typename U, typename = std::enable_if_t<std::is_convertible_v<U *, T *>>>
  constexpr explicit value_ref(U &val RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : m_ptr(std::addressof(val)) {}

  /**
   * @brief Rejects rvalue and temporary object bindings.
   */
  template <typename U, std::enable_if_t<!std::is_lvalue_reference_v<U>, int> = 0> constexpr value_ref(U &&) = delete;

  /**
   * @brief The same borrow as read-only, or seen as a base class (Rust's `&mut T` coercing to `&T`): no dereference,
   * so it is safe.
   */
  template <typename U, typename = std::enable_if_t<std::is_convertible_v<U *, T *> && !std::is_same_v<U, T>>>
  constexpr value_ref(value_ref<U> other RELOCO_LIFETIMEBOUND) noexcept : m_ptr(other.pointer()) {}

  [[nodiscard]] constexpr T *get() const noexcept { return m_ptr.get(); }

  // A reference (Rust's `&T`, or `&mut T` for a non-const T): built only from a live lvalue or another value_ref,
  // and borrow-checked as one, so reading through it is safe. value_ptr, built from any raw pointer, stays unsafe.
  [[nodiscard]] constexpr T &operator*() const noexcept {
    RELOCO_UNSAFE("built from a live lvalue, and the borrow checker keeps the referent alive while this is used") {
      return m_ptr.unsafe_deref();
    }
  }

  [[nodiscard]] constexpr T *operator->() const noexcept { return m_ptr.get(); }

  /**
   * @brief Returns the nullable pointer representation of this borrow.
   *
   * Useful when a required typed borrow crosses a type-erased boundary that
   * stores nullable state.
   */
  [[nodiscard]] constexpr value_ptr<T> pointer() const noexcept { return m_ptr; }

private:
  value_ptr<T> m_ptr;
};

template <typename T> value_ref(T &) -> value_ref<T>;

// Send and Sync as the reference it is: Rust's `&T` is Send when T is Sync, its `&mut T` when T is Send, and sharing
// either shares the T.

/** @brief A read-only reference may move to another thread when its referent may be shared between threads. */
template <typename T>
struct RELOCO_UNSAFE("a shared reference: the other thread reaches the T as this one does, and only to read it")
    is_send<value_ref<const T>> : is_sync<T> {};

/** @brief A mutable reference may move to another thread when its referent may. */
template <typename T>
struct RELOCO_UNSAFE("an exclusive reference: the thread it moved to is the only one that reaches the T")
    is_send<value_ref<T>> : is_send<T> {};

/** @brief Sharing a reference shares its referent. */
template <typename T>
struct RELOCO_UNSAFE("through a shared value_ref every thread reaches the T, which is Sync") is_sync<value_ref<T>>
    : is_sync<std::remove_const_t<T>> {};

} // namespace reloco
