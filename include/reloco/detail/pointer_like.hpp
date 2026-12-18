// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file detail/pointer_like.hpp
 * @brief Detects pointer-like types (raw pointers and classes whose `get()` returns a pointer), and those that own
 * their target, for `as_deref`.
 */

#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::detail {

template <typename P, typename = void> struct pointer_like {
  static constexpr bool value = false;
};

/** @brief Raw object pointers. */
template <typename P>
struct pointer_like<P, std::enable_if_t<std::is_pointer_v<P> && std::is_object_v<std::remove_pointer_t<P>>>> {
  static constexpr bool value = true;
  using target = std::remove_pointer_t<P>;
  static constexpr target *raw(const P &p) noexcept { return p; }
};

/** @brief Smart pointers: anything whose const `get()` returns an object pointer (`unique_ptr`, `value_ptr`, ...). */
template <typename P>
struct pointer_like<
    P, std::enable_if_t<!std::is_pointer_v<P> && std::is_pointer_v<decltype(std::declval<const P &>().get())>>> {
  static constexpr bool value = true;
  using target = std::remove_pointer_t<decltype(std::declval<const P &>().get())>;
  static constexpr target *raw(const P &p RELOCO_LIFETIMEBOUND) noexcept { return p.get(); }
};

template <typename P> inline constexpr bool is_pointer_like_v = pointer_like<P>::value;

/**
 * @brief A pointer-like type that keeps its target alive while it holds it, so a reference to the target may borrow
 * it (Rust's `Deref` of Box, Rc, Arc). reloco's owners say so with a public `reloco_owns_pointee` member type; raw
 * pointers and `value_ptr` prove nothing about the target, and have no `as_deref` (Rust: `Option<*const T>`).
 */
template <typename P, typename = void> struct owns_pointee : std::false_type {};
template <typename P>
struct owns_pointee<P, std::void_t<typename P::reloco_owns_pointee>> : std::bool_constant<pointer_like<P>::value> {};
template <typename T, typename D>
struct owns_pointee<std::unique_ptr<T, D>> : std::true_type {}; // std-interop-ok: std owners own their pointee
template <typename T>
struct owns_pointee<std::shared_ptr<T>> : std::true_type {}; // std-interop-ok: std owners own their pointee
template <typename P> inline constexpr bool owns_pointee_v = owns_pointee<P>::value;

} // namespace reloco::detail
