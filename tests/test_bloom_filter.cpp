// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/bloom_filter.hpp>
#include <reloco/string_view.hpp>

#include <cstdint>

TEST(BloomFilterTest, NoFalseNegatives) {
  auto made = reloco::bloom_filter<std::uint32_t>::try_create(1000);
  ASSERT_TRUE(made.has_value());
  auto &filter = *made;
  EXPECT_EQ(7u, filter.hash_count()); // 10 bits * ln 2
  for (std::uint32_t i = 0; i < 1000; ++i)
    filter.insert(i * 2654435761U);
  for (std::uint32_t i = 0; i < 1000; ++i)
    EXPECT_TRUE(filter.might_contain(i * 2654435761U));
}

TEST(BloomFilterTest, FalsePositiveRateMatchesDesign) {
  auto made = reloco::bloom_filter<std::uint64_t>::try_create(10000, 10);
  ASSERT_TRUE(made.has_value());
  auto &filter = *made;
  for (std::uint64_t i = 0; i < 10000; ++i)
    filter.insert(i);
  int false_positives = 0;
  for (std::uint64_t i = 1000000; i < 1100000; ++i)
    false_positives += filter.might_contain(i) ? 1 : 0;
  // Designed for ~1% (0.82% in theory at k = 7): allow generous slack, catch a broken hash.
  EXPECT_LT(false_positives, 2000);
  EXPECT_GT(false_positives, 200);
  // At design load about half the bits are set.
  const double fill = static_cast<double>(filter.bits_set()) / static_cast<double>(filter.bit_count());
  EXPECT_GT(fill, 0.4);
  EXPECT_LT(fill, 0.6);
}

TEST(BloomFilterTest, EmptyFilterContainsNothingAndClearResets) {
  auto made = reloco::bloom_filter<reloco::string_view>::try_create(100);
  ASSERT_TRUE(made.has_value());
  auto &filter = *made;
  EXPECT_FALSE(filter.might_contain("alpha"));
  filter.insert("alpha");
  EXPECT_TRUE(filter.might_contain("alpha"));
  filter.clear();
  EXPECT_FALSE(filter.might_contain("alpha"));
  EXPECT_EQ(0u, filter.bits_set());
}

TEST(BloomFilterTest, MergeIsUnionAndRequiresSameShape) {
  auto a = reloco::bloom_filter<int>::try_create_with(1024, 4);
  auto b = reloco::bloom_filter<int>::try_create_with(1024, 4);
  auto other_shape = reloco::bloom_filter<int>::try_create_with(2048, 4);
  ASSERT_TRUE(a.has_value() && b.has_value() && other_shape.has_value());
  a->insert(1);
  b->insert(2);
  ASSERT_TRUE(a->try_merge(*b).has_value());
  EXPECT_TRUE(a->might_contain(1));
  EXPECT_TRUE(a->might_contain(2));
  const auto mismatch = a->try_merge(*other_shape);
  ASSERT_FALSE(mismatch.has_value());
  EXPECT_EQ(reloco::error::invalid_argument, mismatch.error());
}

TEST(BloomFilterTest, RejectsBadParameters) {
  EXPECT_FALSE((reloco::bloom_filter<int>::try_create(10, 0).has_value()));
  EXPECT_FALSE((reloco::bloom_filter<int>::try_create_with(0, 3).has_value()));
  EXPECT_FALSE((reloco::bloom_filter<int>::try_create_with(64, 0).has_value()));
  EXPECT_FALSE((reloco::bloom_filter<int>::try_create_with(64, 33).has_value()));
  auto rounded = reloco::bloom_filter<int>::try_create_with(65, 1);
  ASSERT_TRUE(rounded.has_value());
  EXPECT_EQ(128u, rounded->bit_count());
}
