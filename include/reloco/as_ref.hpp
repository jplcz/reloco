// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file as_ref.hpp
 * @brief Rust `AsRef`/`AsMut`: borrow any contiguous container as a `span`, byte view or `string_view`.
 *
 * Why it exists: a function that only reads a sequence should not care whether the caller owns a `vector`, an
 * `inline_vector`, an `array` or a `string`. Taking a `span` is the answer, but writing the call site as
 * `f(span<const int>(v))` is noisy. `as_span(v)` names the borrow once and deduces the element type.
 *
 * ```cpp
 * reloco::vector<int> v = ...;
 * auto ro = reloco::as_span(v);        // span<const int>, read only
 * auto rw = reloco::as_mut_span(v);    // span<int>, may write
 * auto raw = reloco::as_bytes(v);      // span<const std::byte>
 * reloco::string s = ...;
 * auto text = reloco::as_str(s);       // string_view
 * ```
 *
 * Safety: the result borrows from the argument, so these functions take only lvalues (named objects). Passing a
 * temporary, as in `as_span(make_vector())`, is a compile error because the view would dangle at the end of the
 * statement. Arguments are marked lifetimebound so clang also warns when a result outlives its container. There
 * are deliberately no implicit conversions from a container to a view, only these named functions.
 *
 * `as_span` always yields read-only elements (like Rust's `AsRef`); `as_mut_span` needs a non-const container
 * (like `AsMut`).
 */

#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {
template <typename C, typename = void> struct contiguous_element {};
template <typename C>
struct contiguous_element<C, std::void_t<decltype(std::declval<C &>().data()), decltype(std::declval<C &>().size())>> {
  using type = std::remove_pointer_t<decltype(std::declval<C &>().data())>;
};
template <typename C> using contiguous_element_t = typename contiguous_element<C>::type;
} // namespace detail

/** @brief Read-only `span` over the elements of an lvalue container. */
template <typename C, typename E = detail::contiguous_element_t<const std::remove_reference_t<C>>>
[[nodiscard]] constexpr span<E> as_span(const C &container RELOCO_LIFETIMEBOUND) noexcept {
  return span<E>(container);
}
template <typename C> void as_span(const C &&) = delete;

/** @brief Writable `span` over the elements of a non-const lvalue container. */
template <typename C, typename E = detail::contiguous_element_t<C>,
          std::enable_if_t<!std::is_const_v<C> && !std::is_const_v<E>, int> = 0>
[[nodiscard]] constexpr span<E> as_mut_span(C &container RELOCO_LIFETIMEBOUND) noexcept {
  return span<E>(container);
}
template <typename C> void as_mut_span(const C &&) = delete;

/** @brief Read-only raw byte view of the elements of an lvalue container. */
template <typename C, typename E = detail::contiguous_element_t<const C>>
[[nodiscard]] span<const std::byte> as_bytes(const C &container RELOCO_LIFETIMEBOUND) noexcept {
  return span<E>(container).as_bytes();
}
template <typename C> void as_bytes(const C &&) = delete;

/** @brief `string_view` over a contiguous container of `char`. */
template <typename C,
          std::enable_if_t<std::is_same_v<std::remove_cv_t<detail::contiguous_element_t<const C>>, char>, int> = 0>
[[nodiscard]] string_view as_str(const C &container RELOCO_LIFETIMEBOUND) noexcept {
  return string_view(span<const char>(container));
}
template <typename C> void as_str(const C &&) = delete;

} // namespace reloco
