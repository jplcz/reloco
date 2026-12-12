// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file convert.hpp
 * @brief Rust-style fallible conversions: `try_from<To>(from)` and
 * `try_into<To>(from)`, matching `std::convert::TryFrom`/`TryInto`.
 *
 * Why: every reloco type used to spell "convert this, and tell me if it does
 * not fit" differently (`checked_cast`, `boxed_slice::try_from_vector`, ...).
 * Generic code could not ask for a conversion without knowing the spelling.
 * `try_from` is the single entry point; it never truncates or wraps
 * silently and never throws -- it returns `result<To>`.
 *
 * Built-in conversions:
 * - integer to integer: range-checked (`error::integer_overflow` when the
 *   value does not fit `To`), see `checked_cast` in `int_ops.hpp`;
 * - anything else that is implicitly and nothrow convertible
 *   (`From` -> `To`): always succeeds.
 *
 * Owning results only: a conversion whose target is a non-owning type (a view, pointer or reference) is rejected at
 * compile time (see `is_borrowing`), because the conversion works on a temporary copy of the source and could not
 * keep the borrowed storage alive. Further conversions between library types live in `conversions.hpp`.
 *
 * Customization: specialize `try_from_traits<To, From>` with a static
 * `result<To> convert(From &&) noexcept`; `From` is the decayed source type.
 */

#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief Customization point; the primary template is empty (no conversion). The 3rd parameter is for SFINAE. */
template <typename To, typename From, typename = void> struct try_from_traits {};

// Forward declarations so `is_borrowing` can name the non-owning types without including their headers.
template <typename T> class span;
template <typename CharT, typename TraitsT> class basic_string_view;
template <typename T> class value_ptr;
template <typename T> class value_ref;
template <typename T> class collection_view;
template <typename T> class mutable_collection_view;
template <typename Signature> class function_ref;
class waker;
class context;

/**
 * @brief True for types that only borrow storage owned elsewhere (views, non-owning pointers and references).
 * `try_from<To>` refuses such a `To`. Specialize it for your own view types.
 */
template <typename T> struct is_borrowing : std::bool_constant<std::is_pointer_v<T> || std::is_reference_v<T>> {};
template <typename T> struct is_borrowing<span<T>> : std::true_type {};
template <typename C, typename Tr> struct is_borrowing<basic_string_view<C, Tr>> : std::true_type {};
template <typename T> struct is_borrowing<value_ptr<T>> : std::true_type {};
template <typename T> struct is_borrowing<value_ref<T>> : std::true_type {};
template <typename T> struct is_borrowing<collection_view<T>> : std::true_type {};
template <typename T> struct is_borrowing<mutable_collection_view<T>> : std::true_type {};
template <typename Sig> struct is_borrowing<function_ref<Sig>> : std::true_type {};
template <> struct is_borrowing<waker> : std::true_type {};
template <> struct is_borrowing<context> : std::true_type {};
template <typename T> inline constexpr bool is_borrowing_v = is_borrowing<T>::value;

namespace detail {
template <typename T> inline constexpr bool is_plain_int_v = std::is_integral_v<T> && !std::is_same_v<T, bool>;
template <typename T> using decay_t_ = std::remove_cv_t<std::remove_reference_t<T>>;
} // namespace detail

/** @brief Checked integer to integer conversion. */
template <typename To, typename From>
struct try_from_traits<To, From, std::enable_if_t<detail::is_plain_int_v<To> && detail::is_plain_int_v<From>>> {
  static constexpr result<To> convert(From &&from) noexcept { return checked_cast<To>(from); }
};

/** @brief Conversions that are implicit and infallible in C++ always succeed. */
template <typename To, typename From>
struct try_from_traits<To, From,
                       std::enable_if_t<!(detail::is_plain_int_v<To> && detail::is_plain_int_v<From>) &&
                                        // A non-integer source (enum, class with `operator int`) converting to an
                                        // integer could truncate silently, so it needs an explicit trait.
                                        !(detail::is_plain_int_v<To> && !std::is_same_v<From, bool>) &&
                                        std::is_convertible_v<From, To> && std::is_nothrow_constructible_v<To, From>>> {
  static constexpr result<To> convert(From &&from) noexcept { return To(std::forward<From>(from)); }
};

namespace detail {
template <typename To, typename From, typename = void> struct is_try_convertible : std::false_type {};
template <typename To, typename From>
struct is_try_convertible<
    To, From,
    std::enable_if_t<!is_borrowing_v<To> && std::is_same_v<decltype(try_from_traits<To, decay_t_<From>>::convert(
                                                               std::declval<decay_t_<From>>())),
                                                           result<To>>>> : std::true_type {};
} // namespace detail

/** @brief True when `try_from<To>(From)` is available. */
template <typename To, typename From>
inline constexpr bool try_convertible = detail::is_try_convertible<To, From>::value;

/** @brief Rust `To::try_from(from)`: fallible conversion that reports failure instead of truncating. */
template <typename To, typename From, std::enable_if_t<try_convertible<To, From>, int> = 0>
[[nodiscard]] constexpr result<To> try_from(From &&from) noexcept {
  // A named copy, not `decay_t_<From>(from)`: MSVC keeps a same-type cast of an lvalue an lvalue, which does not bind
  // to the trait's `From &&`.
  detail::decay_t_<From> value(std::forward<From>(from));
  return try_from_traits<To, detail::decay_t_<From>>::convert(std::move(value));
}

/** @brief Rust `from.try_into()`: same as `try_from<To>(from)`, spelled with the target first for call-site clarity. */
template <typename To, typename From, std::enable_if_t<try_convertible<To, From>, int> = 0>
[[nodiscard]] constexpr result<To> try_into(From &&from) noexcept {
  return try_from<To>(std::forward<From>(from));
}

} // namespace reloco
