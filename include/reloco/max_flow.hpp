// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file max_flow.hpp
 * @brief How much gets through a network of edges with limits, and where it is narrowest (maximum flow, minimum cut, by
 * the algorithm of Dinic). In memory of the caller, without recursion.
 *
 * @code
 * reloco::array<reloco::flow_edge, 3> pipes{{{0, 1, 10}, {1, 2, 4}, {0, 2, 3}}};
 * reloco::array<std::uint32_t, reloco::max_flow_memory_for(3, 3)> memory;
 * auto flow = reloco::max_flow(3, pipes.as_span(), 0, 2, memory.as_span());
 * flow->total();                                    // 7; pipes[i].flow says how much goes through each
 * flow->is_before_cut(1);                           // true: the edges from there to the others are the narrow place
 * @endcode
 *
 * - An edge that lets through in both directions is two edges.
 * - Who can do what: with an edge of 1 from the source to each person, from a person to each task they can do, and from
 *   each task to the sink, the edges with a flow are the most pairs there can be. With costs, see `assignment.hpp`.
 */

#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief An edge in one direction, and what goes through it. */
struct flow_edge {
  std::uint32_t from{0};
  std::uint32_t to{0};
  std::uint64_t capacity{0};
  std::uint64_t flow{0}; ///< Set by `max_flow`.
};

/** @brief How many numbers `max_flow` needs. */
[[nodiscard]] constexpr std::size_t max_flow_memory_for(std::size_t nodes, std::size_t edges) noexcept {
  return saturating_sum(saturating_product(nodes, std::size_t{4}), saturating_product(edges, std::size_t{2}));
}

/** @brief What `max_flow` found out; it is in its memory. */
class RELOCO_POINTER flow_result {
public:
  /** @brief How much gets from the source to the sink. */
  [[nodiscard]] std::uint64_t total() const noexcept { return total_; }
  /** @brief Whether more would still get to @p node. The edges from such a node to one that is not are full, and their
   * limits together are `total()`: there is no way to cut the network in two for less. */
  [[nodiscard]] bool is_before_cut(std::uint32_t node) const noexcept {
    return node < level_.size() && level_[node] != 0;
  }

private:
  friend result<flow_result> max_flow(std::size_t, span<flow_edge>, std::uint32_t, std::uint32_t,
                                      span<std::uint32_t>) noexcept;
  flow_result(span<const std::uint32_t> level RELOCO_LIFETIMEBOUND, std::uint64_t total) noexcept
      : level_(level), total_(total) {}
  span<const std::uint32_t> level_;
  std::uint64_t total_;
};

namespace detail {

/** @brief The work of `max_flow`. Way 2 i leads along edge i, way 2 i + 1 back: what flows there can be taken back. */
class RELOCO_POINTER flow_search {
public:
  static constexpr std::uint32_t none = ~std::uint32_t{0};

  flow_search(std::size_t count, span<flow_edge> edges RELOCO_LIFETIMEBOUND,
              span<std::uint32_t> memory RELOCO_LIFETIMEBOUND) noexcept
      : edges_(edges), first_(memory.first(count)), level_(memory.subspan(count, count)) {
    const span<std::uint32_t> rest = memory.subspan(count).subspan(count);
    current_ = rest.first(count);
    came_by_ = rest.subspan(count, count);
    next_ = rest.subspan(count).subspan(count);
    first_.fill(none);
    for (std::size_t i = edges_.size(); i != 0; --i) {
      flow_edge &e = edges_[i - 1U];
      e.flow = 0;
      const std::size_t back = i * 2U - 1U;
      const std::size_t along = back - 1U;
      next_[back] = first_[e.to];
      first_[e.to] = static_cast<std::uint32_t>(back);
      next_[along] = first_[e.from];
      first_[e.from] = static_cast<std::uint32_t>(along);
    }
  }
  /** @brief Sets how many steps each node is from @p source, plus 1, or 0; whether the sink is reached. */
  [[nodiscard]] bool measure(std::uint32_t source, std::uint32_t sink) noexcept {
    const span<std::uint32_t> queue = came_by_;
    level_.fill(0);
    level_[source] = 1;
    queue[0] = source;
    std::size_t size = 1;
    for (std::size_t i = 0; i < size; ++i) {
      const std::uint32_t at = queue[i];
      for (std::uint32_t way = first_[at]; way != none; way = next_[way]) {
        const std::uint32_t to = head(way);
        if (level_[to] == 0 && room(way) != 0) {
          level_[to] = level_[at] + 1U;
          queue[size++] = to;
        }
      }
    }
    return level_[sink] != 0;
  }
  /** @brief Sends as much as gets through on shortest ways. */
  [[nodiscard]] std::uint64_t send(std::uint32_t source, std::uint32_t sink) noexcept {
    current_.copy_from(first_);
    std::uint64_t sent = 0;
    std::uint32_t at = source;
    for (;;) {
      if (at == sink) {
        std::uint64_t least = ~std::uint64_t{0};
        for (std::uint32_t n = sink; n != source; n = tail(came_by_[n])) {
          least = room(came_by_[n]) < least ? room(came_by_[n]) : least;
        }
        for (std::uint32_t n = sink; n != source;) {
          const std::uint32_t way = came_by_[n];
          n = tail(way);
          use(way, least);
          at = room(way) == 0 ? n : at; // in the end the first node after which nothing more gets through
        }
        sent += least;
        continue;
      }
      std::uint32_t way = current_[at];
      while (way != none && (room(way) == 0 || level_[head(way)] != level_[at] + 1U)) {
        way = next_[way];
      }
      current_[at] = way;
      if (way != none) {
        at = head(way);
        came_by_[at] = way;
      } else if (at == source) {
        return sent;
      } else {
        level_[at] = 0; // nothing gets from here to the sink
        at = tail(came_by_[at]);
      }
    }
  }
  [[nodiscard]] span<const std::uint32_t> levels() const noexcept { return level_; }

private:
  [[nodiscard]] std::uint32_t head(std::uint32_t way) const noexcept {
    return way % 2U == 0 ? edges_[way / 2U].to : edges_[way / 2U].from;
  }
  [[nodiscard]] std::uint32_t tail(std::uint32_t way) const noexcept { return head(way ^ 1U); }
  [[nodiscard]] std::uint64_t room(std::uint32_t way) const noexcept {
    const flow_edge &e = edges_[way / 2U];
    return way % 2U == 0 ? e.capacity - e.flow : e.flow;
  }
  void use(std::uint32_t way, std::uint64_t much) noexcept {
    flow_edge &e = edges_[way / 2U];
    e.flow = way % 2U == 0 ? e.flow + much : e.flow - much;
  }

  span<flow_edge> edges_;
  span<std::uint32_t> first_;
  span<std::uint32_t> level_;
  span<std::uint32_t> current_{};
  span<std::uint32_t> came_by_{};
  span<std::uint32_t> next_{};
};

} // namespace detail

/**
 * @brief Sends as much as gets through @p edges between @p count nodes from @p source to @p sink, and sets the flow of
 * each. `out_of_range` for a node that is not there, `invalid_argument` if both are the same, `integer_overflow` if
 * 64 bits are too few for all that can leave the source, `capacity_exceeded` if @p memory has fewer numbers than
 * `max_flow_memory_for`.
 */
[[nodiscard]] inline result<flow_result> max_flow(std::size_t count, span<flow_edge> edges, std::uint32_t source,
                                                  std::uint32_t sink,
                                                  span<std::uint32_t> memory RELOCO_LIFETIMEBOUND) noexcept {
  if (memory.size() < max_flow_memory_for(count, edges.size()) || count >= 0x7FFFFFFFU || edges.size() >= 0x7FFFFFFFU) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  if (source >= count || sink >= count) {
    return reloco::unexpected(error::out_of_range);
  }
  if (source == sink) {
    return reloco::unexpected(error::invalid_argument);
  }
  std::uint64_t most = 0;
  for (const flow_edge &e : edges) {
    if (e.from >= count || e.to >= count) {
      return reloco::unexpected(error::out_of_range);
    }
    if (e.from == source) {
      if (e.capacity > ~std::uint64_t{0} - most) {
        return reloco::unexpected(error::integer_overflow);
      }
      most += e.capacity;
    }
  }
  std::uint64_t total = 0;
  detail::flow_search work(count, edges, memory.first(max_flow_memory_for(count, edges.size())));
  while (work.measure(source, sink)) {
    total += work.send(source, sink);
  }
  return flow_result(memory.subspan(count, count), total);
}

} // namespace reloco
