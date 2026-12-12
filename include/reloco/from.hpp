// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file from.hpp
 * @brief Rust `From`/`Into`/`Default`: infallible conversions and default values.
 *
 * Why it exists: `try_from` (`convert.hpp`) reports failure, which is the right tool when a conversion can lose
 * information. Many conversions cannot fail at all (an 8-bit integer always fits in 32 bits). Spelling those with
 * `from<To>(x)` / `into<To>(x)` documents "this cannot fail" at the call site, and the compiler enforces it: the
 * call does not compile unless the conversion is lossless.
 *
 * ```cpp
 * std::uint32_t wide = reloco::from<std::uint32_t>(std::uint8_t{200}); // always fits
 * auto w = reloco::into<reloco::wrapping<std::uint16_t>>(std::uint8_t{7});
 * // reloco::from<std::uint8_t>(300);                 // does not compile: use try_from for narrowing
 * ```
 *
 * Built in (more can be added by specializing `from_traits<To, From>` with a static `To convert(From &&)`):
 * - integer to integer when every value of the source fits the target (same signedness and not narrower, or an
 *   unsigned source and a strictly wider signed target);
 * - any other conversion C++ already does implicitly and without throwing, except narrowing ones (to `bool`, or
 *   from a class/enum to an integer);
 * - lossless integer to `wrapping<T>`, `saturating<T>` and `checked<T>`, and back out of them and `non_zero<T>`.
 *
 * Like `try_from`, `from` never produces a non-owning value (`is_borrowing_v`): a conversion that could leave a
 * view pointing at a temporary or a freed container is refused at compile time.
 *
 * `default_value<T>()` is Rust's `Default::default()`. It value-initializes `T`; specialize
 * `default_traits<T>` when a type's sensible default is not the all-zero state.
 */

#include "checked.hpp"
#include "convert.hpp"
#include "non_zero.hpp"
#include "saturating.hpp"
#include "wrapping.hpp"

#include <limits>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

/** @brief True when every value of integer `From` is representable in integer `To`. */
template <typename To, typename From>
inline constexpr bool is_lossless_int_v =
    is_plain_int_v<To> && is_plain_int_v<From> &&
    ((std::is_signed_v<To> == std::is_signed_v<From> && sizeof(To) >= sizeof(From)) ||
     (std::is_unsigned_v<From> && std::is_signed_v<To> && sizeof(To) > sizeof(From)));

} // namespace detail

/**
 * @brief Customization point for infallible conversions. A specialization provides
 * `static To convert(From &&) noexcept`; see the file comment for the built-in ones.
 */
template <typename To, typename From, typename Enable = void> struct from_traits;

/** @brief Lossless integer to integer. */
template <typename To, typename From>
struct from_traits<To, From, std::enable_if_t<detail::is_lossless_int_v<To, From>>> {
  static constexpr To convert(From &&from) noexcept { return static_cast<To>(from); }
};

/** @brief Conversions C++ already performs implicitly without throwing, minus the narrowing ones. */
template <typename To, typename From>
struct from_traits<To, From,
                   std::enable_if_t<!(detail::is_plain_int_v<To> && detail::is_plain_int_v<From>) &&
                                    // Integer targets from a non-integer source (enum, class with `operator int`)
                                    // and `bool` targets from anything but `bool` would narrow silently.
                                    !(detail::is_plain_int_v<To> && !std::is_same_v<From, bool>) &&
                                    !(std::is_same_v<To, bool> && !std::is_same_v<From, bool>) &&
                                    std::is_convertible_v<From, To> && std::is_nothrow_constructible_v<To, From>>> {
  static constexpr To convert(From &&from) noexcept { return To(std::forward<From>(from)); }
};

/** @brief Lossless integer to `wrapping<T>`, `saturating<T>` or `checked<T>`. */
template <typename T, typename From>
struct from_traits<wrapping<T>, From, std::enable_if_t<detail::is_lossless_int_v<T, From>>> {
  static constexpr wrapping<T> convert(From &&from) noexcept { return wrapping<T>(static_cast<T>(from)); }
};
template <typename T, typename From>
struct from_traits<saturating<T>, From, std::enable_if_t<detail::is_lossless_int_v<T, From>>> {
  static constexpr saturating<T> convert(From &&from) noexcept { return saturating<T>(static_cast<T>(from)); }
};
template <typename T, typename From>
struct from_traits<checked<T>, From, std::enable_if_t<detail::is_lossless_int_v<T, From>>> {
  static constexpr checked<T> convert(From &&from) noexcept { return checked<T>(static_cast<T>(from)); }
};

/** @brief Lossless `wrapping<T>`, `saturating<T>`, `checked<T>` or `non_zero<T>` to an integer. */
template <typename To, typename T>
struct from_traits<To, wrapping<T>, std::enable_if_t<detail::is_lossless_int_v<To, T>>> {
  static constexpr To convert(wrapping<T> &&from) noexcept { return static_cast<To>(from.get()); }
};
template <typename To, typename T>
struct from_traits<To, saturating<T>, std::enable_if_t<detail::is_lossless_int_v<To, T>>> {
  static constexpr To convert(saturating<T> &&from) noexcept { return static_cast<To>(from.get()); }
};
template <typename To, typename T>
struct from_traits<To, checked<T>, std::enable_if_t<detail::is_lossless_int_v<To, T>>> {
  static constexpr To convert(checked<T> &&from) noexcept { return static_cast<To>(from.get()); }
};
template <typename To, typename T>
struct from_traits<To, non_zero<T>, std::enable_if_t<detail::is_lossless_int_v<To, T>>> {
  static constexpr To convert(non_zero<T> &&from) noexcept { return static_cast<To>(from.get()); }
};

namespace detail {
template <typename To, typename From, typename = void> struct has_from_traits : std::false_type {};
template <typename To, typename From>
struct has_from_traits<To, From,
                       std::enable_if_t<std::is_same_v<
                           decltype(from_traits<To, decay_t_<From>>::convert(std::declval<decay_t_<From>>())), To>>>
    : std::true_type {};
// Checking `is_borrowing_v` first keeps the traits from being instantiated for (possibly incomplete) view types.
template <typename To, typename From>
struct is_from_convertible
    : std::conjunction<std::negation<std::bool_constant<is_borrowing_v<To>>>, has_from_traits<To, From>> {};
} // namespace detail

/** @brief True when `from<To>(From)` is available. */
template <typename To, typename From>
inline constexpr bool from_convertible = detail::is_from_convertible<To, From>::value;

/**
 * @brief Rust `To::from(x)`: infallible conversion; does not compile unless it is lossless and never yields a view.
 * An lvalue source is copied; to hand over a move-only value, pass `std::move(x)`.
 */
template <typename To, typename From, std::enable_if_t<from_convertible<To, From>, int> = 0>
[[nodiscard]] constexpr To from(From &&x) noexcept {
  // A named copy, not `decay_t_<From>(x)`: MSVC keeps a same-type cast of an lvalue an lvalue, which does not bind
  // to the trait's `From &&`.
  detail::decay_t_<From> value(std::forward<From>(x));
  return from_traits<To, detail::decay_t_<From>>::convert(std::move(value));
}

/** @brief Rust `x.into()`: the same as `from<To>(x)`, spelled with the target first. */
template <typename To, typename From, std::enable_if_t<from_convertible<To, From>, int> = 0>
[[nodiscard]] constexpr To into(From &&x) noexcept {
  return from<To>(std::forward<From>(x));
}

/**
 * @brief Customization point for `default_value`. The primary template value-initializes `T` (zero for
 * arithmetic types, the default constructor for classes). Specialize it with `static T make() noexcept` when a
 * type's default must be something else.
 */
template <typename T, typename Enable = void> struct default_traits {
  static_assert(std::is_nothrow_default_constructible_v<T>,
                "default_value<T>() needs a nothrow default constructor, or a default_traits<T> specialization");
  static constexpr T make() noexcept { return T{}; }
};

/** @brief Rust `Default::default()`: the default value of `T`. */
template <typename T> [[nodiscard]] constexpr T default_value() noexcept { return default_traits<T>::make(); }

} // namespace reloco
