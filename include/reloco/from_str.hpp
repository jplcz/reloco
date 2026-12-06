// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file from_str.hpp
 * @brief Rust `FromStr` / `str::parse::<T>()`: one entry point for turning text into a value.
 *
 * Why it exists: `string_view::try_parse<Int>()` handles integers, but generic code (configuration loaders,
 * command-line parsers) needs one spelling that also works for `bool` and for the user's own types. `from_str<T>(text)`
 * is that spelling, and `from_str_traits<T>` is where a type teaches the library how to read itself.
 *
 * ```cpp
 * auto port = reloco::from_str<std::uint16_t>("8080");   // result<uint16_t>
 * auto on = reloco::from_str<bool>("true");
 * auto bad = reloco::from_str<std::uint8_t>("300");      // error::out_of_range
 * ```
 *
 * Built in: every plain integer type (decimal, optional leading `+`, or `-` for signed types) and `bool`
 * (`true`/`false`). Floating point is deliberately absent (the library never uses it). Errors: `invalid_argument`
 * for bad syntax, `out_of_range` when the value does not fit.
 *
 * To add a type, specialize `from_str_traits<T>` with `static result<T> parse(string_view) noexcept`. As with
 * `from`/`try_from`, `T` can never be a non-owning type (`is_borrowing_v`).
 */

#include "convert.hpp"
#include "string_view.hpp"

#include <type_traits>

namespace reloco {

/** @brief Customization point: how to read a `T` from text. */
template <typename T, typename Enable = void> struct from_str_traits;

/** @brief Plain integers (not `bool`): decimal, via `string_view::try_parse`. */
template <typename T> struct from_str_traits<T, std::enable_if_t<detail::is_plain_int_v<T>>> {
  static result<T> parse(string_view text) noexcept { return text.template try_parse<T>(); }
};

/** @brief `bool`: exactly `true` or `false`. */
template <> struct from_str_traits<bool> {
  static result<bool> parse(string_view text) noexcept { return text.try_parse_bool(); }
};

namespace detail {
template <typename T, typename = void> struct has_from_str : std::false_type {};
template <typename T>
struct has_from_str<
    T, std::enable_if_t<std::is_same_v<decltype(from_str_traits<T>::parse(std::declval<string_view>())), result<T>>>>
    : std::true_type {};
template <typename T>
struct is_from_str_parsable : std::conjunction<std::negation<std::bool_constant<is_borrowing_v<T>>>, has_from_str<T>> {
};
} // namespace detail

/** @brief True when `from_str<T>(text)` is available. */
template <typename T> inline constexpr bool from_str_parsable = detail::is_from_str_parsable<T>::value;

/** @brief Rust `text.parse::<T>()`: reads a `T` from the whole of @p text. */
template <typename T, std::enable_if_t<from_str_parsable<T>, int> = 0>
[[nodiscard]] result<T> from_str(string_view text) noexcept {
  return from_str_traits<T>::parse(text);
}

} // namespace reloco
