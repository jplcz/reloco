// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file box_index.hpp
 * @brief `box_index`: which of many rectangles overlap one, or are nearest to a point, without looking at all of them
 * (an R-tree that is packed along a Hilbert curve). In memory of the caller, without recursion.
 *
 * @code
 * reloco::vector<reloco::box_node> memory = ...;                  // box_index::memory_for(boxes.size())
 * RELOCO_ASSIGN_OR_RETURN(auto index, reloco::box_index::try_create(boxes, memory));
 * index.for_each_in(screen, [&](std::uint32_t i) noexcept { draw(things[i]); });
 * auto hit = index.nearest(mouse, 100);                           // not farther than 10 away: 10 * 10
 * @endcode
 *
 * It is made once for all boxes: make it anew after they have moved. For points only, `kd_tree.hpp` is smaller.
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "geometry.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>

namespace reloco {

/** @brief What `box_index` keeps for each box, and for each group of them. */
struct box_node {
  box2i box{};
  std::uint32_t item{0};
  std::uint32_t place{0}; ///< On the curve.
};

/** @brief One that is near, and the square of its distance. */
struct near_item {
  std::uint32_t item{0};
  std::uint64_t distance{0};
};

namespace detail {

/** @brief The number of a cell of a map of 65536 * 65536 on Hilbert's curve, on which neighbours are neighbours. */
[[nodiscard]] constexpr std::uint32_t hilbert_place(std::uint32_t x, std::uint32_t y) noexcept {
  std::uint32_t place = 0;
  for (std::uint32_t s = 0x8000U; s != 0; s /= 2U) {
    const std::uint32_t right = (x & s) != 0 ? 1U : 0U;
    const std::uint32_t up = (y & s) != 0 ? 1U : 0U;
    place = place << 2U | (3U * right ^ up);
    if (up == 0) {
      if (right != 0) {
        x = ~x;
        y = ~y;
      }
      const std::uint32_t other = x;
      x = y;
      y = other;
    }
  }
  return place;
}
/** @brief The square of the distance of @p a and @p b; at most 2^64 - 2^33 + 1. */
[[nodiscard]] constexpr std::uint64_t square_of_distance(std::int64_t a, std::int64_t b) noexcept {
  const std::uint64_t d = static_cast<std::uint64_t>(a < b ? b - a : a - b) & 0xFFFFFFFFU;
  return d * d;
}
[[nodiscard]] constexpr std::uint64_t distance_to(const box2i &b, const point2i &p) noexcept {
  const std::int32_t x = p.x < b.min_x ? b.min_x : p.x > b.max_x ? b.max_x : p.x;
  const std::int32_t y = p.y < b.min_y ? b.min_y : p.y > b.max_y ? b.max_y : p.y;
  return saturating_sum(square_of_distance(x, p.x), square_of_distance(y, p.y));
}

} // namespace detail

/** @brief See the file comment. */
class RELOCO_POINTER box_index {
public:
  /** @brief How many nodes `try_create` needs. */
  [[nodiscard]] static constexpr std::size_t memory_for(std::size_t boxes) noexcept {
    std::size_t all = boxes;
    for (std::size_t level = boxes; level > 1;) {
      level = level / group + (level % group != 0 ? 1U : 0U);
      all = saturating_sum(all, level);
    }
    return all;
  }
  /** @brief The index of @p boxes, whose numbers are their places there. `capacity_exceeded` if @p memory is too small.
   * It takes about n (log n)^2 steps. */
  [[nodiscard]] static result<box_index> try_create(span<const box2i> boxes,
                                                    span<box_node> memory RELOCO_LIFETIMEBOUND) noexcept {
    const std::size_t count = boxes.size();
    if (memory.size() < memory_for(count) || count > 0x7FFFFFFFU) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    box_index index(memory.first(memory_for(count)));
    if (count == 0) {
      return index;
    }
    box2i all = boxes[0];
    for (const box2i &b : boxes) {
      all = all.with(b);
    }
    const auto cell = [](std::int32_t low, std::int32_t high, std::int32_t from, std::int32_t to) noexcept {
      const std::uint64_t twice = static_cast<std::uint64_t>(std::int64_t{low} - from + (std::int64_t{high} - from));
      const std::uint64_t width = static_cast<std::uint64_t>(std::int64_t{to} - from) + 1U;
      return static_cast<std::uint32_t>((twice << 15U) / width & 0xFFFFU);
    };
    const span<box_node> leaves = memory.first(count);
    for (std::size_t i = 0; i < count; ++i) {
      const box2i &b = boxes[i];
      leaves[i] = {b, static_cast<std::uint32_t>(i),
                   detail::hilbert_place(cell(b.min_x, b.max_x, all.min_x, all.max_x),
                                         cell(b.min_y, b.max_y, all.min_y, all.max_y))};
    }
    leaves.sort_by([](const box_node &a, const box_node &b) noexcept { return a.place < b.place; });
    // Groups of 16, and groups of these.
    std::size_t begin = 0;
    std::size_t size = count;
    index.sizes_[0] = static_cast<std::uint32_t>(count);
    while (size > 1) {
      const span<const box_node> below = memory.subspan(begin, size);
      begin += size;
      size = size / group + (size % group != 0 ? 1U : 0U);
      const span<box_node> here = memory.subspan(begin, size);
      for (std::size_t i = 0; i < below.size(); ++i) {
        box_node &n = here[i / group];
        n.box = i % group == 0 ? below[i].box : n.box.with(below[i].box);
      }
      ++index.levels_;
      index.begins_[index.levels_] = static_cast<std::uint32_t>(begin);
      index.sizes_[index.levels_] = static_cast<std::uint32_t>(size);
    }
    return index;
  }

  /** @brief Calls `visit(number)` for each box that overlaps @p area, in no particular order. */
  template <typename Visit> void for_each_in(const box2i &area, Visit &&visit) const noexcept {
    walk([&area](const box2i &b) noexcept { return b.overlaps(area); },
         [&visit](const box_node &n) noexcept { visit(n.item); });
  }
  /** @brief The box that is nearest to @p p, with the square of the distance, which is 0 inside; none if all are
   * farther than the square @p limit. */
  [[nodiscard]] optional<near_item> nearest(const point2i &p, std::uint64_t limit = ~std::uint64_t{0}) const noexcept {
    near_item best{0, limit};
    bool found = false;
    const auto is_better = [&p](const box2i &b, const near_item &than, bool or_same) noexcept {
      const std::uint64_t d = detail::distance_to(b, p);
      return d < than.distance || (or_same && d == than.distance);
    };
    cursor at = first();
    while (at.level <= levels_) {
      const box_node &n = node_at(at);
      if (!is_better(n.box, best, !found)) {
        at = next(at);
      } else if (at.level != 0) {
        at = {at.level - 1U, at.number * group};
      } else {
        best = {n.item, detail::distance_to(n.box, p)};
        found = true;
        at = next(at);
      }
    }
    return found ? optional<near_item>(best) : optional<near_item>();
  }
  [[nodiscard]] std::size_t size() const noexcept { return sizes_[0]; }

private:
  static constexpr std::uint32_t group = 16;
  struct cursor {
    std::uint32_t level;
    std::uint32_t number;
  };
  explicit box_index(span<const box_node> nodes RELOCO_LIFETIMEBOUND) noexcept : nodes_(nodes) {}

  [[nodiscard]] const box_node &node_at(const cursor &c) const noexcept {
    return nodes_[std::size_t{begins_[c.level]} + c.number];
  }
  [[nodiscard]] cursor first() const noexcept { return {nodes_.empty() ? levels_ + 1U : levels_, 0}; }
  /** @brief The one after @p c and all that is below it; behind the last level at the end. */
  [[nodiscard]] cursor next(cursor c) const noexcept {
    while (c.level < levels_) {
      if ((c.number + 1U) % group != 0 && c.number < sizes_[c.level] - 1U) {
        return {c.level, c.number + 1U};
      }
      c = {c.level + 1U, c.number / group};
    }
    return {levels_ + 1U, 0};
  }
  template <typename Fits, typename Visit> void walk(const Fits &fits, Visit &&visit) const noexcept {
    cursor at = first();
    while (at.level <= levels_) {
      const box_node &n = node_at(at);
      const bool down = fits(n.box);
      if (down && at.level != 0) {
        at = {at.level - 1U, at.number * group};
        continue;
      }
      if (down) {
        visit(n);
      }
      at = next(at);
    }
  }

  span<const box_node> nodes_;
  array<std::uint32_t, 9> begins_{}; ///< Of the levels, the boxes first.
  array<std::uint32_t, 9> sizes_{};
  std::uint32_t levels_{0}; ///< The number of the highest.
};

} // namespace reloco
