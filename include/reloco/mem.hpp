// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file mem.hpp
 * @brief Rust `std::mem::take`/`std::mem::replace` equivalents.
 *
 * Both functions move a value out of a live object while leaving that
 * object in a well-defined state, instead of the caller having to
 * hand-roll a `std::move` + reassignment dance. They compose naturally
 * with `reloco::checked_value<T>` (see `checked_value.hpp`): replacing a
 * field with a placeholder before moving it elsewhere is exactly the
 * pattern `checked_value<T>::take()` exists to make safe.
 */

#include "lifetime.hpp"

#include <type_traits>
#include <utility>

namespace reloco {

/**
 * @brief Rust `std::mem::replace` equivalent: overwrites `*slot` with
 * @p new_value, returning the previous value.
 */
template <typename T, typename U = T>
[[nodiscard]] constexpr T replace(T &slot, U &&new_value) noexcept(std::is_nothrow_move_constructible_v<T> &&
                                                                   std::is_nothrow_assignable_v<T &, U &&>) {
  T old = std::move(slot);
  slot = std::forward<U>(new_value);
  return old;
}

/**
 * @brief Rust `std::mem::take` equivalent: overwrites `*slot` with a
 * default-constructed `T`, returning the previous value. Requires `T` to
 * be default-constructible (Rust's `T: Default` bound).
 */
template <typename T>
[[nodiscard]] constexpr T take(T &slot) noexcept(std::is_nothrow_move_constructible_v<T> &&
                                                 std::is_nothrow_default_constructible_v<T>) {
  static_assert(std::is_default_constructible_v<T>, "reloco::take requires a default-constructible T");
  return replace(slot, T());
}

/**
 * @brief Rust's lifetime transmute (`transmute::<&'a T, &'b T>`, or `slice::from_raw_parts` with an unbounded
 * lifetime): the same view, tied to no borrow.
 *
 * For a C contract that keeps memory valid longer than any borrow can say, such as dladdr's names (valid until the
 * object is closed, not only while the loader lock is held). Unsafe: callers ensure that what @p view refers to
 * outlives every use of the result.
 */
template <typename View>
[[nodiscard]] RELOCO_UNSAFE("callers ensure what view refers to outlives every use of the result") RELOCO_UNBOUND_RESULT
    constexpr View unsafe_unbound(View view) noexcept {
  static_assert(std::is_trivially_copyable_v<View>, "reloco::unsafe_unbound takes a view, not an owner");
  return view;
}

} // namespace reloco
