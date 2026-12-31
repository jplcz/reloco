// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/assignment.hpp>
#include <reloco/graph.hpp>
#include <reloco/max_flow.hpp>
#include <reloco/random.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

namespace {

using reloco::error;
using reloco::path_node;
using reloco::span;
using number = std::uint32_t;

struct edge {
  number from;
  number to;
  std::uint64_t length;
};
struct lengths_of {
  const std::vector<edge> &all;
  template <typename Visit> void operator()(number node, Visit &&visit) const noexcept {
    for (const edge &e : all) {
      if (e.from == node) {
        visit(e.to, e.length);
      }
    }
  }
};
struct edges_of {
  const std::vector<edge> &all;
  template <typename Visit> void operator()(number node, Visit &&visit) const noexcept {
    for (const edge &e : all) {
      if (e.from == node) {
        visit(e.to);
      }
    }
  }
};
template <typename T> span<T> room(std::vector<T> &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
template <typename T> std::vector<number> list(const T &s) {
  std::vector<number> out;
  for (const number n : s) {
    out.push_back(n);
  }
  return out;
}

TEST(Graph, TopologicalSort) {
  const std::vector<edge> all{{3, 1, 0}, {1, 0, 0}, {3, 0, 0}, {2, 1, 0}, {2, 1, 0}};
  std::vector<number> order(5);
  std::vector<number> memory(5);
  const auto sorted = reloco::topological_sort(5, edges_of{all}, room(order), room(memory));
  ASSERT_TRUE(sorted);
  EXPECT_EQ(list(*sorted), (std::vector<number>{2, 3, 4, 1, 0}));
  EXPECT_TRUE(reloco::topological_sort(0, edges_of{all}, {}, {}));
  EXPECT_EQ(reloco::topological_sort(6, edges_of{all}, room(order), room(memory)).error(), error::capacity_exceeded);
}

TEST(Graph, TopologicalSortOfACircle) {
  const std::vector<edge> all{{0, 1, 0}, {1, 2, 0}, {2, 1, 0}};
  std::vector<number> order(3);
  std::vector<number> memory(3);
  EXPECT_EQ(reloco::topological_sort(3, edges_of{all}, room(order), room(memory)).error(), error::invalid_state);
  EXPECT_EQ(order.at(0), 0U);
  const std::vector<edge> self{{0, 0, 0}};
  EXPECT_EQ(reloco::topological_sort(1, edges_of{self}, room(order), room(memory)).error(), error::invalid_state);
  const std::vector<edge> away{{0, 7, 0}};
  EXPECT_EQ(reloco::topological_sort(3, edges_of{away}, room(order), room(memory)).error(), error::out_of_range);
}

TEST(Graph, ShortestPaths) {
  const std::vector<edge> all{{0, 1, 7}, {0, 2, 2}, {2, 1, 3}, {1, 3, 1}, {2, 3, 9}, {3, 0, 0}};
  std::vector<path_node> memory(5);
  const auto t = reloco::shortest_paths(5, lengths_of{all}, 0, room(memory));
  ASSERT_TRUE(t);
  EXPECT_EQ(t->distance(3), 6U);
  EXPECT_EQ(t->distance(0), 0U);
  EXPECT_FALSE(t->distance(4).has_value());
  EXPECT_FALSE(t->distance(5).has_value());
  EXPECT_EQ(t->previous(1), 2U);
  EXPECT_FALSE(t->previous(0).has_value());
  reloco::array<number, 4> way{};
  const auto p = t->path_to(3, way.as_span());
  ASSERT_TRUE(p);
  EXPECT_EQ(list(*p), (std::vector<number>{0, 2, 1, 3}));
  EXPECT_EQ(t->path_to(3, way.as_span().first(3)).error(), error::capacity_exceeded);
  EXPECT_EQ(t->path_to(4, way.as_span()).error(), error::not_found);
  const auto itself = t->path_to(0, way.as_span());
  ASSERT_TRUE(itself);
  EXPECT_EQ(itself->size(), 1U);

  EXPECT_EQ(reloco::shortest_paths(5, lengths_of{all}, 5, room(memory)).error(), error::out_of_range);
  EXPECT_EQ(reloco::shortest_paths(6, lengths_of{all}, 0, room(memory)).error(), error::capacity_exceeded);
  EXPECT_EQ(reloco::shortest_paths(2, lengths_of{all}, 0, room(memory)).error(), error::out_of_range);
  const std::vector<edge> apart{{0, 1, ~std::uint64_t{0}}, {1, 2, 1}};
  EXPECT_EQ(reloco::shortest_paths(3, lengths_of{apart}, 0, room(memory)).error(), error::integer_overflow);
}

// Against the simplest algorithms there are.
TEST(Graph, Random) {
  std::mt19937 random(1);
  auto below = [&random](unsigned n) { return static_cast<number>(random() % n); };
  for (int round = 0; round < 300; ++round) {
    const number count = 1 + below(24) % 24;
    std::vector<edge> all;
    for (number i = below(80); i != 0; --i) {
      all.push_back({below(count), below(count), below(20)});
    }
    constexpr std::uint64_t apart = 1'000'000;
    std::vector<std::uint64_t> best(count, apart);
    best.at(0) = 0;
    std::vector<number> group(count);
    for (number n = 0; n < count; ++n) {
      group.at(n) = n;
    }
    for (number i = 0; i <= count; ++i) {
      for (const edge &e : all) {
        best.at(e.to) = std::min(best.at(e.to), best.at(e.from) + e.length);
        const number least = std::min(group.at(e.from), group.at(e.to));
        group.at(e.from) = group.at(e.to) = least;
      }
    }
    for (number i = 0; i <= count; ++i) { // the groups again, until nothing changes
      for (const edge &e : all) {
        const number least = std::min(group.at(e.from), group.at(e.to));
        group.at(e.from) = group.at(e.to) = least;
      }
    }
    std::vector<path_node> memory(count);
    const auto t = reloco::shortest_paths(count, lengths_of{all}, 0, room(memory));
    ASSERT_TRUE(t);
    for (number n = 0; n < count; ++n) {
      EXPECT_EQ(t->distance(n).value_or(apart), std::min(best.at(n), apart));
    }

    std::vector<number> parents(count);
    reloco::union_find groups(room(parents));
    for (const edge &e : all) {
      const bool two = !groups.same(e.from, e.to);
      EXPECT_EQ(groups.unite(e.from, e.to), two);
    }
    std::size_t different = 0;
    for (number a = 0; a < count; ++a) {
      std::size_t together = 0;
      for (number b = 0; b < count; ++b) {
        EXPECT_EQ(groups.same(a, b), group.at(a) == group.at(b));
        together += group.at(a) == group.at(b) ? 1U : 0U;
      }
      EXPECT_EQ(groups.size_of(a), together);
      different += group.at(a) == a ? 1U : 0U;
    }
    EXPECT_EQ(groups.groups(), different);

    std::vector<number> order(count);
    std::vector<number> waiting(count);
    const auto sorted = reloco::topological_sort(count, edges_of{all}, room(order), room(waiting));
    std::vector<std::vector<bool>> leads(count, std::vector<bool>(count));
    for (const edge &e : all) {
      leads.at(e.from).at(e.to) = true;
    }
    for (number k = 0; k < count; ++k) {
      for (number a = 0; a < count; ++a) {
        for (number b = 0; b < count; ++b) {
          leads.at(a).at(b) = leads.at(a).at(b) || (leads.at(a).at(k) && leads.at(k).at(b));
        }
      }
    }
    bool circle = false;
    for (number n = 0; n < count; ++n) {
      circle = circle || leads.at(n).at(n);
    }
    ASSERT_EQ(sorted.has_value(), !circle);
    if (sorted) {
      std::vector<std::size_t> place(count);
      std::size_t at = 0;
      for (const number n : *sorted) {
        place.at(n) = at++;
      }
      for (const edge &e : all) {
        EXPECT_LT(place.at(e.from), place.at(e.to));
      }
    }
  }
}

/** @brief A map of cells, of which some are walls: from each to its four neighbours. */
struct cells {
  std::size_t width;
  std::vector<char> walls;
  template <typename Visit> void operator()(number node, Visit &&visit) const noexcept {
    const std::size_t x = node % width;
    const std::size_t y = node / width;
    const auto go = [&](bool there, std::size_t to) {
      if (there && to < walls.size() && walls.at(to) == 0) {
        visit(static_cast<number>(to), to % 3 == 0 ? std::uint64_t{1} : std::uint64_t{2});
      }
    };
    const std::size_t from = node;
    go(x > 0, from - 1);
    go(x < width - 1, from + 1);
    go(y > 0, from - width);
    go(width < walls.size() - from, from + width);
  }
};

TEST(Graph, ShortestPathToOne) {
  reloco::xoshiro256ss random(5);
  std::vector<path_node> all(400);
  std::vector<path_node> few(400);
  std::vector<number> way(400);
  for (int i = 0; i < 400; ++i) {
    cells map{20, std::vector<char>(400)};
    for (char &w : map.walls) {
      w = random.next() % 3 == 0 ? 1 : 0;
    }
    const auto start = static_cast<number>(random.next() % 400);
    const auto goal = static_cast<number>(random.next() % 400);
    const auto estimate = [goal](number node) noexcept -> std::uint64_t {
      const auto apart = [](number a, number b) noexcept { return a > b ? a - b : b - a; };
      return std::uint64_t{apart(node % 20U, goal % 20U)} + apart(node / 20U, goal / 20U);
    };
    const auto known = reloco::shortest_paths(400, map, start, room(all));
    const auto one = reloco::shortest_path_to(400, map, start, goal, estimate, room(few));
    ASSERT_TRUE(known);
    const auto expected = known->distance(goal);
    ASSERT_EQ(one.has_value(), expected.has_value());
    if (!one) {
      EXPECT_EQ(one.error(), error::not_found);
      continue;
    }
    ASSERT_EQ(one->distance(goal).value_or(0), *expected);
    const auto path = one->path_to(goal, room(way));
    ASSERT_TRUE(path);
    std::uint64_t length = 0;
    for (std::size_t k = 1; k < path->size(); ++k) {
      std::uint64_t step = 0;
      const number to = (*path)[k];
      map((*path)[k - 1], [&step, to](number n, std::uint64_t l) noexcept { step = n == to ? l : step; });
      ASSERT_NE(step, 0U);
      length += step;
      ASSERT_EQ(one->distance(to).value_or(0), length);
    }
    ASSERT_EQ(length, *expected);
  }
}

TEST(Graph, SpanningForest) {
  reloco::xoshiro256ss random(6);
  for (int i = 0; i < 3000; ++i) {
    const std::size_t n = 1 + random.next() % 9;
    std::vector<reloco::graph_edge> edges(random.next() % 20);
    for (reloco::graph_edge &e : edges) {
      e = {static_cast<number>(random.next() % n), static_cast<number>(random.next() % n), random.next() % 10};
    }
    // Slowly: from a node of each group on, always the shortest edge to one that is not connected yet.
    std::vector<char> in(n);
    std::uint64_t expected = 0;
    std::size_t steps = 0;
    for (std::size_t start = 0; start < n; ++start) {
      if (in.at(start) != 0) {
        continue;
      }
      in.at(start) = 1;
      for (;;) {
        std::size_t best = edges.size();
        for (std::size_t k = 0; k < edges.size(); ++k) {
          const reloco::graph_edge &e = edges.at(k);
          best = in.at(e.from) != in.at(e.to) && (best == edges.size() || e.length < edges.at(best).length) ? k : best;
        }
        if (best == edges.size()) {
          break;
        }
        in.at(edges.at(best).from) = 1;
        in.at(edges.at(best).to) = 1;
        expected += edges.at(best).length;
        ++steps;
      }
    }
    std::vector<number> memory(n);
    const auto tree = reloco::spanning_forest(n, room(edges), room(memory));
    ASSERT_TRUE(tree);
    ASSERT_EQ(tree->size(), steps);
    std::uint64_t length = 0;
    for (const reloco::graph_edge &e : *tree) {
      length += e.length;
    }
    ASSERT_EQ(length, expected);
  }
}

TEST(Graph, Colors) {
  reloco::xoshiro256ss random(7);
  for (int i = 0; i < 3000; ++i) {
    const std::size_t n = random.next() % 30;
    const bool tree = random.next() % 4 == 0;
    std::vector<edge> all;
    const std::size_t size = tree ? n : random.next() % 100;
    for (std::size_t k = 0; k < size && n != 0; ++k) {
      const auto a = static_cast<number>(tree ? k : random.next() % n);
      const auto b = static_cast<number>(random.next() % (tree ? std::max<std::size_t>(k, 1) : n));
      all.push_back({a, b, 0});
      all.push_back({b, a, 0});
    }
    std::vector<number> colors(n);
    std::vector<number> memory(4 * n);
    const auto used = reloco::color_graph(n, edges_of{all}, room(colors), room(memory));
    ASSERT_TRUE(used);
    std::vector<std::size_t> degree(n);
    for (const edge &e : all) {
      ASSERT_TRUE(e.from == e.to || colors.at(e.from) != colors.at(e.to));
      ++degree.at(e.from);
    }
    std::size_t most = 0;
    for (const std::size_t d : degree) {
      most = std::max(most, d + 1);
    }
    ASSERT_LE(*used, tree ? std::min<std::size_t>(n, 2) : most);
    for (const number c : colors) {
      ASSERT_LT(c, *used);
    }
  }
}

TEST(Graph, MaxFlow) {
  reloco::xoshiro256ss random(8);
  for (int i = 0; i < 5000; ++i) {
    const std::size_t n = 2 + random.next() % 7;
    std::vector<reloco::flow_edge> edges(random.next() % 25);
    for (reloco::flow_edge &e : edges) {
      e = {static_cast<number>(random.next() % n), static_cast<number>(random.next() % n), random.next() % 20, 99};
    }
    const auto source = static_cast<number>(random.next() % n);
    const auto sink = static_cast<number>((source + 1 + random.next() % (n - 1)) % n);
    std::vector<number> memory(reloco::max_flow_memory_for(n, edges.size()));
    const auto flow = reloco::max_flow(n, room(edges), source, sink, room(memory));
    ASSERT_TRUE(flow);
    // No cut of all there are lets less through.
    std::uint64_t least = ~std::uint64_t{0};
    for (unsigned side = 0; side < (1U << n); ++side) {
      if ((side >> source & 1U) == 0 || (side >> sink & 1U) != 0) {
        continue;
      }
      std::uint64_t cut = 0;
      for (const reloco::flow_edge &e : edges) {
        cut += (side >> e.from & 1U) != 0 && (side >> e.to & 1U) == 0 ? e.capacity : 0;
      }
      least = std::min(least, cut);
    }
    ASSERT_EQ(flow->total(), least);
    std::vector<std::uint64_t> in(n);
    std::vector<std::uint64_t> out(n);
    std::uint64_t cut = 0;
    for (const reloco::flow_edge &e : edges) {
      ASSERT_LE(e.flow, e.capacity);
      out.at(e.from) += e.flow;
      in.at(e.to) += e.flow;
      cut += flow->is_before_cut(e.from) && !flow->is_before_cut(e.to) ? e.capacity : 0;
    }
    ASSERT_EQ(cut, least);
    ASSERT_TRUE(flow->is_before_cut(source) && !flow->is_before_cut(sink));
    for (std::size_t k = 0; k < n; ++k) {
      ASSERT_TRUE(k == source || k == sink || in.at(k) == out.at(k));
    }
    ASSERT_EQ(out.at(source) - in.at(source), least);
  }
  std::vector<number> memory(100);
  reloco::array<reloco::flow_edge, 2> edges{{{0, 1, ~std::uint64_t{0}}, {0, 1, 1}}};
  EXPECT_EQ(reloco::max_flow(2, edges.as_span(), 0, 1, room(memory)).error(), error::integer_overflow);
  EXPECT_EQ(reloco::max_flow(2, edges.as_span(), 0, 0, room(memory)).error(), error::invalid_argument);
  EXPECT_EQ(reloco::max_flow(1, edges.as_span(), 0, 1, room(memory)).error(), error::out_of_range);
  EXPECT_EQ(reloco::max_flow(2, edges.as_span(), 0, 1, room(memory).first(11)).error(), error::capacity_exceeded);
}

TEST(Graph, Assignment) {
  reloco::xoshiro256ss random(9);
  std::vector<reloco::assignment_node> memory(8);
  std::vector<number> column_of(8);
  for (int i = 0; i < 3000; ++i) {
    const std::size_t columns = random.next() % 7;
    const std::size_t rows = random.next() % (columns + 1);
    std::vector<std::int32_t> costs(rows * columns);
    const bool extreme = i % 10 == 0;
    for (std::int32_t &c : costs) {
      c = static_cast<std::int32_t>(random.next() % 41) - 20;
      c = !extreme ? c : c < 0 ? std::numeric_limits<std::int32_t>::min() : std::numeric_limits<std::int32_t>::max();
    }
    const auto cost = [&costs, columns](std::size_t r, std::size_t c) noexcept { return costs.at(r * columns + c); };
    const auto total = reloco::assign(rows, columns, cost, room(column_of), room(memory));
    ASSERT_TRUE(total);
    std::vector<std::size_t> order(columns);
    for (std::size_t k = 0; k < columns; ++k) {
      order.at(k) = k;
    }
    std::int64_t least = std::numeric_limits<std::int64_t>::max();
    do {
      std::int64_t sum = 0;
      for (std::size_t r = 0; r < rows; ++r) {
        sum += cost(r, order.at(r));
      }
      least = std::min(least, sum);
    } while (std::next_permutation(order.begin(), order.end()));
    ASSERT_EQ(*total, least);
    std::int64_t sum = 0;
    std::vector<char> taken(columns);
    for (std::size_t r = 0; r < rows; ++r) {
      ASSERT_EQ(taken.at(column_of.at(r)), 0);
      taken.at(column_of.at(r)) = 1;
      sum += cost(r, column_of.at(r));
    }
    ASSERT_EQ(sum, least);
  }
  const auto free = [](std::size_t, std::size_t) noexcept { return 0; };
  EXPECT_EQ(reloco::assign(3, 2, free, room(column_of), room(memory)).error(), error::invalid_argument);
  EXPECT_EQ(reloco::assign(3, 8, free, room(column_of), room(memory)).error(), error::capacity_exceeded);
}

} // namespace
