// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// geometry.hpp, box_index.hpp and kd_tree.hpp, against looking at everything.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/box_index.hpp>
#include <reloco/geometry.hpp>
#include <reloco/kd_tree.hpp>
#include <reloco/random.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <vector>

namespace {

using reloco::box2i;
using reloco::error;
using reloco::near_item;
using reloco::point2i;
using reloco::span;

constexpr std::int32_t low = std::numeric_limits<std::int32_t>::min();
constexpr std::int32_t high = std::numeric_limits<std::int32_t>::max();

std::int32_t number(reloco::xoshiro256ss &random, int range) {
  const std::uint64_t r = random.next() % (2 * static_cast<std::uint64_t>(range) + 1);
  return static_cast<std::int32_t>(static_cast<std::int64_t>(r) - range);
}

TEST(Geometry, AlsoTheLargest) {
  EXPECT_EQ(reloco::side_of({low, low}, {high, high}, {high, high - 1}), -1);
  EXPECT_EQ(reloco::side_of({low, low}, {high, high}, {0, 0}), 0);
  EXPECT_EQ(reloco::side_of({low, low}, {high, high}, {low, high}), 1);
  EXPECT_EQ(reloco::side_of({low, high}, {high, low}, {high, high}), 1);
  EXPECT_EQ(reloco::side_of({low, high}, {high, low}, {low, low}), -1);
  EXPECT_TRUE(reloco::do_cross({low, low}, {high, high}, {low, high}, {high, low}));
  EXPECT_FALSE(reloco::do_cross({low, low}, {high, high}, {low, low + 1}, {high - 1, high}));
}

TEST(Geometry, SmallNumbers) {
  reloco::xoshiro256ss random(1);
  for (int i = 0; i < 50000; ++i) {
    const point2i a{number(random, 5), number(random, 5)};
    const point2i b{number(random, 5), number(random, 5)};
    const point2i c{number(random, 5), number(random, 5)};
    const point2i d{number(random, 5), number(random, 5)};
    const int cross = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    ASSERT_EQ(reloco::side_of(a, b, c), cross > 0 ? 1 : cross < 0 ? -1 : 0);
    // Do they cross? Solve it: a + t (b - a) = c + u (d - c), with t and u from 0 to 1.
    const int bottom = (b.x - a.x) * (d.y - c.y) - (b.y - a.y) * (d.x - c.x);
    bool expected = false;
    if (bottom != 0) {
      const int t = ((c.x - a.x) * (d.y - c.y) - (c.y - a.y) * (d.x - c.x)) * (bottom < 0 ? -1 : 1);
      const int u = ((c.x - a.x) * (b.y - a.y) - (c.y - a.y) * (b.x - a.x)) * (bottom < 0 ? -1 : 1);
      const int all = bottom < 0 ? -bottom : bottom;
      expected = t >= 0 && t <= all && u >= 0 && u <= all;
    } else { // parallel: only an end can be on the other
      expected = reloco::is_on(a, b, c) || reloco::is_on(a, b, d) || reloco::is_on(c, d, a) || reloco::is_on(c, d, b);
    }
    ASSERT_EQ(reloco::do_cross(a, b, c, d), expected);
  }
}

TEST(Geometry, Hull) {
  reloco::xoshiro256ss random(2);
  for (int i = 0; i < 20000; ++i) {
    const std::size_t n = random.next() % 14;
    const int range = i % 3 == 0 ? 1 : i % 3 == 1 ? 4 : 1000;
    std::vector<point2i> points(n);
    for (point2i &p : points) {
      p = {number(random, range), number(random, range)};
    }
    std::vector<point2i> room(n + 1);
    const auto hull = reloco::convex_hull(points, room);
    ASSERT_TRUE(hull);
    // A corner is a point that no line between two others, and no triangle of others, has in it.
    std::size_t corners = 0;
    for (std::size_t k = 0; k < n; ++k) {
      const point2i p = points.at(k);
      if (k != 0 && points.at(k - 1) == p) {
        continue; // they are sorted now
      }
      bool inside = false;
      for (const point2i &a : points) {
        for (const point2i &b : points) {
          inside = inside || (a != p && b != p && reloco::is_on(a, b, p));
          for (const point2i &c : points) {
            const reloco::array<point2i, 3> corner{{a, b, c}};
            inside = inside || (a != p && b != p && c != p && reloco::is_inside(corner.as_span(), p));
          }
        }
      }
      bool there = false;
      for (const point2i &h : *hull) {
        there = there || h == p;
      }
      ASSERT_EQ(there, !inside);
      corners += inside ? 0U : 1U;
    }
    ASSERT_EQ(hull->size(), corners);
    for (std::size_t k = 0; k < hull->size() && hull->size() > 2; ++k) {
      ASSERT_EQ(reloco::side_of((*hull)[k], (*hull)[(k + 1) % hull->size()], (*hull)[(k + 2) % hull->size()]), 1);
    }
  }
  std::vector<point2i> points(3);
  EXPECT_EQ(reloco::convex_hull(points, span<point2i>(points).first(0)).error(), error::capacity_exceeded);
}

TEST(Geometry, InsideWithBays) {
  const reloco::array<point2i, 7> letter{{{0, 0}, {6, 0}, {6, 6}, {4, 6}, {4, 2}, {2, 2}, {2, 6}}};
  // A wide U, whose left arm leans.
  EXPECT_TRUE(reloco::is_inside(letter.as_span(), {5, 5}));
  EXPECT_TRUE(reloco::is_inside(letter.as_span(), {3, 1}));
  EXPECT_FALSE(reloco::is_inside(letter.as_span(), {3, 3}));
  EXPECT_TRUE(reloco::is_inside(letter.as_span(), {3, 2}));
  EXPECT_TRUE(reloco::is_inside(letter.as_span(), {1, 1}));
  EXPECT_TRUE(reloco::is_inside(letter.as_span(), {1, 3}));
  EXPECT_FALSE(reloco::is_inside(letter.as_span(), {0, 3}));
  EXPECT_FALSE(reloco::is_inside(letter.as_span(), {7, 2}));
  EXPECT_FALSE(reloco::is_inside(span<const point2i>(), {0, 0}));
}

TEST(BoxIndex, FindsAll) {
  reloco::xoshiro256ss random(3);
  for (const std::size_t n : {0U, 1U, 2U, 16U, 17U, 256U, 257U, 3000U}) {
    for (const int range : {10, 1000, 2000000000}) {
      std::vector<box2i> boxes(n);
      for (box2i &b : boxes) {
        const std::int32_t x = number(random, range);
        const std::int32_t y = number(random, range);
        b = {x, y, x + number(random, range / 40) + range / 40, y + number(random, range / 40) + range / 40};
      }
      std::vector<reloco::box_node> memory(reloco::box_index::memory_for(n));
      const auto index = reloco::box_index::try_create(boxes, memory);
      ASSERT_TRUE(index);
      for (int i = 0; i < 100; ++i) {
        const point2i p{number(random, range), number(random, range)};
        const box2i area{p.x, p.y, p.x + range / 20, p.y + range / 20};
        std::vector<char> found(n);
        index->for_each_in(area, [&found](std::uint32_t k) noexcept { ++found.at(k); });
        std::uint64_t least = ~std::uint64_t{0};
        for (std::size_t k = 0; k < n; ++k) {
          ASSERT_EQ(found.at(k), boxes.at(k).overlaps(area) ? 1 : 0);
          least = std::min(least, reloco::detail::distance_to(boxes.at(k), p));
        }
        const auto closest = index->nearest(p);
        ASSERT_EQ(closest.has_value(), n != 0);
        if (closest) {
          ASSERT_EQ(closest->distance, least);
          ASSERT_EQ(reloco::detail::distance_to(boxes.at(closest->item), p), least);
          ASSERT_TRUE(index->nearest(p, least));
          ASSERT_TRUE(least == 0 || !index->nearest(p, least - 1));
        }
      }
      if (n != 0) {
        EXPECT_EQ(reloco::box_index::try_create(boxes, span<reloco::box_node>(memory).first(memory.size() - 1)).error(),
                  error::capacity_exceeded);
      }
    }
  }
}

template <std::size_t N> void finds_the_nearest(std::uint64_t seed) {
  reloco::xoshiro256ss random(seed);
  for (const std::size_t n : {0U, 1U, 2U, 3U, 50U, 1000U}) {
    for (const int range : {3, 100, 1000000000}) {
      std::vector<reloco::kd_point<N>> points(n);
      std::vector<reloco::kd_point<N>> original;
      for (std::size_t k = 0; k < n; ++k) {
        for (std::int32_t &v : points.at(k).at) {
          v = number(random, range);
        }
        points.at(k).item = static_cast<std::uint32_t>(k);
        original.push_back(points.at(k));
      }
      const reloco::kd_tree<N> tree{span<reloco::kd_point<N>>(points)};
      for (int i = 0; i < 100; ++i) {
        reloco::array<std::int32_t, N> to{};
        for (std::int32_t &v : to) {
          v = number(random, range);
        }
        std::vector<std::uint64_t> distances;
        for (const reloco::kd_point<N> &p : original) {
          std::uint64_t d = 0;
          for (std::size_t k = 0; k < N; ++k) {
            const std::int64_t by = std::int64_t{p.at[k]} - to[k];
            d += static_cast<std::uint64_t>(by * by);
          }
          distances.push_back(d);
        }
        std::vector<std::uint64_t> sorted = distances;
        std::sort(sorted.begin(), sorted.end());
        reloco::array<near_item, 7> room{};
        const std::uint64_t limit = i % 2 == 0 || n == 0 ? ~std::uint64_t{0} : sorted.at(random.next() % n);
        const auto closest = tree.nearest(to, room.as_span(), limit);
        std::size_t expected = 0;
        while (expected < std::min<std::size_t>(n, 7) && sorted.at(expected) <= limit) {
          ++expected;
        }
        ASSERT_EQ(closest.size(), expected);
        for (std::size_t k = 0; k < closest.size(); ++k) {
          ASSERT_EQ(closest[k].distance, sorted.at(k));
          ASSERT_EQ(distances.at(closest[k].item), sorted.at(k));
          ASSERT_TRUE(k == 0 || closest[k].item != closest[k - 1].item);
        }
        const auto one = tree.nearest(to);
        ASSERT_EQ(one.has_value(), n != 0);
        ASSERT_TRUE(!one || one->distance == sorted.at(0));
        std::vector<char> seen(n);
        tree.for_each_within(to, limit, [&seen](std::uint32_t item, std::uint64_t) noexcept { ++seen.at(item); });
        for (std::size_t k = 0; k < n; ++k) {
          ASSERT_EQ(seen.at(k), distances.at(k) <= limit ? 1 : 0);
        }
      }
    }
  }
}

TEST(KdTree, FindsTheNearest) {
  finds_the_nearest<1>(4);
  finds_the_nearest<2>(5);
  finds_the_nearest<3>(6);
}

} // namespace
