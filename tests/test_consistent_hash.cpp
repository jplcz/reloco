// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/consistent_hash.hpp>
#include <reloco/random.hpp>

#include <cmath>
#include <cstdint>
#include <vector>

namespace {

using reloco::hash_node;
using reloco::span;

/** @brief The function as it is in the paper. */
std::uint32_t of_the_paper(std::uint64_t key, std::int32_t count) {
  std::int64_t b = -1;
  std::int64_t j = 0;
  while (j < count) {
    b = j;
    key = key * 2862933555777941757ULL + 1;
    j = static_cast<std::int64_t>(static_cast<double>(b + 1) *
                                  (static_cast<double>(1LL << 31) / static_cast<double>((key >> 33) + 1)));
  }
  return static_cast<std::uint32_t>(b);
}

TEST(ConsistentHash, JumpAsInThePaper) {
  reloco::xoshiro256ss random(1);
  for (int i = 0; i < 200000; ++i) {
    const std::uint64_t key = random.next();
    const auto count = static_cast<std::uint32_t>(1 + (random.next() >> 33U >> random.next() % 31U));
    const std::uint32_t at = reloco::jump_hash(key, count);
    ASSERT_LT(at, count);
    ASSERT_EQ(at, of_the_paper(key, static_cast<std::int32_t>(count)));
    const std::uint32_t more = reloco::jump_hash(key, count + 1);
    ASSERT_TRUE(more == at || more == count);
  }
  EXPECT_LT(reloco::jump_hash(5, ~std::uint32_t{0}), ~std::uint32_t{0});
}

TEST(ConsistentHash, LogarithmIsRight) {
  reloco::xoshiro256ss random(2);
  for (int i = 0; i < 100000; ++i) {
    const std::uint64_t v = random.next() >> random.next() % 64U | 1U;
    const double expected = 64.0 - std::log2(static_cast<double>(v));
    ASSERT_NEAR(static_cast<double>(reloco::detail::minus_log2(v)) / 33554432.0, expected, 1e-6) << v;
  }
}

TEST(ConsistentHash, SharesByWeight) {
  const std::vector<hash_node> nodes{{17, 1}, {4, 2}, {99, 0}, {1, 5}, {2, 1000}, {3, 992}};
  std::vector<int> times(nodes.size());
  for (std::uint64_t i = 0; i < 200000; ++i) {
    const auto at = reloco::pick_node(reloco::hash_one(i), nodes);
    ASSERT_TRUE(at);
    ++times.at(*at);
  }
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    const double expected = 200000.0 * nodes.at(i).weight / 2000;
    EXPECT_NEAR(times.at(i), expected, 5 * std::sqrt(expected) + 1) << i;
  }
}

TEST(ConsistentHash, OnlyThoseOfOneThatGoesMove) {
  std::vector<hash_node> nodes;
  for (std::uint64_t i = 0; i < 9; ++i) {
    nodes.push_back({i * 7, static_cast<std::uint32_t>(1 + i % 3)});
  }
  std::vector<hash_node> fewer;
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    if (i != 4) {
      fewer.push_back(nodes.at(i));
    }
  }
  std::vector<int> new_places(fewer.size());
  for (std::uint64_t i = 0; i < 20000; ++i) {
    const std::uint64_t key = reloco::hash_one(i);
    reloco::array<std::uint32_t, 3> best{};
    reloco::array<std::uint32_t, 20> all{};
    ASSERT_EQ(reloco::pick_nodes(key, nodes, best.as_span()), 3U);
    ASSERT_EQ(reloco::pick_nodes(key, nodes, all.as_span()), 9U);
    const auto at = reloco::pick_node(key, nodes);
    ASSERT_TRUE(at);
    ASSERT_EQ(*at, best[0]);
    std::uint32_t seen = 0;
    for (std::size_t k = 0; k < 9; ++k) {
      seen |= 1U << all[k];
      ASSERT_TRUE(k >= 3 || all[k] == best[k]);
    }
    ASSERT_EQ(seen, 0x1FFU);
    const auto after = reloco::pick_node(key, fewer);
    ASSERT_TRUE(after);
    const std::uint32_t expected = best[0] != 4 ? best[0] : best[1];
    ASSERT_EQ(fewer.at(*after).id, nodes.at(expected).id);
    new_places.at(*after) += best[0] == 4 ? 1 : 0;
  }
  for (const int n : new_places) {
    EXPECT_GT(n, 30); // the others take over from it together
  }
  EXPECT_FALSE(reloco::pick_node(1, span<const hash_node>()));
  const std::vector<hash_node> none{{1, 0}, {2, 0}};
  EXPECT_FALSE(reloco::pick_node(1, none));
  EXPECT_EQ(reloco::pick_nodes(1, nodes, span<std::uint32_t>()), 0U);
}

} // namespace
