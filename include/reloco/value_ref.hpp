// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file value_ref.hpp
 * @brief Safe non-null reference wrapper rejecting rvalues and temporaries. */

#include "lifetime.hpp"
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

  // value_ref only asserts; nothing proves the referent outlives it: reading through it is unsafe, as dereferencing
  // a raw pointer is (Rust's *const T). Prefer a plain reference, span, unique_ptr or rc.
  RELOCO_UNSAFE("callers ensure the referent is still alive")
  [[nodiscard]] constexpr T &operator*() const noexcept { return m_ptr.unsafe_deref(); }

  RELOCO_UNSAFE("callers ensure the referent is still alive")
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

} // namespace reloco
