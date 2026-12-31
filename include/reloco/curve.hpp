// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file curve.hpp
 * @brief `curve`: a function that is known at some points, and what it is between them: along straight lines, or
 * smooth, but never above or below both neighbours. For the tables of sensors, brightness, fans and animations.
 *
 * @code
 * // resistance to temperature in 1/100 degrees; x rises from one to the next
 * static constexpr reloco::array<reloco::point2i, 4> table{{{1000, 9000}, {3000, 5500}, {10000, 2500}, {33000, 0}}};
 * RELOCO_ASSIGN_OR_RETURN(const auto temperature, reloco::curve::try_create(table.as_span()));
 * temperature.linear(4700);
 * temperature.smooth(4700);          // a cubic spline (Steffen): rises only where the points rise
 * @endcode
 *
 * Before the first and after the last point it stays as it is there. Integers only, no memory; each call looks at two
 * or four points, which it finds in log n steps.
 */

#include "error.hpp"
#include "expected.hpp"
#include "geometry.hpp"
#include "lifetime.hpp"
#include "number_theory.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief See the file comment. */
class RELOCO_POINTER curve {
public:
  /** @brief `invalid_argument` if there is no point, or an x is not larger than the one before. */
  [[nodiscard]] static result<curve> try_create(span<const point2i> points RELOCO_LIFETIMEBOUND) noexcept {
    for (std::size_t i = 1; i < points.size(); ++i) {
      if (points[i].x <= points[i - 1U].x) {
        return reloco::unexpected(error::invalid_argument);
      }
    }
    if (points.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    return curve(points);
  }

  /** @brief On the straight line between the neighbours, rounded to the nearest. */
  [[nodiscard]] std::int32_t linear(std::int32_t x) const noexcept {
    const std::size_t i = behind(x);
    if (i == 0 || i == points_.size()) {
      return points_[i == 0 ? 0 : i - 1U].y;
    }
    const point2i &a = points_[i - 1U];
    const point2i &b = points_[i];
    return static_cast<std::int32_t>(a.y + scaled(rise(a, b), distance(a.x, x), distance(a.x, b.x)));
  }
  /** @brief On a smooth line through all points, which is between the neighbours; off by at most 1. */
  [[nodiscard]] std::int32_t smooth(std::int32_t x) const noexcept {
    const std::size_t i = behind(x);
    if (i == 0 || i == points_.size()) {
      return points_[i == 0 ? 0 : i - 1U].y;
    }
    const point2i &a = points_[i - 1U];
    const point2i &b = points_[i];
    const std::uint64_t width = distance(a.x, b.x);
    const std::int64_t whole = rise(a, b) * one;
    const std::int64_t begins = tangent(i - 1U, width, whole);
    const std::int64_t ends = tangent(i, width, whole);
    // a.y + t (begins + t (3 whole - 2 begins - ends + t (begins + ends - 2 whole))), for t from 0 to 1
    const std::uint64_t t = (distance(a.x, x) << 31U) / width;
    std::int64_t y = scaled(begins + ends - 2 * whole, t, std::uint64_t{1} << 31U);
    y = scaled(y + 3 * whole - 2 * begins - ends, t, std::uint64_t{1} << 31U);
    y = scaled(y + begins, t, std::uint64_t{1} << 31U);
    const std::int64_t rounded = a.y + scaled(y, 1, static_cast<std::uint64_t>(one));
    return static_cast<std::int32_t>(std::clamp<std::int64_t>(rounded, std::min(a.y, b.y), std::max(a.y, b.y)));
  }
  [[nodiscard]] span<const point2i> points() const noexcept { return points_; }

private:
  static constexpr std::int64_t one = std::int64_t{1} << 16U; // y is in these parts as `smooth` calculates

  explicit curve(span<const point2i> points RELOCO_LIFETIMEBOUND) noexcept : points_(points) {}

  /** @brief The first point with a larger x. */
  [[nodiscard]] std::size_t behind(std::int32_t x) const noexcept {
    return points_.partition_point([x](const point2i &p) noexcept { return p.x <= x; });
  }
  [[nodiscard]] static std::uint64_t distance(std::int32_t from, std::int32_t to) noexcept {
    return static_cast<std::uint64_t>(std::int64_t{to} - from);
  }
  [[nodiscard]] static std::int64_t rise(const point2i &a, const point2i &b) noexcept {
    return std::int64_t{b.y} - a.y;
  }
  /** @brief `value * times / by`, or the largest number there is. */
  [[nodiscard]] static std::int64_t scaled(std::int64_t value, std::uint64_t times, std::uint64_t by) noexcept {
    const std::uint64_t size = detail::signed_product::magnitude(value);
    const std::uint64_t out = std::min(mul_div(size, times, by).value_or(~std::uint64_t{0}), limit);
    return value < 0 ? -static_cast<std::int64_t>(out) : static_cast<std::int64_t>(out);
  }
  /**
   * @brief How steep the line is at point @p i, as its rise over @p width, which is that of the part before or behind
   * the point, where it rises by @p whole. 0 at a peak; else at most twice as steep as either part, so that the line
   * does not turn back (M. Steffen, 1990).
   */
  [[nodiscard]] std::int64_t tangent(std::size_t i, std::uint64_t width, std::int64_t whole) const noexcept {
    if (i == 0 || i + 1U == points_.size()) {
      return whole;
    }
    const point2i &a = points_[i - 1U];
    const point2i &b = points_[i];
    const point2i &c = points_[i + 1U];
    const std::int64_t before = rise(a, b);
    const std::int64_t after = rise(b, c);
    if (before == 0 || after == 0 || (before < 0) != (after < 0)) {
      return 0;
    }
    const std::uint64_t left = distance(a.x, b.x);
    const std::uint64_t right = distance(b.x, c.x);
    const std::int64_t by_before = scaled(before * one, width, left);
    const std::int64_t by_after = scaled(after * one, width, right);
    // The slope of the parabola through all three: the shorter part counts more.
    const std::int64_t middle = scaled(by_before, right, left + right) + scaled(by_after, left, left + right);
    const std::int64_t least = std::min({size_of(by_before), size_of(by_after), size_of(middle) / 2});
    return before < 0 ? -2 * least : 2 * least;
  }
  [[nodiscard]] static std::int64_t size_of(std::int64_t v) noexcept { return v < 0 ? -v : v; }

  static constexpr std::uint64_t limit = std::uint64_t{1} << 61U;
  span<const point2i> points_;
};

} // namespace reloco
