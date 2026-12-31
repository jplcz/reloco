// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// bit_matrix.hpp: relations, and what follows from them.

#include <gtest/gtest.h>

#include <reloco/bit_matrix.hpp>
#include <reloco/error.hpp>
#include <reloco/random.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

using reloco::error;
using numbers = std::vector<std::uint32_t>;

struct edge_list {
  std::vector<numbers> of;
};

TEST(BitMatrix, RowsAndColumns) {
  reloco::bit_matrix m;
  ASSERT_TRUE(m.try_resize(3, 100));
  EXPECT_TRUE(m.insert(1, 99));
  EXPECT_FALSE(m.insert(1, 99));
  m.set(1, 0);
  m.set(2, 64);
  EXPECT_FALSE(m.test(0, 99));
  EXPECT_TRUE(m.unite_rows(0, 1));
  EXPECT_FALSE(m.unite_rows(0, 1));
  EXPECT_FALSE(m.unite_rows(0, 0));
  numbers columns;
  for (const std::size_t c : m.ones(0)) {
    columns.push_back(static_cast<std::uint32_t>(c));
  }
  EXPECT_EQ(columns, (numbers{0, 99}));
  m.reset(0, 0);
  EXPECT_EQ(m.count(0), 1U);
  m.reset_row(0);
  EXPECT_EQ(m.count(0), 0U);
  EXPECT_EQ(m.count(1), 2U);
  EXPECT_EQ(m.try_resize(SIZE_MAX, 1000).error(), error::capacity_exceeded);
  EXPECT_EQ(m.rows(), 3U);
}
TEST(BitMatrix, ClosedOverOthers) {
  reloco::xoshiro256ss random(4);
  for (int round = 0; round < 50; ++round) {
    const std::size_t n = 1 + static_cast<std::size_t>(reloco::uniform_below(random, 90));
    edge_list edges;
    edges.of.resize(n);
    reloco::bit_matrix m;
    ASSERT_TRUE(m.try_resize(n, n));
    for (std::size_t i = 0; i < 100; ++i) {
      const auto a = static_cast<std::uint32_t>(reloco::uniform_below(random, n));
      const auto b = static_cast<std::uint32_t>(reloco::uniform_below(random, n));
      edges.of.at(a).push_back(b);
      m.set(a, b);
    }
    m.close();
    for (std::uint32_t from = 0; from < n; ++from) { // compared with a search from each node
      std::vector<bool> seen(n);
      std::vector<std::uint32_t> todo(edges.of.at(from));
      while (!todo.empty()) {
        const std::uint32_t at = todo.at(todo.size() - 1);
        todo.resize(todo.size() - 1);
        if (!seen.at(at)) {
          seen.at(at) = true;
          for (const std::uint32_t to : edges.of.at(at)) {
            todo.push_back(to);
          }
        }
      }
      for (std::uint32_t to = 0; to < n; ++to) {
        ASSERT_EQ(m.test(from, to), seen.at(to));
      }
    }
  }
}

} // namespace
