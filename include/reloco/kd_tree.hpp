// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kd_tree.hpp
 * @brief `kd_tree<N>`: which of many points are nearest to one, in the plane, in space, or with up to 8 numbers each,
 * such as colours, without looking at all of them. It only puts the points in another order.
 *
 * @code
 * reloco::array<reloco::kd_point<3>, 256> palette = ...;                      // {{r, g, b}, number}
 * const reloco::kd_tree<3> colors(palette.as_span());
 * colors.nearest({{200, 30, 30}})->item;                                      // the number of the most similar one
 * reloco::array<reloco::near_item, 5> few;
 * auto few_near = colors.nearest({{200, 30, 30}}, few.as_span());                 // the nearest first
 * colors.for_each_within({{200, 30, 30}}, 100, visit);                        // not farther than 10: 10 * 10
 * @endcode
 *
 * Distances are squares; one that needs more than 64 bits counts as 2^64 - 1. For rectangles, see `box_index.hpp`.
 */

#include "array.hpp"
#include "box_index.hpp"
#include "detail/assert.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief A point, and what it stands for. */
template <std::size_t N> struct kd_point {
  array<std::int32_t, N> at{};
  std::uint32_t item{0};
};

/** @brief See the file comment. */
template <std::size_t N> class RELOCO_POINTER kd_tree {
  static_assert(N >= 1 && N <= 8, "kd_tree: from 1 to 8 numbers; with more, it has to look at nearly all points");

public:
  using position = array<std::int32_t, N>;

  /** @brief Puts @p points in order, fewer than 2^31, which then have to stay as they are. */
  explicit kd_tree(span<kd_point<N>> points RELOCO_LIFETIMEBOUND) noexcept : points_(points) {
    RELOCO_ASSERT(points.size() <= 0x7FFFFFFFU, "kd_tree: too many points");
    stack waiting(static_cast<std::uint32_t>(points.size()));
    while (!waiting.empty()) {
      const part p = waiting.pop();
      const std::uint32_t middle = p.middle();
      const std::size_t axis = p.axis;
      (void)points.subspan(p.begin, p.end - p.begin)
          .select_nth_unstable_by(middle - p.begin, [axis](const kd_point<N> &a, const kd_point<N> &b) noexcept {
            return a.at[axis] < b.at[axis];
          });
      waiting.push(p.before());
      waiting.push(p.behind());
    }
  }

  /** @brief The nearest point; none if there are none. */
  [[nodiscard]] optional<near_item> nearest(const position &to) const noexcept {
    array<near_item, 1> room{};
    const span<const near_item> found = nearest(to, room.as_span());
    return found.empty() ? optional<near_item>() : optional<near_item>(found[0]);
  }
  /** @brief The nearest ones, as many as there is room for in @p out, the nearest first; only such whose square of the
   * distance is at most @p limit. */
  [[nodiscard]] span<const near_item> nearest(const position &to, span<near_item> out RELOCO_LIFETIMEBOUND,
                                              std::uint64_t limit = ~std::uint64_t{0}) const noexcept {
    std::size_t size = 0;
    if (out.empty()) {
      return out;
    }
    stack waiting(static_cast<std::uint32_t>(points_.size()));
    while (!waiting.empty()) {
      const part p = waiting.pop();
      if (p.is_far && !(size < out.size() ? to_border(p, to) <= limit : to_border(p, to) < out[size - 1U].distance)) {
        continue;
      }
      const kd_point<N> &m = points_[p.middle()];
      const std::uint64_t d = distance(m.at, to);
      if (size < out.size() ? d <= limit : d < out[size - 1U].distance) {
        std::size_t at = size < out.size() ? size++ : size - 1U;
        for (; at != 0 && out[at - 1U].distance > d; --at) {
          out[at] = out[at - 1U];
        }
        out[at] = {m.item, d};
      }
      go_on(waiting, p, m, to);
    }
    return out.first(size);
  }
  /** @brief Calls `visit(item, distance)` for each point whose square of the distance is at most @p limit. */
  template <typename Visit>
  void for_each_within(const position &to, std::uint64_t limit, Visit &&visit) const noexcept {
    stack waiting(static_cast<std::uint32_t>(points_.size()));
    while (!waiting.empty()) {
      const part p = waiting.pop();
      if (p.is_far && to_border(p, to) > limit) {
        continue;
      }
      const kd_point<N> &m = points_[p.middle()];
      const std::uint64_t d = distance(m.at, to);
      if (d <= limit) {
        visit(m.item, d);
      }
      go_on(waiting, p, m, to);
    }
  }
  [[nodiscard]] std::size_t size() const noexcept { return points_.size(); }

private:
  /** @brief Points in a row. That in the middle parts the others: before it are none with more on its axis. */
  struct part {
    std::uint32_t begin{0};
    std::uint32_t end{0};
    std::uint8_t axis{0};
    bool is_far{false};    ///< On the other side of its border than what is looked for.
    bool is_behind{false}; ///< Its border is before it.
    [[nodiscard]] std::uint32_t middle() const noexcept { return begin + (end - begin) / 2U; }
    [[nodiscard]] std::uint8_t next_axis() const noexcept { return static_cast<std::uint8_t>((axis + 1U) % N); }
    [[nodiscard]] part before() const noexcept { return {begin, middle(), next_axis(), false, false}; }
    [[nodiscard]] part behind() const noexcept { return {middle() + 1U, end, next_axis(), false, true}; }
  };
  /** @brief The parts that wait: at most one more than the tree is high, as the smaller half of the smaller half. */
  class stack {
  public:
    explicit stack(std::uint32_t size) noexcept { push(part{0, size, 0, false, false}); }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    void push(const part &p) noexcept {
      if (p.begin != p.end) {
        parts_[size_++] = p;
      }
    }
    [[nodiscard]] part pop() noexcept { return parts_[--size_]; }

  private:
    array<part, 33> parts_{};
    std::size_t size_{0};
  };

  [[nodiscard]] static std::uint64_t distance(const position &a, const position &b) noexcept {
    std::uint64_t all = 0;
    for (std::size_t i = 0; i < N; ++i) {
      all = saturating_sum(all, detail::square_of_distance(a[i], b[i]));
    }
    return all;
  }
  /** @brief The least distance to anything in @p p, as far as the point that parts it from its sibling tells. */
  [[nodiscard]] std::uint64_t to_border(const part &p, const position &to) const noexcept {
    const std::size_t axis = (p.axis + N - 1U) % N;
    const std::size_t border = p.is_behind ? p.begin - std::size_t{1} : std::size_t{p.end};
    return detail::square_of_distance(points_[border].at[axis], to[axis]);
  }
  static void go_on(stack &waiting, const part &p, const kd_point<N> &middle, const position &to) noexcept {
    const bool first_before = to[p.axis] < middle.at[p.axis];
    part other = first_before ? p.behind() : p.before();
    other.is_far = true;
    waiting.push(other);
    waiting.push(first_before ? p.before() : p.behind());
  }

  span<const kd_point<N>> points_;
};

} // namespace reloco
