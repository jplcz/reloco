// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file detail/pointer_like.hpp
 * @brief Detects pointer-like types (raw pointers and classes whose `get()` returns a pointer) for `as_deref`.
 */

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
  static constexpr target *raw(const P &p) noexcept { return p.get(); }
};

template <typename P> inline constexpr bool is_pointer_like_v = pointer_like<P>::value;

} // namespace reloco::detail
