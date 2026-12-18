// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file from_bytes.hpp
 * @brief `is_from_bytes<T>`: every bit pattern of `T`'s size is a value of `T`, as Rust's zerocopy `FromBytes`.
 *
 * Code that makes a `T` out of bytes it did not get from a `T` (a file, a wire, another address space) requires it:
 * a `bool` that is neither true nor false, an enum value no enumerator's bits hold, or a pointer made from bits is
 * undefined behaviour.
 *
 * Built in: the arithmetic types other than `bool`, `std::byte`, scoped enums (their underlying type is fixed, so
 * every value of it is a value of the enum), and arrays of these. Ask through `is_from_bytes_v<T>`, which looks
 * through cv-qualifiers and arrays. A class opts in with RELOCO_FROM_BYTES, as with `#[derive(FromBytes)]`:
 *
 * @code
 * namespace app { struct header { std::uint32_t magic; std::uint16_t version; std::uint16_t flags; }; }
 * RELOCO_FROM_BYTES(app::header); // at global scope, after the class
 * @endcode
 *
 * reloco-tidy checks such a specialization as the derive checks its type (rule C16): every base and field must be
 * from bytes. One it cannot check (a class with a `bool` that some invariant keeps valid elsewhere) is an unsafe impl:
 * mark it RELOCO_UNSAFE("why every bit pattern is a value").
 */

#include "lifetime.hpp"

#include <cstddef>
#include <type_traits>

namespace reloco {

namespace detail {
template <typename T, bool = std::is_enum_v<T>> struct scoped_enum : std::false_type {};
template <typename T>
struct scoped_enum<T, true> : std::bool_constant<!std::is_convertible_v<T, std::underlying_type_t<T>>> {};
} // namespace detail

/** @brief Every bit pattern of `T`'s size is a value of `T`. An unsafe trait: see the file comment. */
template <typename T>
struct RELOCO_UNSAFE("a true specialization promises that every bit pattern of the type's size is one of its values")
    is_from_bytes : std::bool_constant<(std::is_arithmetic_v<T> && !std::is_same_v<T, bool>) ||
                                       std::is_same_v<T, std::byte> || detail::scoped_enum<T>::value> {};

/**
 * @brief Declares the class @p ... from bytes, as `#[derive(FromBytes)]`: a specialization of `is_from_bytes`,
 * written at global scope. reloco-tidy checks it against the class's bases and fields (rule C16). The argument is
 * variadic so a template id with commas (`app::pair<int, int>`) needs no parentheses.
 */
#define RELOCO_FROM_BYTES(...)                                                                                         \
  template <> struct reloco::is_from_bytes<__VA_ARGS__> : std::true_type {}

/** @brief `is_from_bytes` of `T` with its cv-qualifiers and array extents removed: ask through this. */
template <typename T>
inline constexpr bool is_from_bytes_v = is_from_bytes<std::remove_cv_t<std::remove_all_extents_t<T>>>::value;

} // namespace reloco
