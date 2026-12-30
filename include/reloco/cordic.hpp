// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cordic.hpp
 * @brief Sine, cosine, angle and length with nothing but shifts, additions and a multiplication: for processors without
 * floating point.
 *
 * @code
 * const auto a = reloco::angle32::from_degrees(30);
 * const auto p = reloco::sin_cos(a);                        // p.sin, p.cos: fixed_point<int32_t, 30>
 * const auto v = reloco::to_polar(x, y);                    // v.length, v.angle: of a vector of whole numbers
 * @endcode
 *
 * - `angle32` is a full circle in 32 bits. It wraps where an angle does, so differences are always right: 350 degrees
 *   to 10 is 20.
 * - The results are off by at most 2 in the last of 30 bits behind the point, and the angle by 2 of 2^32, for vectors
 *   that are long enough to say it.
 * - The same steps for all values: about 30 rounds of three additions. It suits interrupt handlers and motor control.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "fixed_point.hpp"
#include "int_ops.hpp"

#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief An angle as a part of 2^32 of a circle. */
class angle32 {
public:
  constexpr angle32() noexcept = default;
  [[nodiscard]] static constexpr angle32 from_raw(std::uint32_t raw) noexcept {
    angle32 a;
    a.raw_ = raw;
    return a;
  }
  /** @brief From any number of degrees; also of thousandths and the like: `from_degrees(1500, 1000)` is 1.5. */
  [[nodiscard]] static constexpr angle32 from_degrees(std::int32_t degrees, std::uint32_t per = 1) noexcept {
    const std::int64_t circle = 360 * std::int64_t{per == 0 ? 1U : per};
    const std::int64_t part = (degrees % circle + circle) % circle;
    // part * 2^32 / circle, in two steps, as the product may need more than 64 bits
    const auto c = static_cast<std::uint64_t>(circle);
    const std::uint64_t high = static_cast<std::uint64_t>(part) << 16U;
    const std::uint64_t low = (high % c) << 16U;
    return from_raw(static_cast<std::uint32_t>(((high / c) << 16U) + (low + c / 2U) / c));
  }
  [[nodiscard]] constexpr std::uint32_t raw() const noexcept { return raw_; }
  /** @brief From -180 to below 180 degrees, in units of 1 / @p per degree. */
  [[nodiscard]] constexpr std::int32_t degrees(std::uint32_t per = 1) const noexcept {
    const std::int64_t part = raw_ >= 0x80000000U ? std::int64_t{raw_} - (std::int64_t{1} << 32U) : std::int64_t{raw_};
    const std::int64_t scaled = part * 45 * std::int64_t{per > 1'000'000U ? 1'000'000U : per}; // of 2^29
    const std::int64_t half = std::int64_t{1} << 28U;
    return static_cast<std::int32_t>((scaled + (scaled < 0 ? -half : half)) / (std::int64_t{1} << 29U));
  }

  friend constexpr angle32 operator+(angle32 a, angle32 b) noexcept { return from_raw(wrapping_add(a.raw_, b.raw_)); }
  friend constexpr angle32 operator-(angle32 a, angle32 b) noexcept { return from_raw(wrapping_sub(a.raw_, b.raw_)); }
  friend constexpr angle32 operator-(angle32 a) noexcept { return angle32() - a; }
  friend constexpr bool operator==(angle32 a, angle32 b) noexcept { return a.raw_ == b.raw_; }
  friend constexpr bool operator!=(angle32 a, angle32 b) noexcept { return a.raw_ != b.raw_; }

private:
  std::uint32_t raw_{0};
};

struct sine_cosine {
  fixed_point<std::int32_t, 30> sin;
  fixed_point<std::int32_t, 30> cos;
};
struct polar {
  std::uint32_t length; ///< To the nearest, but for a hundredth.
  angle32 angle;        ///< From the direction of x to that of y; 0 if the length is.
};

namespace detail::cordic {

/** @brief atan(2^-i), of a circle of 2^40. */
inline constexpr array<std::int64_t, 34> angles{
    137438953472, 81134951838, 42869480287, 21761217566, 10922836750, 5466743129, 2734038620, 1367102738, 683561799,
    341782203,    170891265,   85445653,    42722829,    21361415,    10680707,   5340354,    2670177,    1335088,
    667544,       333772,      166886,      83443,       41722,       20861,      10430,      5215,       2608,
    1304,         652,         326,         163,         81,          41,         20};
/** @brief The rounds make a vector longer by 1.6467...; this is 2^40 divided by that. */
inline constexpr std::int64_t shorter = 667681663043;

/** @brief v / 2^i, down. */
[[nodiscard]] constexpr std::int64_t shift(std::int64_t v, unsigned i) noexcept {
  return v < 0 ? -((-v - 1) >> i) - 1 : v >> i;
}

} // namespace detail::cordic

/** @brief Sine and cosine of an angle. */
[[nodiscard]] constexpr sine_cosine sin_cos(angle32 angle) noexcept {
  // The nearest of the four directions, and what is left: between -45 and 45 degrees.
  const std::uint32_t quarter = wrapping_add(angle.raw(), 0x20000000U) >> 30U;
  const std::int64_t part =
      std::int64_t{wrapping_add(wrapping_sub(angle.raw(), quarter << 30U), 0x20000000U)} - 0x20000000;
  std::int64_t rest = part * 256;
  std::int64_t x = detail::cordic::shorter;
  std::int64_t y = 0;
  for (unsigned i = 0; i < detail::cordic::angles.size(); ++i) {
    const std::int64_t dx = detail::cordic::shift(y, i);
    const std::int64_t dy = detail::cordic::shift(x, i);
    const bool back = rest < 0;
    x += back ? dx : -dx;
    y += back ? -dy : dy;
    rest += back ? detail::cordic::angles[i] : -detail::cordic::angles[i];
  }
  const auto round = [](std::int64_t v) noexcept {
    constexpr std::int64_t one = std::int64_t{1} << 30U;
    const std::int64_t r = detail::cordic::shift(v + 512, 10);
    return r > one ? one : r < -one ? -one : r;
  };
  const std::int64_t c = round(x);
  const std::int64_t s = round(y);
  const std::int64_t sine = quarter == 0 ? s : quarter == 1 ? c : quarter == 2 ? -s : -c;
  const std::int64_t cosine = quarter == 0 ? c : quarter == 1 ? -s : quarter == 2 ? -c : s;
  using value = fixed_point<std::int32_t, 30>;
  return {value::from_raw(static_cast<std::int32_t>(sine)), value::from_raw(static_cast<std::int32_t>(cosine))};
}

/** @brief Length and angle (as `atan2(y, x)`) of a vector. */
[[nodiscard]] constexpr polar to_polar(std::int32_t x, std::int32_t y) noexcept {
  if (x == 0 && y == 0) {
    return {0, angle32()};
  }
  // Turned by a quarter until it is within 45 degrees of x, and as large as fits.
  std::int64_t a = x;
  std::int64_t b = y;
  std::uint32_t angle = 0;
  if ((b < 0 ? -b : b) > (a < 0 ? -a : a)) {
    const std::int64_t old = a;
    a = b < 0 ? -b : b;
    b = b < 0 ? old : -old;
    angle = y < 0 ? 0xC0000000U : 0x40000000U;
  } else if (a < 0) {
    a = -a;
    b = -b;
    angle = 0x80000000U;
  }
  unsigned up = 0;
  for (; a < std::int64_t{1} << 59U; ++up) {
    a *= 2;
    b *= 2;
  }
  std::int64_t turned = 0;
  for (unsigned i = 0; i < detail::cordic::angles.size(); ++i) {
    const std::int64_t da = detail::cordic::shift(b, i);
    const std::int64_t db = detail::cordic::shift(a, i);
    const bool back = b < 0;
    a += back ? -da : da;
    b += back ? db : -db;
    turned += back ? -detail::cordic::angles[i] : detail::cordic::angles[i];
  }
  // The length: a * shorter / 2^40, in parts, as the product needs more than 64 bits; then without 2^up.
  const std::uint64_t part = static_cast<std::uint64_t>(a) >> 20U;
  constexpr auto by = static_cast<std::uint64_t>(detail::cordic::shorter);
  const std::uint64_t scaled = part * (by >> 20U) + ((part * (by & 0xFFFFFU)) >> 20U);
  polar out{};
  out.length = static_cast<std::uint32_t>((scaled + (std::uint64_t{1} << (up - 1U))) >> up);
  out.angle = angle32::from_raw(wrapping_add(
      angle,
      static_cast<std::uint32_t>(static_cast<std::uint64_t>(detail::cordic::shift(turned + 128, 8)) & 0xFFFFFFFFU)));
  return out;
}

namespace detail::cordic {

/** @brief The sine as a series, for tables that the compiler makes: fewer steps than `sin_cos`, and several
 * multiplications. It is off by at most about 4 in the last of 30 bits. */
[[nodiscard]] constexpr fixed_point<std::int32_t, 30> table_sine(angle32 angle) noexcept {
  using value = fixed_point<std::int32_t, 30>;
  const std::uint32_t quarter = wrapping_add(angle.raw(), 0x20000000U) >> 30U;
  const std::int64_t part =
      std::int64_t{wrapping_add(wrapping_sub(angle.raw(), quarter << 30U), 0x20000000U)} - 0x20000000;
  // In radians, up to pi / 4: part / 2^32 * 2 pi.
  const value x = value::from_raw(static_cast<std::int32_t>(part * 3373259426 / (std::int64_t{1} << 31U)));
  const value y = x * x;
  const auto c = [](std::int32_t raw) noexcept { return value::from_raw(raw); };
  // 1 / 3!, 1 / 5! and so on for the sine, 1 / 2!, 1 / 4! and so on for the cosine
  const value r =
      quarter % 2 == 0
          ? x * (c(1 << 30) - y * (c(178956971) - y * (c(8947849) - y * (c(213044) - y * (c(2959) - y * c(27))))))
          : c(1 << 30) - y * (c(536870912) - y * (c(44739243) - y * (c(1491308) - y * (c(26631) - y * c(296)))));
  return quarter < 2 ? r : value() - r;
}
/** @brief sin(2 pi edge x) / (pi x) for x = @p at / @p per, where @p edge has 32 bits behind the point, and is at most
 * a half. */
[[nodiscard]] constexpr fixed_point<std::int32_t, 30> table_sinc(std::int64_t edge, std::int64_t at,
                                                                 std::int64_t per) noexcept {
  using value = fixed_point<std::int32_t, 30>;
  RELOCO_ASSERT(edge >= 0 && edge <= std::int64_t{1} << 31U && per > 0 && per <= 8192, "table_sinc: out of range");
  if (at == 0) {
    return value::from_raw(static_cast<std::int32_t>(edge / 2)); // 2 edge
  }
  const auto turn = static_cast<std::uint64_t>(edge * at / per) & 0xFFFFFFFFU;
  const std::int64_t sine = table_sine(angle32::from_raw(static_cast<std::uint32_t>(turn))).raw();
  constexpr std::int64_t pi_20 = 3294199;
  return value::from_raw(static_cast<std::int32_t>(sine * (std::int64_t{1} << 20U) / at * per / pi_20));
}

} // namespace detail::cordic

} // namespace reloco
