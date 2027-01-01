// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file wasm_float.hpp
 * @brief For `wasm.hpp`: the instructions of WebAssembly that calculate with floats.
 *
 * They are done by integers (`wasm_soft_float.hpp`). With `RELOCO_ENABLE_FLOAT` the processor does the frequent ones,
 * if the compiler rounds each of them as IEEE 754 says; the results are the same.
 */

#include "../optional.hpp"
#include "../span.hpp"
#include "compat.hpp"
#include "wasm_check.hpp"
#include "wasm_code.hpp"
#include "wasm_soft_float.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

#if defined(RELOCO_ENABLE_FLOAT)
#include <cfloat>
#include <cmath>
#include <cstring>
#endif

namespace reloco::wasm {

/** @brief Why a module was stopped. It did that to itself: nothing outside of its memory was touched. */
enum class trap : std::uint8_t {
  unreachable,      ///< The instruction for "this cannot happen": `abort`, a failed `assert`, a panic.
  memory_bounds,    ///< It used memory that it does not have.
  table_bounds,     ///< The same for a table: in C, a pointer to a function that is none.
  no_function,      ///< Called an empty place of a table: in C, a null pointer to a function.
  other_signature,  ///< Called a function with other parameters than it has.
  division_by_zero, //
  integer_overflow, ///< The lowest number divided by -1, or a float that is too large for an integer.
  not_a_number,     ///< A float that is not a number was made an integer.
  stack_exhausted,  ///< Calls are nested deeper than there are words.
  refused,          ///< A function of the host said so.
};

namespace detail {

#if defined(RELOCO_ENABLE_FLOAT)

template <typename F> using bits_of_float = std::conditional_t<sizeof(F) == 4, std::uint32_t, std::uint64_t>;

/** @brief The float that these bits are. */
template <typename F> [[nodiscard]] inline F to_float(std::uint64_t bits) noexcept {
  const auto b = static_cast<bits_of_float<F>>(bits);
  F f{};
  RELOCO_UNSAFE("both have just as many bytes") { std::memcpy(&f, &b, sizeof(f)); }
  return f;
}
template <typename F> [[nodiscard]] inline std::uint64_t from_float(F f) noexcept {
  bits_of_float<F> b{};
  RELOCO_UNSAFE("both have just as many bytes") { std::memcpy(&b, &f, sizeof(b)); }
  return b;
}

#if !defined(__FAST_MATH__) && defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD == 0
#define RELOCO_WASM_HARDWARE_FLOATS 1

/** @brief `soft_float<F>`, where the processor does what is done often. @p T is the type of the compiler. */
template <typename F, typename T> struct hard_float : soft_float<F> {
  using B = typename F::bits;
  using soft = soft_float<F>;
  /** @brief What is no number is always the same one. */
  [[nodiscard]] static B out(T f) noexcept {
    const auto b = static_cast<B>(from_float(f));
    return soft::is_nan(b) ? soft::no_number : b;
  }
  [[nodiscard]] static B add(B x, B y) noexcept { return out(to_float<T>(x) + to_float<T>(y)); }
  [[nodiscard]] static B subtract(B x, B y) noexcept { return out(to_float<T>(x) - to_float<T>(y)); }
  [[nodiscard]] static B multiply(B x, B y) noexcept { return out(to_float<T>(x) * to_float<T>(y)); }
  [[nodiscard]] static B divide(B x, B y) noexcept { return out(to_float<T>(x) / to_float<T>(y)); }
  [[nodiscard]] static B square_root(B x) noexcept { return out(std::sqrt(to_float<T>(x))); }
  [[nodiscard]] static bool less(B x, B y) noexcept { return to_float<T>(x) < to_float<T>(y); }
  template <typename I> [[nodiscard]] static B from_integer(I v) noexcept { return out(static_cast<T>(v)); }
};
using calculate32 = hard_float<binary32, float>;
using calculate64 = hard_float<binary64, double>;
#endif

#endif

#if !defined(RELOCO_WASM_HARDWARE_FLOATS)
using calculate32 = soft_float<binary32>;
using calculate64 = soft_float<binary64>;
#endif
#undef RELOCO_WASM_HARDWARE_FLOATS

/** @brief Comparisons: equal, not equal, less, greater, and the last two or equal. */
template <typename C>
[[nodiscard]] inline bool compare_floats(unsigned which, std::uint64_t x, std::uint64_t y) noexcept {
  const auto a = static_cast<typename C::bits>(x);
  const auto b = static_cast<typename C::bits>(y);
  switch (which) {
  case 0:
    return C::equal(a, b);
  case 1:
    return !C::equal(a, b);
  case 2:
    return C::less(a, b);
  case 3:
    return C::less(b, a);
  case 4:
    return C::less(a, b) || C::equal(a, b);
  default:
    return C::less(b, a) || C::equal(a, b);
  }
}
/** @brief From `ceil` to `max`, as they follow each other for both sizes. @p y is not used by those with one value. */
template <typename C>
[[nodiscard]] inline std::uint64_t calculate_floats(unsigned which, std::uint64_t x, std::uint64_t y) noexcept {
  using direction = typename C::direction;
  const auto a = static_cast<typename C::bits>(x);
  const auto b = static_cast<typename C::bits>(y);
  switch (which) {
  case 2:
    return C::whole(a, direction::up);
  case 3:
    return C::whole(a, direction::down);
  case 4:
    return C::whole(a, direction::to_zero);
  case 5:
    return C::whole(a, direction::nearest);
  case 6:
    return C::square_root(a);
  case 7:
    return C::add(a, b);
  case 8:
    return C::subtract(a, b);
  case 9:
    return C::multiply(a, b);
  case 10:
    return C::divide(a, b);
  case 11:
    return C::smaller(a, b);
  default:
    return C::larger(a, b);
  }
}
/** @brief Makes a float an integer, if it has one. */
template <typename I, typename C> [[nodiscard]] inline optional<trap> truncate(std::uint64_t &v) noexcept {
  const auto i = C::template to_integer<I>(static_cast<typename C::bits>(v));
  using state = typename C::integer::state;
  if (i.is != state::good) {
    return i.is == state::not_a_number ? trap::not_a_number : trap::integer_overflow;
  }
  v = i.value;
  return nullopt;
}
/** @brief The same, but what does not fit becomes the nearest integer, and what is no number 0. */
template <typename I, typename C> inline void truncate_near(std::uint64_t &v) noexcept {
  const auto i = C::template to_integer<I>(static_cast<typename C::bits>(v));
  using state = typename C::integer::state;
  const I edge = i.is == state::too_large   ? std::numeric_limits<I>::max()
                 : i.is == state::too_small ? std::numeric_limits<I>::min()
                                            : I{0};
  v = i.is == state::good ? i.value : std::uint64_t{static_cast<std::make_unsigned_t<I>>(edge)};
}

/** @brief Does the instruction @p op, for which `types_of` says `calculates`, with the values below @p top. */
[[nodiscard]] RELOCO_NOINLINE inline optional<trap> float_instruction(unsigned op, span<std::uint64_t> stack,
                                                                      std::size_t &top) noexcept {
  if (op <= 0xA6) {
    const bool two = op <= 0x66 || (op >= 0x92 && op < 0x99) || op >= 0xA0;
    top -= two ? 1U : 0U;
    std::uint64_t &a = stack[top - 1U];
    const std::uint64_t b = two ? stack[top] : 0;
    if (op <= 0x60) {
      a = compare_floats<calculate32>(op - 0x5BU, a, b) ? 1U : 0U;
    } else if (op <= 0x66) {
      a = compare_floats<calculate64>(op - 0x61U, a, b) ? 1U : 0U;
    } else if (op < 0x99) {
      a = calculate_floats<calculate32>(op - 0x8BU, a, b);
    } else {
      a = calculate_floats<calculate64>(op - 0x99U, a, b);
    }
    return nullopt;
  }
  std::uint64_t &v = stack[top - 1U];
  const auto low = static_cast<std::uint32_t>(v);
  switch (op) {
  case 0xA8:
    return truncate<std::int32_t, calculate32>(v);
  case 0xA9:
    return truncate<std::uint32_t, calculate32>(v);
  case 0xAA:
    return truncate<std::int32_t, calculate64>(v);
  case 0xAB:
    return truncate<std::uint32_t, calculate64>(v);
  case 0xAE:
    return truncate<std::int64_t, calculate32>(v);
  case 0xAF:
    return truncate<std::uint64_t, calculate32>(v);
  case 0xB0:
    return truncate<std::int64_t, calculate64>(v);
  case 0xB1:
    return truncate<std::uint64_t, calculate64>(v);
  case 0xB2:
    v = calculate32::from_integer(static_cast<std::int32_t>(low));
    break;
  case 0xB3:
    v = calculate32::from_integer(low);
    break;
  case 0xB4:
    v = calculate32::from_integer(static_cast<std::int64_t>(v));
    break;
  case 0xB5:
    v = calculate32::from_integer(v);
    break;
  case 0xB6:
    v = calculate64::convert<binary32>(v);
    break;
  case 0xB7:
    v = calculate64::from_integer(static_cast<std::int32_t>(low));
    break;
  case 0xB8:
    v = calculate64::from_integer(low);
    break;
  case 0xB9:
    v = calculate64::from_integer(static_cast<std::int64_t>(v));
    break;
  case 0xBA:
    v = calculate64::from_integer(v);
    break;
  default: // 0xBB
    v = calculate32::convert<binary64>(low);
    break;
  }
  return nullopt;
}
/** @brief Those that never stop a module. */
inline void truncate_near_instruction(std::uint32_t op, std::uint64_t &v) noexcept {
  switch (op) {
  case 0:
    return truncate_near<std::int32_t, calculate32>(v);
  case 1:
    return truncate_near<std::uint32_t, calculate32>(v);
  case 2:
    return truncate_near<std::int32_t, calculate64>(v);
  case 3:
    return truncate_near<std::uint32_t, calculate64>(v);
  case 4:
    return truncate_near<std::int64_t, calculate32>(v);
  case 5:
    return truncate_near<std::uint64_t, calculate32>(v);
  case 6:
    return truncate_near<std::int64_t, calculate64>(v);
  default:
    return truncate_near<std::uint64_t, calculate64>(v);
  }
}

} // namespace detail
} // namespace reloco::wasm
