// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/sparse_set.hpp>

#include <cstdint>
#include <set>
#include <vector>

namespace {

template <typename Set> std::vector<std::uint32_t> members(const Set &set) {
  std::vector<std::uint32_t> out;
  for (const auto key : set)
    out.push_back(static_cast<std::uint32_t>(key));
  return out;
}

// reloco's result/optional refuse `*` on a temporary: bind first.
template <typename Set> bool inserted(Set &set, typename Set::index_type key) {
  const auto r = set.try_insert(key);
  EXPECT_TRUE(r.has_value());
  return r.has_value() && *r;
}

template <typename Set> std::size_t pos(const Set &set, typename Set::index_type key) {
  const auto p = set.position(key);
  EXPECT_TRUE(p.has_value());
  return p.has_value() ? *p : ~std::size_t{0};
}

} // namespace

TEST(SparseSetTest, InsertContainsAndInsertionOrder) {
  reloco::sparse_set<> set;
  EXPECT_TRUE(set.empty());
  EXPECT_TRUE(inserted(set, 7));
  EXPECT_TRUE(inserted(set, 3));
  EXPECT_TRUE(inserted(set, 100));
  EXPECT_FALSE(inserted(set, 3));
  EXPECT_EQ(3u, set.size());
  EXPECT_TRUE(set.contains(7));
  EXPECT_TRUE(set.contains(100));
  EXPECT_FALSE(set.contains(4));
  EXPECT_FALSE(set.contains(1000000));
  EXPECT_EQ((std::vector<std::uint32_t>{7, 3, 100}), members(set));
  EXPECT_EQ(1u, pos(set, 3));
  EXPECT_FALSE(set.position(5).has_value());
}

TEST(SparseSetTest, EraseSwapsLastIntoHole) {
  reloco::sparse_set<> set;
  for (std::uint32_t k : {5u, 1u, 9u, 2u})
    ASSERT_TRUE(set.try_insert(k).has_value());
  const auto moved = set.erase(1);
  ASSERT_TRUE(moved.has_value());
  EXPECT_EQ(1u, moved->to);
  EXPECT_EQ(3u, moved->from);
  EXPECT_EQ((std::vector<std::uint32_t>{5, 2, 9}), members(set));
  EXPECT_FALSE(set.contains(1));
  EXPECT_EQ(1u, pos(set, 2));
  const auto last = set.erase(9);
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last->to, last->from);
  EXPECT_FALSE(set.erase(9).has_value());
  EXPECT_EQ((std::vector<std::uint32_t>{5, 2}), members(set));
}

TEST(SparseSetTest, ClearIsConstantTimeAndReusable) {
  reloco::sparse_set<> set;
  ASSERT_TRUE(set.try_reserve(4, 16).has_value());
  for (std::uint32_t k = 0; k < 10; ++k)
    ASSERT_TRUE(set.try_insert(k).has_value());
  set.clear();
  EXPECT_TRUE(set.empty());
  for (std::uint32_t k = 0; k < 10; ++k)
    EXPECT_FALSE(set.contains(k));
  EXPECT_TRUE(inserted(set, 4));
  EXPECT_EQ((std::vector<std::uint32_t>{4}), members(set));
}

TEST(SparseSetTest, MatchesReferenceSetUnderRandomOperations) {
  reloco::sparse_set<std::uint16_t> set;
  std::set<std::uint16_t> reference;
  std::uint32_t state = 12345;
  for (int i = 0; i < 20000; ++i) {
    state = state * 1664525u + 1013904223u;
    const auto key = static_cast<std::uint16_t>((state >> 8) % 300);
    if ((state >> 28) < 9) {
      EXPECT_EQ(reference.insert(key).second, inserted(set, key));
    } else {
      EXPECT_EQ(reference.erase(key) == 1, set.erase(key).has_value());
    }
  }
  ASSERT_EQ(reference.size(), set.size());
  for (const auto key : set)
    EXPECT_EQ(1u, reference.count(key));
  const auto dense = set.dense();
  for (std::size_t slot = 0; slot < set.size(); ++slot)
    EXPECT_EQ(slot, pos(set, dense[slot]));
}

TEST(InlineSparseSetTest, FixedUniverse) {
  reloco::inline_sparse_set<8, std::uint8_t> set;
  EXPECT_EQ(8u, set.universe);
  for (std::uint8_t k = 0; k < 8; ++k)
    EXPECT_TRUE(inserted(set, k));
  const auto out = set.try_insert(8);
  ASSERT_FALSE(out.has_value());
  EXPECT_EQ(reloco::error::out_of_range, out.error());
  EXPECT_FALSE(set.contains(8));
  EXPECT_EQ(8u, set.size());
  ASSERT_TRUE(set.erase(0).has_value());
  EXPECT_EQ((std::vector<std::uint32_t>{7, 1, 2, 3, 4, 5, 6}), members(set));
  set.clear();
  EXPECT_TRUE(set.empty());
  EXPECT_TRUE(inserted(set, 3));
}
