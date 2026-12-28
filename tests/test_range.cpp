// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/range.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <initializer_list>
#include <vector>

TEST(RangeTest, ContainsAndEmpty) {
  EXPECT_TRUE(reloco::range(2, 5).contains(2));
  EXPECT_FALSE(reloco::range(2, 5).contains(5));
  EXPECT_TRUE(reloco::range_inclusive(2, 5).contains(5));
  EXPECT_TRUE(reloco::range(3, 3).is_empty());
  EXPECT_TRUE(reloco::range(4, 3).is_empty());
  EXPECT_EQ(reloco::range(4, 3).len(), 0u);
  EXPECT_EQ(reloco::range(2u, 5u).len(), 3u);
  EXPECT_TRUE(reloco::range_inclusive(5, 2).is_empty());
  EXPECT_TRUE(reloco::range_from(3).contains(100));
  EXPECT_FALSE(reloco::range_to(3).contains(3));
  EXPECT_TRUE(reloco::range_to_inclusive(3).contains(3));
  EXPECT_TRUE(reloco::range_full{}.contains(7));
}

TEST(RangeTest, IterVisitsHalfOpenAndInvertedIsEmpty) {
  std::vector<int> seen;
  for (int i : reloco::range(2, 5).iter())
    seen.push_back(i);
  EXPECT_EQ(seen, (std::vector<int>{2, 3, 4}));
  for (int i : reloco::range(5, 2).iter())
    seen.push_back(i);
  EXPECT_EQ(seen.size(), 3u);
}

TEST(RangeTest, ResolveRange) {
  auto r = reloco::resolve_range(reloco::range_inclusive(1, 3), 4);
  ASSERT_TRUE(r);
  EXPECT_EQ(r.value().start, 1u);
  EXPECT_EQ(r.value().end, 4u);

  EXPECT_EQ(reloco::resolve_range(reloco::range_from(2), 5).value().end, 5u);
  EXPECT_EQ(reloco::resolve_range(reloco::range_to(3), 5).value().start, 0u);
  EXPECT_EQ(reloco::resolve_range(reloco::range_full{}, 5).value().end, 5u);
  EXPECT_EQ(reloco::resolve_range(reloco::range(0, 6), 5).error(), reloco::error::out_of_bounds);
  EXPECT_EQ(reloco::resolve_range(reloco::range_inclusive(0, 5), 5).error(), reloco::error::out_of_bounds);
  EXPECT_EQ(reloco::resolve_range(reloco::range(3, 2), 5).error(), reloco::error::invalid_argument);
  EXPECT_EQ(reloco::resolve_range(reloco::range(-1, 2), 5).error(), reloco::error::invalid_argument);
  EXPECT_TRUE(reloco::resolve_range(reloco::range(5, 5), 5));
}

TEST(RangeTest, SpanTrySlice) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    int values[] = {10, 11, 12, 13, 14};
    reloco::span<int> s(values);
    auto mid = s.try_slice(reloco::range(1, 4));
    ASSERT_TRUE(mid);
    EXPECT_EQ(mid.value().size(), 3u);
    EXPECT_EQ(mid.value()[0], 11);
    EXPECT_EQ(s.try_slice(reloco::range_from(3)).value().size(), 2u);
    EXPECT_FALSE(s.try_slice(reloco::range_to(9)));
  }
}

TEST(RangeTest, VectorExtendFromWithin) {
  reloco::vector<int> v;
  for (int i = 1; i <= 3; ++i)
    ASSERT_TRUE(v.try_push_back(i));
  // Forces the source elements to move during the reserve.
  ASSERT_TRUE(v.try_extend_from_within(reloco::range_from(1)));
  ASSERT_EQ(v.size(), 5u);
  EXPECT_EQ(v[3], 2);
  EXPECT_EQ(v[4], 3);
  EXPECT_FALSE(v.try_extend_from_within(reloco::range(2, 9)));
  EXPECT_EQ(v.size(), 5u);
  ASSERT_TRUE(v.try_extend_from_within(reloco::range_full{}));
  EXPECT_EQ(v.size(), 10u);
}

namespace {
reloco::vector<int> numbers(int count) {
  reloco::vector<int> v;
  for (int i = 0; i < count; ++i) {
    (void)v.try_push_back(i);
  }
  return v;
}

bool equals(const reloco::vector<int> &got, std::initializer_list<int> want) {
  if (got.size() != want.size()) {
    return false;
  }
  std::size_t i = 0;
  for (int w : want) {
    if (got[i++] != w) {
      return false;
    }
  }
  return true;
}
} // namespace

TEST(RangeTest, VectorEraseRange) {
  auto v = numbers(6);
  ASSERT_TRUE(v.try_erase_range(reloco::range(1, 3)));
  EXPECT_TRUE(equals(v, {0, 3, 4, 5}));
  EXPECT_FALSE(v.try_erase_range(reloco::range_from(9)));
  EXPECT_TRUE(equals(v, {0, 3, 4, 5}));
  ASSERT_TRUE(v.try_erase_range(reloco::range_full{}));
  EXPECT_TRUE(v.empty());
}

TEST(RangeTest, VectorDrain) {
  auto v = numbers(6);
  auto drained = v.try_drain<reloco::vector<int>>(reloco::range_inclusive(1, 3));
  ASSERT_TRUE(drained);
  EXPECT_TRUE(equals(*drained, {1, 2, 3}));
  EXPECT_TRUE(equals(v, {0, 4, 5}));
  EXPECT_FALSE(v.try_drain<reloco::vector<int>>(reloco::range(2, 9)));
  EXPECT_TRUE(equals(v, {0, 4, 5}));
}

TEST(RangeTest, VectorSplice) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    auto v = numbers(5);
    const int longer[] = {7, 8, 9};

    ASSERT_TRUE(v.try_splice(reloco::range(1, 3), reloco::span<const int>(longer, 3)));
    EXPECT_TRUE(equals(v, {0, 7, 8, 9, 3, 4}));
    ASSERT_TRUE(v.try_splice(reloco::range(1, 4), reloco::span<const int>(longer, 1)));
    EXPECT_TRUE(equals(v, {0, 7, 3, 4}));
    EXPECT_FALSE(v.try_splice(reloco::range(2, 9), reloco::span<const int>(longer, 1)));
    EXPECT_TRUE(equals(v, {0, 7, 3, 4}));
  }
}

TEST(RangeTest, SpanCopyWithin) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    int values[] = {1, 2, 3, 4, 5};
    reloco::span<int> s(values);
    ASSERT_TRUE(s.try_copy_within(reloco::range(0, 3), 2));
    EXPECT_EQ(values[2], 1);
    EXPECT_EQ(values[3], 2);
    EXPECT_EQ(values[4], 3);
    EXPECT_FALSE(s.try_copy_within(reloco::range(0, 3), 4));
    EXPECT_FALSE(s.try_copy_within(reloco::range_from(9), 0));
  }
}

TEST(RangeTest, Equality) {
  static_assert(reloco::range(2, 5) == reloco::range(2, 5));
  static_assert(reloco::range(2, 5) != reloco::range(2, 6) && reloco::range(2, 5) != reloco::range(1, 5));
  static_assert(reloco::range(3, 3) != reloco::range(4, 4)); // both empty, but not the same
  static_assert(reloco::range_inclusive(2, 5) == reloco::range_inclusive(2, 5));
  static_assert(reloco::range_inclusive(2, 5) != reloco::range_inclusive(2, 4));
  static_assert(reloco::range_from(2) == reloco::range_from(2) && reloco::range_from(2) != reloco::range_from(3));
  static_assert(reloco::range_to(2) == reloco::range_to(2) && reloco::range_to(2) != reloco::range_to(3));
  static_assert(reloco::range_to_inclusive(2) == reloco::range_to_inclusive(2));
  static_assert(reloco::range_to_inclusive(2) != reloco::range_to_inclusive(3));
  static_assert(reloco::range_full{} == reloco::range_full{});
  using bound = reloco::bound<int>;
  using kind = reloco::bound_kind;
  static_assert(bound{kind::included, 1} == bound{kind::included, 1});
  static_assert(bound{kind::included, 1} != bound{kind::excluded, 1});
  static_assert(bound{kind::included, 1} != bound{kind::included, 2});
  static_assert(bound{kind::unbounded, 1} == bound{kind::unbounded, 2}); // the value means nothing
  SUCCEED();
}
