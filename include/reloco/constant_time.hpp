// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file constant_time.hpp
 * @brief Comparing and selecting without telling an observer how it went, after Rust's `subtle`.
 *
 * `memcmp` stops at the first difference, so the time it takes tells an attacker how much of a guessed tag was right.
 * An `if` on a secret, or an array index made from one, leaks the same way through branch prediction and the caches.
 * These functions run the same instructions on the same addresses whatever the secret values are. Sizes are public.
 *
 * Answers are a `ct_bool`, which combines with `&`, `|`, `^` and `!` and cannot be branched on. `declassify()` makes a
 * `bool` of it, once the answer itself may be known (the tag was right or it was not):
 *
 * @code
 * if (!reloco::ct_eq(tag, expected).declassify()) return reloco::unexpected(error::security_violation);
 * @endcode
 *
 * The values pass through an empty `asm` that hides them from the optimizer, which could otherwise turn the arithmetic
 * back into a branch; compilers without GNU `asm` get a `volatile` copy. C++ promises nothing about timing, so check
 * the code of anything critical on the target it ships on.
 */

#include "detail/assert.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

namespace detail {

/** @brief @p value, in a way that keeps the optimizer from knowing anything about it. */
[[nodiscard]] inline std::uint64_t ct_hide(std::uint64_t value) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  RELOCO_UNSAFE("an empty instruction that claims to change value, and touches nothing else") {
    __asm__("" : "+r"(value));
  }
  return value;
#else
  const volatile std::uint64_t hidden = value;
  return hidden;
#endif
}

template <typename T>
inline constexpr bool is_ct_integer_v =
    std::is_unsigned_v<T> && !std::is_same_v<T, bool> && sizeof(T) <= sizeof(std::uint64_t);

} // namespace detail

/** @brief A yes or no that code cannot branch on by accident. */
class [[nodiscard]] ct_bool {
public:
  /** @brief From a `bool`, whose making may already have leaked it. */
  explicit ct_bool(bool value) noexcept : bit_(detail::ct_hide(static_cast<std::uint64_t>(value))) {}

  /** @brief The answer as a `bool`: from here on it is not a secret. */
  [[nodiscard]] bool declassify() const noexcept { return bit_ != 0; }

  /** @brief All ones for yes, zero for no. */
  [[nodiscard]] std::uint64_t mask() const noexcept { return detail::ct_hide(std::uint64_t{0} - bit_); }

  friend ct_bool operator&(ct_bool a, ct_bool b) noexcept { return from_bit(a.bit_ & b.bit_); }
  friend ct_bool operator|(ct_bool a, ct_bool b) noexcept { return from_bit(a.bit_ | b.bit_); }
  friend ct_bool operator^(ct_bool a, ct_bool b) noexcept { return from_bit(a.bit_ ^ b.bit_); }
  friend ct_bool operator!(ct_bool a) noexcept { return from_bit(a.bit_ ^ 1U); }

  /** @brief Yes if @p value is zero. */
  static ct_bool is_zero(std::uint64_t value) noexcept {
    const std::uint64_t v = detail::ct_hide(value);
    return from_bit(((v | (std::uint64_t{0} - v)) >> 63U) ^ 1U); // v or -v has the top bit set, unless v is 0
  }
  /** @brief Yes if `a < b`. */
  static ct_bool is_less(std::uint64_t a, std::uint64_t b) noexcept {
    const std::uint64_t x = detail::ct_hide(a);
    const std::uint64_t y = detail::ct_hide(b);
    return from_bit(((~x & y) | ((~x | y) & (x - y))) >> 63U); // the borrow out of x - y
  }

private:
  static ct_bool from_bit(std::uint64_t bit) noexcept {
    ct_bool made(false);
    made.bit_ = detail::ct_hide(bit);
    return made;
  }

  std::uint64_t bit_; // 0 or 1
};

/** @brief Whether two unsigned integers are equal. */
template <typename T, std::enable_if_t<detail::is_ct_integer_v<T>, int> = 0> ct_bool ct_eq(T a, T b) noexcept {
  return ct_bool::is_zero(static_cast<std::uint64_t>(a) ^ static_cast<std::uint64_t>(b));
}
/** @brief Whether `a < b`, for unsigned integers. */
template <typename T, std::enable_if_t<detail::is_ct_integer_v<T>, int> = 0> ct_bool ct_less(T a, T b) noexcept {
  return ct_bool::is_less(a, b);
}

/** @brief Whether two byte strings are equal. The time depends on their sizes only; different sizes are not equal. */
inline ct_bool ct_eq(span<const std::byte> a, span<const std::byte> b) noexcept {
  if (a.size() != b.size()) {
    return ct_bool(false);
  }
  std::uint64_t difference = 0;
  auto other = b.begin();
  for (const std::byte x : a) {
    difference = detail::ct_hide(difference | std::to_integer<std::uint64_t>(x ^ *other));
    ++other;
  }
  return ct_bool::is_zero(difference);
}

/** @brief @p yes or @p no, without showing which. */
template <typename T, std::enable_if_t<detail::is_ct_integer_v<T>, int> = 0>
[[nodiscard]] T ct_select(ct_bool choice, T yes, T no) noexcept {
  const std::uint64_t mask = choice.mask();
  return static_cast<T>((static_cast<std::uint64_t>(yes) & mask) | (static_cast<std::uint64_t>(no) & ~mask));
}

/** @brief Copies @p from over @p to if @p choice; writes every byte of @p to either way. The sizes must be equal. */
inline void ct_assign(ct_bool choice, span<std::byte> to, span<const std::byte> from) noexcept {
  RELOCO_ASSERT(to.size() == from.size(), "ct_assign: sizes differ");
  const std::uint64_t mask = choice.mask();
  auto source = from.begin();
  for (std::byte &b : to) {
    const std::uint64_t old = std::to_integer<std::uint64_t>(b);
    b = static_cast<std::byte>(old ^ ((old ^ std::to_integer<std::uint64_t>(*source)) & mask));
    ++source;
  }
}

/** @brief `table[index]` without showing which element was read: it reads them all. 0 if @p index is past the end. */
template <typename T, std::enable_if_t<detail::is_ct_integer_v<T>, int> = 0>
[[nodiscard]] T ct_lookup(span<const T> table, std::size_t index) noexcept {
  std::uint64_t found = 0;
  std::uint64_t at = 0;
  for (const T value : table) {
    found |= static_cast<std::uint64_t>(value) & ct_eq(at, static_cast<std::uint64_t>(index)).mask();
    ++at;
  }
  return static_cast<T>(found);
}

} // namespace reloco
