// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file geometry.hpp
 * @brief Points in the plane, with integers and always exactly right: on which side of a line, whether two lines
 * cross, whether something is inside, and the hull around many points.
 *
 * @code
 * reloco::side_of(a, b, p);                                      // 1: left of the way from a to b, -1: right, 0: on it
 * reloco::do_cross(a, b, c, d);                                  // the line from a to b and that from c to d
 * reloco::is_inside(corners, p);                                 // of any polygon, also one with bays
 * auto hull = reloco::convex_hull(points.as_span(), room.as_span());   // a rubber band around them
 * @endcode
 *
 * Coordinates are any `int32_t`; nothing overflows. "Left" is with y going up; on a screen, where it goes down, it is
 * right. To find what is near or inside among many, see `box_index.hpp` and `kd_tree.hpp`.
 */

#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

struct point2i {
  std::int32_t x{0};
  std::int32_t y{0};
  [[nodiscard]] friend constexpr bool operator==(const point2i &a, const point2i &b) noexcept {
    return a.x == b.x && a.y == b.y;
  }
  [[nodiscard]] friend constexpr bool operator!=(const point2i &a, const point2i &b) noexcept { return !(a == b); }
};

/** @brief From one corner to the other, both of which belong to it. */
struct box2i {
  std::int32_t min_x{0};
  std::int32_t min_y{0};
  std::int32_t max_x{0};
  std::int32_t max_y{0};

  [[nodiscard]] constexpr bool contains(const point2i &p) const noexcept {
    return min_x <= p.x && p.x <= max_x && min_y <= p.y && p.y <= max_y;
  }
  [[nodiscard]] constexpr bool overlaps(const box2i &o) const noexcept {
    return min_x <= o.max_x && o.min_x <= max_x && min_y <= o.max_y && o.min_y <= max_y;
  }
  /** @brief The smallest box around both. */
  [[nodiscard]] constexpr box2i with(const box2i &o) const noexcept {
    return {min_x < o.min_x ? min_x : o.min_x, min_y < o.min_y ? min_y : o.min_y, max_x > o.max_x ? max_x : o.max_x,
            max_y > o.max_y ? max_y : o.max_y};
  }
};

namespace detail {

/** @brief A product of two differences of coordinates: 64 bits and a sign. */
struct signed_product {
  std::uint64_t size;
  bool negative;
  constexpr signed_product(std::int64_t a, std::int64_t b) noexcept
      : size(magnitude(a) * magnitude(b)), negative((a < 0) != (b < 0) && a != 0 && b != 0) {}
  [[nodiscard]] static constexpr std::uint64_t magnitude(std::int64_t v) noexcept {
    return v < 0 ? ~static_cast<std::uint64_t>(v) + 1U : static_cast<std::uint64_t>(v); // below 2^32
  }
  [[nodiscard]] constexpr int compare(const signed_product &o) const noexcept {
    if (negative != o.negative) {
      return negative ? -1 : 1;
    }
    const int by_size = size < o.size ? -1 : size > o.size ? 1 : 0;
    return negative ? -by_size : by_size;
  }
};

} // namespace detail

/** @brief On which side of the line from @p a through @p b the point @p p is: 1 left, -1 right, 0 on it. */
[[nodiscard]] constexpr int side_of(const point2i &a, const point2i &b, const point2i &p) noexcept {
  const detail::signed_product left(std::int64_t{b.x} - a.x, std::int64_t{p.y} - a.y);
  const detail::signed_product right(std::int64_t{b.y} - a.y, std::int64_t{p.x} - a.x);
  return left.compare(right);
}

/** @brief Whether @p p is on the line from @p a to @p b, or one of its ends. */
[[nodiscard]] constexpr bool is_on(const point2i &a, const point2i &b, const point2i &p) noexcept {
  const box2i around{a.x < b.x ? a.x : b.x, a.y < b.y ? a.y : b.y, a.x < b.x ? b.x : a.x, a.y < b.y ? b.y : a.y};
  return around.contains(p) && side_of(a, b, p) == 0;
}

/** @brief Whether the lines from @p a to @p b and from @p c to @p d have a point in common, also only an end. */
[[nodiscard]] constexpr bool do_cross(const point2i &a, const point2i &b, const point2i &c, const point2i &d) noexcept {
  const int c_side = side_of(a, b, c);
  const int d_side = side_of(a, b, d);
  const int a_side = side_of(c, d, a);
  const int b_side = side_of(c, d, b);
  if (c_side * d_side < 0 && a_side * b_side < 0) {
    return true;
  }
  return is_on(a, b, c) || is_on(a, b, d) || is_on(c, d, a) || is_on(c, d, b);
}

/** @brief Whether @p p is inside the polygon with these @p corners, in either order, or on its edge. Where a polygon
 * crosses itself, inside is where a way out crosses an odd number of edges. */
[[nodiscard]] constexpr bool is_inside(span<const point2i> corners, const point2i &p) noexcept {
  bool inside = false;
  for (std::size_t i = 0; i < corners.size(); ++i) {
    const point2i &a = corners[i];
    const point2i &b = corners[i + 1U < corners.size() ? i + 1U : 0];
    if (is_on(a, b, p)) {
      return true;
    }
    if ((a.y > p.y) != (b.y > p.y)) { // the edge crosses the height of p: to the right of it?
      inside = (side_of(a, b, p) > 0) == (b.y > a.y) ? !inside : inside;
    }
  }
  return inside;
}

/**
 * @brief The corners of the smallest polygon without bays around all of @p points, counterclockwise from the leftmost
 * one, in @p room, which needs one place more than there are points: `capacity_exceeded` if not. It sorts @p points.
 * Points on its edges are no corners. One or two for points that are all the same or on a line.
 */
[[nodiscard]] inline result<span<const point2i>> convex_hull(span<point2i> points,
                                                             span<point2i> room RELOCO_LIFETIMEBOUND) noexcept {
  if (room.size() <= points.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  points.sort_by([](const point2i &a, const point2i &b) noexcept { return a.x != b.x ? a.x < b.x : a.y < b.y; });
  std::size_t size = 0;
  const auto add = [points, room](std::size_t so_far, std::size_t fixed, std::size_t i) noexcept -> std::size_t {
    while (so_far > fixed && side_of(room[so_far - 2U], room[so_far - 1U], points[i]) <= 0) {
      --so_far;
    }
    room[so_far] = points[i];
    return so_far + 1U;
  };
  for (std::size_t i = 0; i < points.size(); ++i) { // along the bottom
    if (i == 0 || points[i] != points[i - 1U]) {
      size = add(size, 1, i);
    }
  }
  if (size < 2) {
    return span<const point2i>(room.first(size));
  }
  const std::size_t bottom = size;
  for (std::size_t i = points.size() - 1U; i != 0; --i) { // and back along the top
    if (points[i - 1U] != points[i]) {
      size = add(size, bottom, i - 1U);
    }
  }
  return span<const point2i>(room.first(size - 1U)); // the last one is the first again
}

} // namespace reloco
