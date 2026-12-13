// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file conversions.hpp
 * @brief Built-in `try_from<To>(from)` / `try_into<To>(from)` conversions between library types.
 *
 * `convert.hpp` holds the mechanism; this header adds the conversions, so code that only needs the mechanism does
 * not pull in every container. Every conversion returns an owning value (copy or move): converting to a view is
 * rejected by `convert.hpp` (see `is_borrowing`). Nothing here uses floating point.
 *
 * | From | To | Failure |
 * |---|---|---|
 * | `span<T>` / `span<const T>` | `array<T, N>` (copies) | `invalid_argument` if the length is not N |
 * | any reloco vector of `T` (rvalue) | `array<T, N>` (moves) | `invalid_argument` if the length is not N |
 * | `array<T, N>` | `vector`, `inline_vector`, `sso_vector` of `T` (copies) | `allocation_failed` / `capacity_exceeded`
 * | | `span<T>` / `span<const T>` | the same vector flavours (copies) | same | | `basic_string_view` | `basic_string`,
 * `basic_inline_string`, `basic_sso_string` (copies) | same | | integer | `non_zero<T>` | `integer_overflow`,
 * `invalid_argument` for 0 | | `non_zero<T>` | integer | `integer_overflow` | | integer | `wrapping<T>`,
 * `saturating<T>`, `checked<T>` | `integer_overflow` if it does not fit `T` | | `optional<T>` | `T` | `container_empty`
 * if empty | | `weak_ptr<T>` / `weak_rc<T>` | `shared_ptr<T>` / `rc<T>` | `pointer_expired` |
 */

#include "array.hpp"
#include "boxed_slice.hpp"
#include "checked.hpp"
#include "convert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "non_zero.hpp"
#include "optional.hpp"
#include "rc.hpp"
#include "saturating.hpp"
#include "shared_ptr.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "wrapping.hpp"

#include <cstddef>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

// Copies or moves @p count elements from @p src into a new array; the caller has already checked the length.
template <typename T, std::size_t N, typename Src> result<array<T, N>> array_from_elements(Src &&src) noexcept {
  array<T, N> out{};
  auto it = src.begin();
  for (std::size_t i = 0; i < N; ++i, ++it) {
    out[i] = std::forward<decltype(*it)>(*it);
  }
  return out;
}

template <typename T, typename V, typename = void> struct has_try_create_from : std::false_type {};
template <typename T, typename V>
struct has_try_create_from<T, V, std::void_t<decltype(V::try_create_from(std::declval<span<const T>>()))>>
    : std::true_type {};

template <typename V, typename = void> struct has_string_view_factory : std::false_type {};
template <typename V>
struct has_string_view_factory<
    V, std::void_t<typename V::view_type, decltype(V::try_create(std::declval<typename V::view_type>()))>>
    : std::true_type {};

} // namespace detail

// ---- span / vector -> array ------------------------------------------------

/** @brief Copies a runtime-length span into `array<T, N>`; fails with `invalid_argument` unless `size() == N`. */
template <typename T, std::size_t N, typename U>
struct try_from_traits<array<T, N>, span<U>,
                       std::enable_if_t<std::is_same_v<std::remove_const_t<U>, T> &&
                                        std::is_default_constructible_v<T> && std::is_copy_assignable_v<T>>> {
  static result<array<T, N>> convert(span<U> &&s) noexcept {
    if (s.size() != N) {
      return reloco::unexpected(error::invalid_argument);
    }
    return detail::array_from_elements<T, N>(s);
  }
};

/** @brief Moves the elements of a vector (any flavour) into `array<T, N>`; `invalid_argument` unless `size() == N`. */
template <typename T, std::size_t N, typename V>
struct try_from_traits<array<T, N>, V,
                       std::enable_if_t<detail::is_vector_of<T, V>::value && std::is_default_constructible_v<T> &&
                                        std::is_move_assignable_v<T>>> {
  static result<array<T, N>> convert(V &&v) noexcept {
    if (v.size() != N) {
      return reloco::unexpected(error::invalid_argument);
    }
    return detail::array_from_elements<T, N>(std::move(v));
  }
};

// ---- array / span -> vector flavours ---------------------------------------

/** @brief Copies an array into any vector flavour of `T` (`vector`, `inline_vector`, `sso_vector`). */
template <typename V, typename T, std::size_t N>
struct try_from_traits<V, array<T, N>,
                       std::enable_if_t<detail::is_vector_of<T, V>::value && detail::has_try_create_from<T, V>::value &&
                                        std::is_copy_constructible_v<T>>> {
  static result<V> convert(array<T, N> &&a) noexcept { return V::try_create_from(span<const T>(a.data_, N)); }
};

/** @brief Copies a span into any vector flavour of `T`. */
template <typename V, typename U>
struct try_from_traits<V, span<U>,
                       std::enable_if_t<detail::is_vector_of<std::remove_const_t<U>, V>::value &&
                                        detail::has_try_create_from<std::remove_const_t<U>, V>::value &&
                                        std::is_copy_constructible_v<std::remove_const_t<U>>>> {
  static result<V> convert(span<U> &&s) noexcept { return V::try_create_from(span<const std::remove_const_t<U>>(s)); }
};

// ---- string_view -> owning strings -----------------------------------------

/** @brief Copies a string view into `basic_string`, `basic_inline_string` or `basic_sso_string`. */
template <typename S, typename C, typename Tr>
struct try_from_traits<S, basic_string_view<C, Tr>,
                       std::enable_if_t<detail::has_string_view_factory<S>::value &&
                                        std::is_same_v<typename S::view_type, basic_string_view<C, Tr>>>> {
  static result<S> convert(basic_string_view<C, Tr> &&sv) noexcept { return S::try_create(sv); }
};

// ---- integers <-> numeric wrappers ----------------------------------------

/** @brief Range-checked integer to `non_zero<T>`; `invalid_argument` for 0, `integer_overflow` if it does not fit. */
template <typename T, typename From>
struct try_from_traits<non_zero<T>, From, std::enable_if_t<detail::is_plain_int_v<From>>> {
  static result<non_zero<T>> convert(From &&from) noexcept {
    auto narrowed = checked_cast<T>(from);
    if (!narrowed) {
      return reloco::unexpected(narrowed.error());
    }
    return non_zero<T>::try_create(*narrowed);
  }
};

/** @brief Range-checked `non_zero<T>` to another integer type. */
template <typename To, typename T>
struct try_from_traits<To, non_zero<T>, std::enable_if_t<detail::is_plain_int_v<To>>> {
  static result<To> convert(non_zero<T> &&from) noexcept { return checked_cast<To>(from.get()); }
};

namespace detail {
template <typename W, typename From> struct wrap_int {
  static result<W> convert(From &&from) noexcept {
    auto narrowed = checked_cast<typename W::value_type>(from);
    if (!narrowed) {
      return reloco::unexpected(narrowed.error());
    }
    return W(*narrowed);
  }
};
} // namespace detail

/** @brief Range-checked integer to `wrapping<T>`. */
template <typename T, typename From>
struct try_from_traits<wrapping<T>, From, std::enable_if_t<detail::is_plain_int_v<From>>>
    : detail::wrap_int<wrapping<T>, From> {};

/** @brief Range-checked integer to `saturating<T>`. */
template <typename T, typename From>
struct try_from_traits<saturating<T>, From, std::enable_if_t<detail::is_plain_int_v<From>>>
    : detail::wrap_int<saturating<T>, From> {};

/** @brief Range-checked integer to `checked<T>`. */
template <typename T, typename From>
struct try_from_traits<checked<T>, From, std::enable_if_t<detail::is_plain_int_v<From>>>
    : detail::wrap_int<checked<T>, From> {};

// ---- optional, weak pointers -----------------------------------------------

/** @brief Unwraps an `optional<T>`; `container_empty` if it holds nothing. */
template <typename T> struct try_from_traits<T, optional<T>, std::enable_if_t<std::is_move_constructible_v<T>>> {
  static result<T> convert(optional<T> &&o) noexcept {
    if (!o.has_value()) {
      return reloco::unexpected(error::container_empty);
    }
    return std::move(*o);
  }
};

/** @brief Upgrades a `weak_ptr<T>`; `pointer_expired` if the object is gone. */
template <typename T> struct try_from_traits<shared_ptr<T>, weak_ptr<T>> {
  static result<shared_ptr<T>> convert(weak_ptr<T> &&w) noexcept { return w.lock(); }
};

/** @brief Upgrades a `weak_rc<T>`; `pointer_expired` if the object is gone. */
template <typename T> struct try_from_traits<rc<T>, weak_rc<T>> {
  static result<rc<T>> convert(weak_rc<T> &&w) noexcept { return w.lock(); }
};

} // namespace reloco
