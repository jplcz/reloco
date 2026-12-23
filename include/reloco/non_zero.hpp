// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file non_zero.hpp
 * @brief Rust `NonZeroU8`/`NonZeroI32`/... equivalent: an integral value
 * statically known to never be `0`.
 *
 * A `non_zero<T>` carries the same invariant Rust's `NonZero*` family
 * encodes in its type: once constructed, its wrapped value is never `0`.
 * That invariant is checked once, at construction (`try_create`), rather
 * than re-checked on every use, so it also documents "this parameter is
 * never zero" directly in a function signature -- exactly Rust's
 * motivation for the type.
 */

#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"

#include <cstdint>
#include <limits>

#include <type_traits>

namespace reloco {

/**
 * @brief An integral value of type @c T that is statically known to never
 * be `0`.
 *
 * Only constructible through `try_create()` (fails with
 * `error::invalid_argument` for a `0` argument) or `unsafe_create()` (a
 * debug-only-checked escape hatch for a caller that has already proven the
 * value is non-zero), matching reloco's checked/fallible/unsafe tri-tier
 * convention. `get()` and the implicit conversion to `T` are always sound,
 * since a `non_zero<T>` can never hold `0` once constructed.
 */
template <typename T> class non_zero {
  static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>,
                "non_zero<T> requires an integral T, excluding bool");

public:
  using value_type = T;

  /**
   * @brief Attempts to wrap @p value. Fails with `error::invalid_argument`
   * if @p value is `0`.
   */
  [[nodiscard]] static constexpr result<non_zero> try_create(T value) noexcept {
    if (value == T(0))
      return reloco::unexpected(error::invalid_argument);
    return non_zero(value);
  }

  /**
   * @brief Wraps @p value with only a debug-only non-zero check --
   * sound exactly when the caller has already proven @p value is not `0`.
   */
  [[nodiscard]] static constexpr non_zero unsafe_create(T value) noexcept {
    RELOCO_DEBUG_ASSERT(value != T(0), "non_zero<T>: value must not be zero");
    return non_zero(value);
  }

  /**
   * @brief Returns the wrapped value.
   */
  [[nodiscard]] constexpr T get() const noexcept { return value_; }

  /**
   * @brief Implicitly converts to the wrapped value, so a `non_zero<T>`
   * can be used anywhere a `T` is expected (e.g. arithmetic, comparisons).
   */
  // Implicit by design: part of the documented value-like API.
  [[nodiscard]] constexpr operator T() const noexcept { return value_; }

  [[nodiscard]] constexpr bool operator==(const non_zero &other) const noexcept { return value_ == other.value_; }
  [[nodiscard]] constexpr bool operator!=(const non_zero &other) const noexcept { return value_ != other.value_; }
  [[nodiscard]] constexpr bool operator<(const non_zero &other) const noexcept { return value_ < other.value_; }
  [[nodiscard]] constexpr bool operator>(const non_zero &other) const noexcept { return value_ > other.value_; }
  [[nodiscard]] constexpr bool operator<=(const non_zero &other) const noexcept { return value_ <= other.value_; }
  [[nodiscard]] constexpr bool operator>=(const non_zero &other) const noexcept { return value_ >= other.value_; }

  // ---- Rust's NonZero arithmetic (no compiler builtins: plain checks) ----

  /** @brief The least and greatest values (Rust's `NonZero::MIN`/`MAX`). */
  [[nodiscard]] static constexpr non_zero min_value() noexcept {
    return non_zero(std::is_signed_v<T> ? (std::numeric_limits<T>::min)() : T(1));
  }
  [[nodiscard]] static constexpr non_zero max_value() noexcept { return non_zero((std::numeric_limits<T>::max)()); }

  /** @brief Rust `checked_add` (unsigned): `get() + other`, or `nullopt` on overflow. Never zero. */
  [[nodiscard]] constexpr optional<non_zero> checked_add(T other) const noexcept {
    static_assert(std::is_unsigned_v<T>, "checked_add is for unsigned non_zero (as Rust's NonZeroU*)");
    const T sum = static_cast<T>(value_ + other);
    if (sum < value_)
      return nullopt;
    return non_zero(sum);
  }

  /** @brief Rust `saturating_add` (unsigned): `get() + other`, or `max_value()` on overflow. */
  [[nodiscard]] constexpr non_zero saturating_add(T other) const noexcept {
    const optional<non_zero> sum = checked_add(other);
    return sum ? *sum : max_value();
  }

  /** @brief Rust `checked_mul`: the product, or `nullopt` on overflow. */
  [[nodiscard]] constexpr optional<non_zero> checked_mul(non_zero other) const noexcept {
    const optional<T> product = mul_checked(value_, other.value_);
    if (!product)
      return nullopt;
    return non_zero(*product);
  }

  /** @brief Rust `saturating_mul`: the product, clamped to the type's range. */
  [[nodiscard]] constexpr non_zero saturating_mul(non_zero other) const noexcept {
    if (const optional<non_zero> product = checked_mul(other))
      return *product;
    const bool negative = std::is_signed_v<T> && ((value_ < T(0)) != (other.value_ < T(0)));
    return negative ? min_value() : max_value();
  }

  /** @brief Rust `checked_pow`: `get()` to the power @p exp, or `nullopt` on overflow. */
  [[nodiscard]] constexpr optional<non_zero> checked_pow(std::uint32_t exp) const noexcept {
    T acc = T(1);
    for (std::uint32_t i = 0; i < exp; ++i) {
      const optional<T> next = mul_checked(acc, value_);
      if (!next)
        return nullopt;
      acc = *next;
    }
    return non_zero(acc);
  }

  /** @brief Rust `saturating_pow`: the power, clamped to the type's range. */
  [[nodiscard]] constexpr non_zero saturating_pow(std::uint32_t exp) const noexcept {
    if (const optional<non_zero> power = checked_pow(exp))
      return *power;
    const bool negative = std::is_signed_v<T> && value_ < T(0) && (exp % 2U) == 1U;
    return negative ? min_value() : max_value();
  }

  /** @brief Rust `leading_zeros`: zero bits above the highest set bit. */
  [[nodiscard]] constexpr std::uint32_t leading_zeros() const noexcept {
    auto bits = static_cast<std::make_unsigned_t<T>>(value_);
    std::uint32_t n = 0;
    for (auto top = static_cast<std::make_unsigned_t<T>>(std::make_unsigned_t<T>(1) << (width - 1)); (bits & top) == 0;
         bits = static_cast<std::make_unsigned_t<T>>(bits << 1))
      ++n;
    return n;
  }

  /** @brief Rust `trailing_zeros`: zero bits below the lowest set bit. */
  [[nodiscard]] constexpr std::uint32_t trailing_zeros() const noexcept {
    auto bits = static_cast<std::make_unsigned_t<T>>(value_);
    std::uint32_t n = 0;
    for (; (bits & 1U) == 0; bits = static_cast<std::make_unsigned_t<T>>(bits >> 1))
      ++n;
    return n;
  }

  /** @brief Rust `count_ones`: set bits. */
  [[nodiscard]] constexpr std::uint32_t count_ones() const noexcept {
    auto bits = static_cast<std::make_unsigned_t<T>>(value_);
    std::uint32_t n = 0;
    for (; bits != 0; bits = static_cast<std::make_unsigned_t<T>>(bits & (bits - 1)))
      ++n;
    return n;
  }

  /** @brief Rust `is_power_of_two` (unsigned). */
  [[nodiscard]] constexpr bool is_power_of_two() const noexcept {
    static_assert(std::is_unsigned_v<T>, "is_power_of_two is for unsigned non_zero (as Rust's NonZeroU*)");
    return (value_ & (value_ - 1)) == 0;
  }

  /** @brief Rust `ilog2` (unsigned): the floor of the base-2 logarithm; never fails, as the value is not zero. */
  [[nodiscard]] constexpr std::uint32_t ilog2() const noexcept {
    static_assert(std::is_unsigned_v<T>, "ilog2 is for unsigned non_zero (as Rust's NonZeroU*)");
    return static_cast<std::uint32_t>(width - 1) - leading_zeros();
  }

  /** @brief Rust `ilog10` (unsigned): the floor of the base-10 logarithm. */
  [[nodiscard]] constexpr std::uint32_t ilog10() const noexcept {
    static_assert(std::is_unsigned_v<T>, "ilog10 is for unsigned non_zero (as Rust's NonZeroU*)");
    std::uint32_t n = 0;
    for (T v = value_; v >= T(10); v = static_cast<T>(v / T(10)))
      ++n;
    return n;
  }

  /** @brief Rust `is_positive` / `is_negative` (signed). */
  [[nodiscard]] constexpr bool is_positive() const noexcept { return value_ > T(0); }
  [[nodiscard]] constexpr bool is_negative() const noexcept { return value_ < T(0); }

  /** @brief Rust `checked_abs` (signed): the absolute value, or `nullopt` for `min_value()`. */
  [[nodiscard]] constexpr optional<non_zero> checked_abs() const noexcept {
    static_assert(std::is_signed_v<T>, "checked_abs is for signed non_zero (as Rust's NonZeroI*)");
    if (value_ == (std::numeric_limits<T>::min)())
      return nullopt;
    return non_zero(value_ < T(0) ? static_cast<T>(-value_) : value_);
  }

  /** @brief Rust `checked_neg` (signed): the negation, or `nullopt` for `min_value()`. */
  [[nodiscard]] constexpr optional<non_zero> checked_neg() const noexcept {
    static_assert(std::is_signed_v<T>, "checked_neg is for signed non_zero (as Rust's NonZeroI*)");
    if (value_ == (std::numeric_limits<T>::min)())
      return nullopt;
    return non_zero(static_cast<T>(-value_));
  }

  /** @brief Rust `unsigned_abs` (signed): the absolute value as the unsigned type; never overflows. */
  [[nodiscard]] constexpr non_zero<std::make_unsigned_t<T>> unsigned_abs() const noexcept {
    static_assert(std::is_signed_v<T>, "unsigned_abs is for signed non_zero (as Rust's NonZeroI*)");
    using U = std::make_unsigned_t<T>;
    const U magnitude = value_ < T(0) ? static_cast<U>(U(0) - static_cast<U>(value_)) : static_cast<U>(value_);
    return non_zero<U>::unsafe_create(magnitude);
  }

private:
  template <typename> friend class non_zero;

  static constexpr int width = std::numeric_limits<std::make_unsigned_t<T>>::digits;

  // a * b, or nullopt on overflow, with plain division checks.
  [[nodiscard]] static constexpr optional<T> mul_checked(T a, T b) noexcept {
    if (a == T(0) || b == T(0))
      return T(0);
    constexpr T hi = (std::numeric_limits<T>::max)();
    constexpr T lo = (std::numeric_limits<T>::min)();
    if constexpr (std::is_unsigned_v<T>) {
      if (a > hi / b)
        return nullopt;
    } else if (a > T(0)) {
      if (b > T(0) ? a > hi / b : b < lo / a)
        return nullopt;
    } else if (b > T(0) ? a < lo / b : (a != T(0) && b < hi / a)) {
      return nullopt;
    }
    return static_cast<T>(a * b);
  }

  constexpr explicit non_zero(T value) noexcept : value_(value) {}

  T value_;
};

} // namespace reloco
