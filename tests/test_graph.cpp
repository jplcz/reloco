// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/graph.hpp>

#include <algorithm>
#include <cstdint>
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
  const std::vector<edge> far{{0, 1, ~std::uint64_t{0}}, {1, 2, 1}};
  EXPECT_EQ(reloco::shortest_paths(3, lengths_of{far}, 0, room(memory)).error(), error::integer_overflow);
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
    constexpr std::uint64_t far = 1'000'000;
    std::vector<std::uint64_t> best(count, far);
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
      EXPECT_EQ(t->distance(n).value_or(far), std::min(best.at(n), far));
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

} // namespace
