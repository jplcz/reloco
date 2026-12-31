// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file compact_graph.hpp
 * @brief A graph that does not change any more, in two arrays: the edges of each node are a `span`. Also the graph the
 * other way round, and the order in which a search in depth leaves the nodes.
 *
 * @code
 * reloco::compact_graph next(alloc);
 * RELOCO_RETURN_IF_ERROR(next.try_build(blocks.size(), edges));       // edges(node, visit), as in graph.hpp
 * for (const std::uint32_t to : next.edges_of(3)) ...
 *
 * reloco::compact_graph previous(alloc);
 * RELOCO_RETURN_IF_ERROR(previous.try_build_reverse(next));           // who leads here
 *
 * auto order = reloco::reverse_post_order(next, 0, room, memory);     // from node 0: each before those it leads to,
 *                                                                     // except where an edge leads back
 * @endcode
 *
 * It can be given to the functions of `graph.hpp` as their edges.
 */

#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief Nodes from 0 on, and the edges of each; see the file comment. Empty at first, move-only. */
class RELOCO_OWNER compact_graph {
public:
  explicit compact_graph(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : begins_(alloc), targets_(alloc) {}

  /** @brief Takes the edges of @p count nodes from `edges(node, visit)`, which calls `visit(to)` for each, and is asked
   * twice. `out_of_range` for an edge to a node that is not there. After an error the graph is empty. */
  template <typename Edges> [[nodiscard]] result<void> try_build(std::size_t count, const Edges &edges) noexcept {
    const auto done = build(count, [&edges](std::uint32_t node, auto &&visit) noexcept {
      edges(node, [&visit, node](std::uint32_t to) noexcept { visit(node, to); });
    });
    return done;
  }
  /** @brief Takes the edges of @p other the other way round. */
  [[nodiscard]] result<void> try_build_reverse(const compact_graph &other) noexcept {
    return build(other.size(), [&other](std::uint32_t node, auto &&visit) noexcept {
      for (const std::uint32_t to : other.edges_of(node)) {
        visit(to, node);
      }
    });
  }

  /** @brief How many nodes there are. */
  [[nodiscard]] std::size_t size() const noexcept { return begins_.size() == 0 ? 0 : begins_.size() - 1; }
  [[nodiscard]] std::size_t edges() const noexcept { return targets_.size(); }
  /** @brief Where the edges of @p node lead, in the order in which they were told. */
  [[nodiscard]] span<const std::uint32_t> edges_of(std::uint32_t node) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(node < size(), "compact_graph: no such node");
    const std::size_t from = begins_[node];
    return span<const std::uint32_t>(targets_).subspan(from, begins_[node + std::size_t{1}] - from);
  }
  span<const std::uint32_t> edges_of(std::uint32_t node) const && = delete;
  /** @brief For the functions of `graph.hpp`. */
  template <typename Visit> void operator()(std::uint32_t node, Visit &&visit) const noexcept {
    for (const std::uint32_t to : edges_of(node)) {
      visit(to);
    }
  }

private:
  // `all(node, visit)` calls visit(from, to) for some edges; for all nodes together that is each one once.
  template <typename All> [[nodiscard]] result<void> build(std::size_t count, const All &all) noexcept {
    const auto done = fill(count, all);
    if (!done) {
      begins_.clear();
      targets_.clear();
    }
    return done;
  }
  template <typename All> [[nodiscard]] result<void> fill(std::size_t count, const All &all) noexcept {
    if (count >= UINT32_MAX) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    begins_.clear();
    RELOCO_RETURN_IF_ERROR(begins_.try_resize(count + 1));
    const span<std::uint32_t> begins(begins_);
    std::size_t total = 0;
    bool ok = true;
    for (std::size_t n = 0; n < count; ++n) {
      all(static_cast<std::uint32_t>(n), [&](std::uint32_t from, std::uint32_t to) noexcept {
        ok = ok && from < count && to < count;
        if (ok && ++total <= UINT32_MAX) {
          ++begins[from + std::size_t{1}];
        }
      });
    }
    if (!ok || total > UINT32_MAX) {
      return reloco::unexpected(ok ? error::capacity_exceeded : error::out_of_range);
    }
    RELOCO_RETURN_IF_ERROR(targets_.try_resize(total));
    for (std::size_t n = 1; n <= count; ++n) {
      begins[n] += begins[n - 1];
    }
    // Each place goes to the end of its node's edges, and all move by one node after that.
    const span<std::uint32_t> targets(targets_);
    for (std::size_t n = 0; n < count; ++n) {
      all(static_cast<std::uint32_t>(n), [&](std::uint32_t from, std::uint32_t to) noexcept {
        if (from < count && begins[from] < targets.size()) {
          targets[begins[from]++] = to;
        }
      });
    }
    for (std::size_t n = count; n > 0; --n) {
      begins[n] = begins[n - 1];
    }
    begins[0] = 0;
    return {};
  }

  vector<std::uint32_t> begins_; // of the edges of each node, and the end
  vector<std::uint32_t> targets_;
};

/**
 * @brief The nodes that @p start leads to, in the order in which a search in depth is done with them: each after those
 * it leads to, except where an edge leads back. @p order needs room for as many nodes as the graph has, and @p memory
 * for twice as many, or it fails with `capacity_exceeded`. Without recursion, in time proportional to the edges.
 */
[[nodiscard]] inline result<span<const std::uint32_t>> post_order(const compact_graph &graph, std::uint32_t start,
                                                                  span<std::uint32_t> order RELOCO_LIFETIMEBOUND,
                                                                  span<std::uint32_t> memory) noexcept {
  const std::size_t count = graph.size();
  if (start >= count) {
    return reloco::unexpected(error::out_of_range);
  }
  if (order.size() < count || memory.size() / 2 < count) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  constexpr std::uint32_t unseen = UINT32_MAX;
  const span<std::uint32_t> from = memory.first(count); // the node from which each was reached; its own for the start
  const span<std::uint32_t> next = memory.subspan(count, count); // the edge of each that is to be followed next
  from.fill(unseen);
  next.fill(0);
  from[start] = start;
  std::size_t size = 0;
  for (std::uint32_t at = start;;) {
    const span<const std::uint32_t> edges = graph.edges_of(at);
    if (next[at] < edges.size()) {
      const std::uint32_t to = edges[next[at]++];
      if (from[to] == unseen) {
        from[to] = at;
        at = to;
      }
      continue;
    }
    order[size++] = at;
    if (at == start) {
      return span<const std::uint32_t>(order.first(size));
    }
    at = from[at];
  }
}
/** @brief The same from the last to the first: each node before those it leads to, except where an edge leads back. */
[[nodiscard]] inline result<span<const std::uint32_t>>
reverse_post_order(const compact_graph &graph, std::uint32_t start, span<std::uint32_t> order RELOCO_LIFETIMEBOUND,
                   span<std::uint32_t> memory) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const span<const std::uint32_t> all, post_order(graph, start, order, memory));
  const std::size_t size = all.size();
  for (std::size_t i = 0; i < size / 2; ++i) {
    const std::uint32_t other = order[size - 1 - i];
    order[size - 1 - i] = order[i];
    order[i] = other;
  }
  return span<const std::uint32_t>(order.first(size));
}

} // namespace reloco
