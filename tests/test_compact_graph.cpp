// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// compact_graph.hpp: edges in two arrays, and orders of the nodes.

#include <gtest/gtest.h>

#include <reloco/compact_graph.hpp>
#include <reloco/error.hpp>
#include <reloco/graph.hpp>
#include <reloco/span.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
using numbers = std::vector<std::uint32_t>;

struct edge_list {
  std::vector<numbers> of;
  template <typename Visit> void operator()(std::uint32_t node, Visit &&visit) const noexcept {
    for (const std::uint32_t to : of.at(node)) {
      visit(to);
    }
  }
};
numbers to_vector(span<const std::uint32_t> s) {
  numbers v;
  for (const std::uint32_t n : s) {
    v.push_back(n);
  }
  return v;
}

TEST(CompactGraph, EdgesAndBack) {
  const edge_list edges{{{1, 2}, {3}, {3, 3}, {1}, {}}};
  reloco::compact_graph next;
  EXPECT_EQ(next.size(), 0U);
  ASSERT_TRUE(next.try_build(5, edges));
  EXPECT_EQ(next.size(), 5U);
  EXPECT_EQ(next.edges(), 6U);
  for (std::uint32_t n = 0; n < 5; ++n) {
    EXPECT_EQ(to_vector(next.edges_of(n)), edges.of.at(n));
  }
  reloco::compact_graph previous;
  ASSERT_TRUE(previous.try_build_reverse(next));
  EXPECT_EQ(to_vector(previous.edges_of(3)), (numbers{1, 2, 2}));
  EXPECT_EQ(to_vector(previous.edges_of(1)), (numbers{0, 3}));
  EXPECT_TRUE(previous.edges_of(0).empty());
  EXPECT_EQ(next.try_build(2, edge_list{{{1}, {2}}}).error(), error::out_of_range);
  EXPECT_EQ(next.size(), 0U);
  ASSERT_TRUE(next.try_build(0, edge_list{}));
}
TEST(CompactGraph, Orders) {
  reloco::compact_graph next;
  ASSERT_TRUE(next.try_build(6, edge_list{{{1, 2}, {3}, {3}, {1, 4}, {}, {0}}})); // 1 and 3 go in a circle
  numbers order(6);
  numbers memory(12);
  auto post = reloco::post_order(next, 0, order, memory);
  ASSERT_TRUE(post);
  EXPECT_EQ(to_vector(*post), (numbers{4, 3, 1, 2, 0})); // nothing leads to 5
  auto reverse = reloco::reverse_post_order(next, 0, order, memory);
  ASSERT_TRUE(reverse);
  EXPECT_EQ(to_vector(*reverse), (numbers{0, 2, 1, 3, 4}));
  numbers little(11);
  EXPECT_EQ(reloco::post_order(next, 0, order, little).error(), error::capacity_exceeded);
  EXPECT_EQ(reloco::post_order(next, 6, order, memory).error(), error::out_of_range);
}
TEST(CompactGraph, WithGraphHpp) {
  reloco::compact_graph next;
  ASSERT_TRUE(next.try_build(4, edge_list{{{}, {0}, {0, 1}, {2}}}));
  numbers order(4);
  numbers memory(4);
  const auto sorted = reloco::topological_sort(next.size(), next, order, memory);
  ASSERT_TRUE(sorted);
  EXPECT_EQ(to_vector(*sorted), (numbers{3, 2, 1, 0}));
}
TEST(CompactGraph, AVeryLongWay) {              // a recursive search would need much of the stack
  static constexpr std::uint32_t size = 300000; // static: MSVC wants a capture in a generic lambda otherwise
  reloco::compact_graph next;
  ASSERT_TRUE(next.try_build(size, [](std::uint32_t n, auto &&visit) noexcept {
    if (n < size - 1) {
      visit(n + 1);
    }
  }));
  numbers order(size);
  numbers memory(std::size_t{2} * size);
  const auto post = reloco::post_order(next, 0, order, memory);
  ASSERT_TRUE(post);
  EXPECT_EQ((*post)[0], size - 1);
}

} // namespace
