// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file graph.hpp
 * @brief What depends on what, and the way there: an order in which everything comes after what it needs, the shortest
 * paths, the cheapest way to connect all, colours for neighbours, and which things belong together. In memory of the
 * caller, without recursion.
 *
 * @code
 * // the edges are whatever you have: a function that calls visit(to), or visit(to, length), for each one of a node
 * const auto users = [&](std::uint32_t node, auto &&visit) noexcept { for (auto u : modules[node].users) visit(u); };
 * reloco::array<std::uint32_t, 64> order, waiting;
 * auto sorted = reloco::topological_sort(modules.size(), users, order.as_span(), waiting.as_span());
 *
 * reloco::array<reloco::path_node, 64> nodes;
 * auto known = reloco::shortest_paths(stations.size(), tracks, start, nodes.as_span());
 * auto way = known->path_to(goal, room);                    // result: the nodes from start to goal
 *
 * auto one = reloco::shortest_path_to(cells, tracks, start, goal, straight_line, nodes.as_span());    // A*: only as
 * far
 *                                                                                                   // as is needed
 * auto tree = reloco::spanning_forest(cells, cables.as_span(), parents.as_span());    // the shortest that connect all
 * auto colors = reloco::color_graph(cells, conflicts, color_of, memory);              // no two neighbours alike
 *
 * reloco::array<std::uint32_t, 64> parents;
 * reloco::union_find groups(parents.as_span());             // 64 groups of one
 * groups.unite(3, 5);
 * groups.same(5, 3);                                        // true
 * @endcode
 *
 * Nodes are numbers from 0 on. An edge to a node that is not there ends the work with `out_of_range`.
 */

#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco {

/**
 * @brief Puts the @p count nodes in an order in which each edge goes from an earlier one to a later one, such as from a
 * module to its users. `invalid_state` if there is none, as some edges go in a circle; @p order then begins with all
 * nodes that none of these lead to. `capacity_exceeded` if @p order or @p memory has room for fewer than @p count.
 *
 * It asks for the edges of each node twice, by `edges(node, visit)`, in time proportional to nodes and edges. The order
 * only depends on the numbers and the order of the edges.
 */
template <typename Edges>
[[nodiscard]] result<span<const std::uint32_t>> topological_sort(std::size_t count, const Edges &edges,
                                                                 span<std::uint32_t> order RELOCO_LIFETIMEBOUND,
                                                                 span<std::uint32_t> memory) noexcept {
  if (order.size() < count || memory.size() < count) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const span<std::uint32_t> waits_for = memory.first(count);
  waits_for.fill(0);
  bool ok = true;
  for (std::size_t n = 0; n < count; ++n) {
    edges(static_cast<std::uint32_t>(n), [&](std::uint32_t to) noexcept {
      ok = ok && to < count;
      if (ok) {
        ++waits_for[to];
      }
    });
  }
  if (!ok) {
    return reloco::unexpected(error::out_of_range);
  }
  std::size_t size = 0; // of what is in order; the nodes from `done` on wait for their edges to be taken away
  for (std::size_t n = 0; n < count; ++n) {
    if (waits_for[n] == 0) {
      order[size++] = static_cast<std::uint32_t>(n);
    }
  }
  for (std::size_t done = 0; done < size; ++done) {
    edges(order[done], [&](std::uint32_t to) noexcept {
      if (to < count && waits_for[to] != 0 && --waits_for[to] == 0 && size < count) {
        order[size++] = to;
      }
    });
  }
  if (size != count) {
    return reloco::unexpected(error::invalid_state);
  }
  return span<const std::uint32_t>(order.first(count));
}

/** @brief What `shortest_paths` keeps for each node. */
struct path_node {
  std::uint64_t distance;
  std::uint32_t previous;
  std::uint32_t place; ///< Of this node in the heap, or `none`.
  std::uint32_t heap;  ///< The heap itself is spread over all nodes.
  static constexpr std::uint32_t none = ~std::uint32_t{0};
};

/** @brief The shortest ways from one node to the others. */
class RELOCO_POINTER path_table {
public:
  /** @brief The length of the way to @p node; none if there is no way. */
  [[nodiscard]] optional<std::uint64_t> distance(std::uint32_t node) const noexcept {
    return reached(node) ? optional<std::uint64_t>(nodes_[node].distance) : optional<std::uint64_t>();
  }
  /** @brief The node before @p node on the way; none for the start, and if there is no way. */
  [[nodiscard]] optional<std::uint32_t> previous(std::uint32_t node) const noexcept {
    return reached(node) && nodes_[node].previous != node ? optional<std::uint32_t>(nodes_[node].previous)
                                                          : optional<std::uint32_t>();
  }
  /** @brief The nodes on the way to @p node, with the start and itself, in @p room. `not_found` if there is no way,
   * `capacity_exceeded` if it is too long. */
  [[nodiscard]] result<span<const std::uint32_t>>
  path_to(std::uint32_t node, span<std::uint32_t> room RELOCO_LIFETIMEBOUND) const noexcept {
    if (!reached(node)) {
      return reloco::unexpected(error::not_found);
    }
    std::size_t n = 0;
    for (std::uint32_t at = node;; at = nodes_[at].previous) {
      if (n == room.size()) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      room[n++] = at;
      if (nodes_[at].previous == at) {
        break;
      }
    }
    for (std::size_t i = 0; i < n / 2; ++i) {
      const std::uint32_t other = room[n - 1 - i];
      room[n - 1 - i] = room[i];
      room[i] = other;
    }
    return span<const std::uint32_t>(room.first(n));
  }

private:
  template <typename Edges>
  friend result<path_table> shortest_paths(std::size_t, const Edges &, std::uint32_t, span<path_node>) noexcept;
  template <typename Edges, typename Estimate>
  friend result<path_table> shortest_path_to(std::size_t, const Edges &, std::uint32_t, std::uint32_t, const Estimate &,
                                             span<path_node>) noexcept;
  explicit path_table(span<const path_node> nodes RELOCO_LIFETIMEBOUND) noexcept : nodes_(nodes) {}
  [[nodiscard]] bool reached(std::uint32_t node) const noexcept {
    return node < nodes_.size() && nodes_[node].previous != path_node::none;
  }
  span<const path_node> nodes_;
};

namespace detail::graph {

/** @brief A binary heap of nodes, the nearest first, which knows where each one is. */
class RELOCO_POINTER path_heap {
public:
  explicit path_heap(span<path_node> nodes RELOCO_LIFETIMEBOUND) noexcept : nodes_(nodes) {}
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
  /** @brief Adds a node, or moves it after its distance became less. */
  void push(std::uint32_t node) noexcept {
    if (nodes_[node].place == path_node::none) {
      const std::size_t last = size_++;
      put(last, node);
    }
    std::size_t at = nodes_[node].place;
    for (; at != 0 && distance((at - 1) / 2) > nodes_[node].distance; at = (at - 1) / 2) {
      put(at, nodes_[(at - 1) / 2].heap);
    }
    put(at, node);
  }
  [[nodiscard]] std::uint32_t pop() noexcept {
    const std::uint32_t first = nodes_[0].heap;
    nodes_[first].place = path_node::none;
    --size_;
    if (size_ != 0) {
      const std::uint32_t last = nodes_[size_].heap;
      std::size_t at = 0;
      for (;;) {
        std::size_t child = 2 * at + 1;
        child += child + 1 < size_ && distance(child + 1) < distance(child) ? 1U : 0U;
        if (child >= size_ || distance(child) >= nodes_[last].distance) {
          break;
        }
        put(at, nodes_[child].heap);
        at = child;
      }
      put(at, last);
    }
    return first;
  }

private:
  [[nodiscard]] std::uint64_t distance(std::size_t place) const noexcept { return nodes_[nodes_[place].heap].distance; }
  void put(std::size_t place, std::uint32_t node) noexcept {
    nodes_[place].heap = node;
    nodes_[node].place = static_cast<std::uint32_t>(place);
  }
  span<path_node> nodes_;
  std::size_t size_{0};
};

} // namespace detail::graph

/**
 * @brief The shortest ways from @p start to all nodes (Dijkstra's algorithm). `edges(node, visit)` calls
 * `visit(to, length)`, with lengths that are not negative; for the way with the fewest edges, 1 for each.
 *
 * @p memory has room for @p count nodes, or it fails with `capacity_exceeded`. `integer_overflow` if a way is longer
 * than 64 bits can say.
 */
template <typename Edges>
[[nodiscard]] result<path_table> shortest_paths(std::size_t count, const Edges &edges, std::uint32_t start,
                                                span<path_node> memory RELOCO_LIFETIMEBOUND) noexcept {
  if (memory.size() < count || count >= path_node::none) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  if (start >= count) {
    return reloco::unexpected(error::out_of_range);
  }
  const span<path_node> nodes = memory.first(count);
  nodes.fill(path_node{0, path_node::none, path_node::none, 0});
  nodes[start].previous = start;
  detail::graph::path_heap heap(nodes);
  heap.push(start);
  error wrong{};
  while (!heap.empty() && wrong == error{}) {
    const std::uint32_t from = heap.pop();
    const std::uint64_t so_far = nodes[from].distance;
    edges(from, [&](std::uint32_t to, std::uint64_t length) noexcept {
      if (to >= count || length > ~std::uint64_t{0} - so_far) {
        wrong = to >= count ? error::out_of_range : error::integer_overflow;
        return;
      }
      path_node &node = nodes[to];
      if (node.previous == path_node::none || so_far + length < node.distance) {
        node.distance = so_far + length;
        node.previous = from;
        heap.push(to);
      }
    });
  }
  if (wrong != error{}) {
    return reloco::unexpected(wrong);
  }
  return path_table(nodes);
}

/**
 * @brief The shortest way from @p start to @p goal only (A*). `estimate(node)` says how far it is at least from there
 * to the goal, such as the straight line on a map: the better it is, the fewer nodes are looked at. It must never say
 * more than is true; one that always says 0 is right, too. `not_found` if there is no way.
 *
 * In the table only the way to @p goal, and the nodes on it, are sure to be the shortest.
 */
template <typename Edges, typename Estimate>
[[nodiscard]] result<path_table> shortest_path_to(std::size_t count, const Edges &edges, std::uint32_t start,
                                                  std::uint32_t goal, const Estimate &estimate,
                                                  span<path_node> memory RELOCO_LIFETIMEBOUND) noexcept {
  if (memory.size() < count || count >= path_node::none) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  if (start >= count || goal >= count) {
    return reloco::unexpected(error::out_of_range);
  }
  const span<path_node> nodes = memory.first(count);
  nodes.fill(path_node{0, path_node::none, path_node::none, 0});
  // As long as it works, `distance` is that from the start plus the estimate: the heap is ordered by it.
  const auto left = [&estimate](std::uint32_t node) noexcept -> std::uint64_t { return estimate(node); };
  nodes[start].previous = start;
  nodes[start].distance = left(start);
  detail::graph::path_heap heap(nodes);
  heap.push(start);
  error wrong = error::not_found;
  while (!heap.empty() && wrong == error::not_found) {
    const std::uint32_t from = heap.pop();
    if (from == goal) {
      wrong = error{};
      break;
    }
    const std::uint64_t so_far = nodes[from].distance - left(from);
    edges(from, [&](std::uint32_t to, std::uint64_t length) noexcept {
      if (to >= count) {
        wrong = error::out_of_range;
        return;
      }
      const std::uint64_t more = left(to);
      if (length > ~std::uint64_t{0} - so_far) {
        wrong = error::integer_overflow;
        return;
      }
      const std::uint64_t here = so_far + length;
      if (more > ~std::uint64_t{0} - here) {
        wrong = error::integer_overflow;
        return;
      }
      const std::uint64_t whole = here + more;
      path_node &node = nodes[to];
      if (node.previous == path_node::none || whole < node.distance) {
        node.distance = whole;
        node.previous = from;
        heap.push(to);
      }
    });
  }
  if (wrong != error{}) {
    return reloco::unexpected(wrong);
  }
  for (std::size_t n = 0; n < count; ++n) {
    if (nodes[n].previous != path_node::none) {
      nodes[n].distance -= left(static_cast<std::uint32_t>(n));
    }
  }
  return path_table(nodes);
}

/** @brief Groups that only ever grow together: which nodes are connected (disjoint sets). Practically constant time.
 */
class RELOCO_POINTER union_find {
public:
  /** @brief As many groups of one as @p memory has numbers, fewer than 2^31. */
  explicit union_find(span<std::uint32_t> memory RELOCO_LIFETIMEBOUND) noexcept
      : parents_(memory), groups_(memory.size()) {
    RELOCO_ASSERT(memory.size() < root, "union_find: too many nodes");
    parents_.fill(root | 1U);
  }

  /** @brief Puts the groups of @p a and @p b together; whether they were two. Both less than `size()`. */
  bool unite(std::uint32_t a, std::uint32_t b) noexcept {
    std::uint32_t x = find(a);
    std::uint32_t y = find(b);
    if (x == y) {
      return false;
    }
    if (parents_[x] < parents_[y]) {
      std::swap(x, y);
    }
    parents_[x] += parents_[y] & ~root;
    parents_[y] = x;
    --groups_;
    return true;
  }
  /** @brief The node that stands for the group of @p node, until the group grows. */
  [[nodiscard]] std::uint32_t find(std::uint32_t node) noexcept {
    while ((parents_[node] & root) == 0) {
      const std::uint32_t up = parents_[node];
      if ((parents_[up] & root) != 0) {
        return up;
      }
      parents_[node] = parents_[up]; // the way is half as long next time
      node = parents_[node];
    }
    return node;
  }
  [[nodiscard]] bool same(std::uint32_t a, std::uint32_t b) noexcept { return find(a) == find(b); }
  /** @brief How many are in the group of @p node. */
  [[nodiscard]] std::size_t size_of(std::uint32_t node) noexcept {
    const std::uint32_t top = find(node);
    return parents_[top] & ~root;
  }
  /** @brief How many groups there are. */
  [[nodiscard]] std::size_t groups() const noexcept { return groups_; }
  [[nodiscard]] std::size_t size() const noexcept { return parents_.size(); }

private:
  static constexpr std::uint32_t root = 0x80000000U; // with the size of the group; else the number is the parent's
  span<std::uint32_t> parents_;
  std::size_t groups_;
};

/** @brief A connection of two nodes, in both directions. */
struct graph_edge {
  std::uint32_t from{0};
  std::uint32_t to{0};
  std::uint64_t length{0};
};

/**
 * @brief The shortest edges that together connect all that @p edges connect (a minimum spanning tree, by Kruskal): one
 * fewer than there are nodes, or one fewer for each further group that is not connected to the others. It sorts
 * @p edges, and moves these to its beginning. @p memory has a number for each node; `capacity_exceeded` if not.
 */
[[nodiscard]] inline result<span<const graph_edge>>
spanning_forest(std::size_t count, span<graph_edge> edges RELOCO_LIFETIMEBOUND, span<std::uint32_t> memory) noexcept {
  if (memory.size() < count || count >= 0x80000000U) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  for (const graph_edge &e : edges) {
    if (e.from >= count || e.to >= count) {
      return reloco::unexpected(error::out_of_range);
    }
  }
  edges.sort_by([](const graph_edge &a, const graph_edge &b) noexcept { return a.length < b.length; });
  union_find groups(memory.first(count));
  std::size_t taken = 0;
  for (std::size_t i = 0; i < edges.size() && groups.groups() > 1; ++i) {
    const graph_edge e = edges[i];
    if (groups.unite(e.from, e.to)) {
      edges[i] = edges[taken];
      edges[taken++] = e;
    }
  }
  return span<const graph_edge>(edges.first(taken));
}

/**
 * @brief Gives each node a colour, a number from 0 on, in @p colors, so that no edge connects two of the same, and
 * returns how many there are: registers for values that live at the same time, times for exams, channels for stations.
 * The fewest possible are too hard to find; these are few if each part of the graph has a node with few edges, as the
 * node with the fewest is always put off to the end. Never more than the most edges of one node plus 1.
 *
 * Each edge has to be there from both of its nodes. An edge from a node to itself does not count. @p memory has four
 * numbers for each node; `capacity_exceeded` if not. Time in proportion to nodes and edges.
 */
template <typename Edges>
[[nodiscard]] result<std::uint32_t> color_graph(std::size_t count, const Edges &edges, span<std::uint32_t> colors,
                                                span<std::uint32_t> memory) noexcept {
  if (colors.size() < count || memory.size() / 4U < count || count >= path_node::none) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const span<std::uint32_t> degree = memory.first(count);         // of a node, without those that are put off
  const span<std::uint32_t> order = memory.subspan(count, count); // the nodes by their degree
  const span<std::uint32_t> rest = memory.subspan(count).subspan(count);
  const span<std::uint32_t> place = rest.first(count);          // of a node in it
  const span<std::uint32_t> begin = rest.subspan(count, count); // of the nodes with a degree
  begin.fill(0);
  bool ok = true;
  for (std::size_t n = 0; n < count; ++n) {
    std::size_t size = 0;
    edges(static_cast<std::uint32_t>(n), [&](std::uint32_t to) noexcept {
      ok = ok && to < count;
      size += to != n && size + 1U < count ? 1U : 0U;
    });
    degree[n] = static_cast<std::uint32_t>(size);
    ++begin[size];
  }
  if (!ok) {
    return reloco::unexpected(error::out_of_range);
  }
  std::uint32_t before = 0;
  for (std::uint32_t &b : begin) {
    const std::uint32_t here = b;
    b = before;
    before += here;
  }
  for (std::size_t n = 0; n < count; ++n) {
    place[n] = begin[degree[n]]++;
    order[place[n]] = static_cast<std::uint32_t>(n);
  }
  for (std::size_t d = count; d > 1; --d) { // each has moved to the begin of the next
    begin[d - 1U] = begin[d - 2U];
  }
  if (count != 0) {
    begin[0] = 0;
  }
  // The first in `order` has the fewest neighbours among those behind it; then these have one fewer.
  for (std::size_t i = 0; i < count; ++i) {
    const std::uint32_t node = order[i];
    edges(node, [&](std::uint32_t to) noexcept {
      const std::uint32_t d = degree[to];
      if (d > degree[node]) { // it goes to the begin of its degree, which then begins behind it
        const std::uint32_t first = begin[d];
        const std::uint32_t other = order[first];
        order[place[to]] = other;
        place[other] = place[to];
        order[first] = to;
        place[to] = first;
        ++begin[d];
        --degree[to];
      }
    });
  }
  constexpr std::uint32_t none = ~std::uint32_t{0};
  const span<std::uint32_t> taken = degree; // by a neighbour of this node
  taken.fill(none);
  colors.first(count).fill(none);
  std::uint32_t most = 0;
  for (std::size_t i = count; i != 0; --i) {
    const std::uint32_t node = order[i - 1U];
    edges(node, [&](std::uint32_t to) noexcept {
      if (colors[to] != none) {
        taken[colors[to]] = node;
      }
    });
    std::uint32_t color = 0;
    while (taken[color] == node) {
      ++color;
    }
    colors[node] = color;
    most = most > color ? most : color + 1U;
  }
  return most;
}

} // namespace reloco
