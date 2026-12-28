// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/btree_map.hpp>
#include <reloco/flat_hash_map.hpp>
#include <reloco/flat_hash_set.hpp>
#include <reloco/flat_map.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/map.hpp>
#include <reloco/range.hpp>
#include <reloco/range_compare.hpp>
#include <reloco/ring_buffer.hpp>
#include <reloco/set.hpp>
#include <reloco/span.hpp>
#include <reloco/tailq.hpp>
#include <reloco/tree_set.hpp>
#include <reloco/vec_deque.hpp>
#include <reloco/vector.hpp>

#include <initializer_list>
#include <list>
#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::ordering;
using reloco::range_compare;
using reloco::range_compare_by_size;
using reloco::range_equal;
using reloco::range_equal_unordered;
using reloco::range_mismatch;
using reloco::range_starts_with;

template <typename Container> Container filled(std::initializer_list<int> values) {
  Container c;
  for (const int v : values) {
    EXPECT_TRUE(c.try_push_back(v));
  }
  return c;
}
template <typename Set> Set set_of(std::initializer_list<int> values) {
  Set s;
  for (const int v : values) {
    EXPECT_TRUE(s.try_insert(v));
  }
  return s;
}
template <typename Map> Map map_of(std::initializer_list<std::pair<int, int>> values) {
  Map m;
  for (const auto &[key, value] : values) {
    EXPECT_TRUE(m.try_insert(key, value));
  }
  return m;
}

template <typename Container> class RangeCompareTest : public ::testing::Test {};
using sequences = ::testing::Types<reloco::vector<int>, reloco::inline_vector<int, 8>, reloco::vec_deque<int>,
                                   reloco::tailq<int>, reloco::inline_ring_buffer<int, 8>>;
TYPED_TEST_SUITE(RangeCompareTest, sequences, );

TYPED_TEST(RangeCompareTest, WithEveryOther) {
  const auto a = filled<TypeParam>({1, 2, 3});
  const std::vector<int> same{1, 2, 3};
  const std::list<int> list{1, 2, 3};
  const reloco::array<int, 3> array{{1, 2, 3}};
  const auto deque = filled<reloco::vec_deque<int>>({1, 2, 3});
  EXPECT_TRUE(range_equal(a, a));
  EXPECT_TRUE(range_equal(a, same));
  EXPECT_TRUE(range_equal(list, a));
  EXPECT_TRUE(range_equal(a, array));
  RELOCO_UNSAFE("an array of C, as others may give") {
    const int plain[] = {1, 2, 3};
    EXPECT_TRUE(range_equal(a, plain));
  }
  EXPECT_TRUE(range_equal(deque, a));
  EXPECT_FALSE(range_equal(a, std::vector<int>{1, 2}));
  EXPECT_FALSE(range_equal(a, std::vector<int>{1, 2, 4}));
  EXPECT_FALSE(range_equal(a, std::vector<int>{3, 2, 1}));
  EXPECT_FALSE(range_equal(a, TypeParam()));
  EXPECT_TRUE(range_equal(TypeParam(), TypeParam()));
}

TYPED_TEST(RangeCompareTest, Order) {
  const auto a = filled<TypeParam>({1, 2, 3});
  const TypeParam none;
  using v = std::vector<int>;
  EXPECT_EQ(range_compare(a, v{1, 2, 3}), ordering::equal);
  EXPECT_EQ(range_compare(a, v{1, 2, 4}), ordering::less);
  EXPECT_EQ(range_compare(a, v{1, 2}), ordering::greater);
  EXPECT_EQ(range_compare(a, v{1, 2, 3, 0}), ordering::less);
  EXPECT_EQ(range_compare(a, v{0, 9, 9, 9}), ordering::greater);
  EXPECT_EQ(range_compare(none, a), ordering::less);
  EXPECT_EQ(range_compare(none, none), ordering::equal);
  EXPECT_EQ(range_compare_by_size(a, v{0, 9, 9, 9}), ordering::less);
  EXPECT_EQ(range_compare_by_size(a, v{9, 9}), ordering::greater);
  EXPECT_EQ(range_compare_by_size(a, v{1, 3, 0}), ordering::less);
}

TYPED_TEST(RangeCompareTest, FirstDifference) {
  const auto a = filled<TypeParam>({1, 2, 3});
  using v = std::vector<int>;
  EXPECT_FALSE(range_mismatch(a, v{1, 2, 3}).has_value());
  EXPECT_EQ(range_mismatch(a, v{1, 5, 3}), 1U);
  EXPECT_EQ(range_mismatch(a, v{1, 2}), 2U);
  EXPECT_EQ(range_mismatch(a, v{1, 2, 3, 4}), 3U);
  EXPECT_TRUE(range_starts_with(a, v{}));
  EXPECT_TRUE(range_starts_with(a, v{1, 2}));
  EXPECT_TRUE(range_starts_with(a, a));
  EXPECT_FALSE(range_starts_with(a, v{2}));
  EXPECT_FALSE(range_starts_with(a, v{1, 2, 3, 4}));
}

TYPED_TEST(RangeCompareTest, AnyOrder) {
  const auto a = filled<TypeParam>({1, 2, 2, 3});
  using v = std::vector<int>;
  EXPECT_TRUE(range_equal_unordered(a, v{2, 3, 1, 2}));
  EXPECT_TRUE(range_equal_unordered(a, a));
  EXPECT_FALSE(range_equal_unordered(a, v{1, 2, 3, 3})); // each as often
  EXPECT_FALSE(range_equal_unordered(a, v{1, 2, 3}));
  EXPECT_FALSE(range_equal_unordered(a, v{1, 2, 2, 4}));
  EXPECT_TRUE(range_equal_unordered(TypeParam(), v{}));
}

TEST(RangeCompare, OwnComparison) {
  const auto a = filled<reloco::vector<int>>({1, -2, 3});
  const std::vector<int> b{-1, 2, -3};
  const auto size = [](int v) noexcept { return v < 0 ? -v : v; };
  const auto same = [&size](int x, int y) noexcept { return size(x) == size(y); };
  EXPECT_FALSE(range_equal(a, b));
  EXPECT_TRUE(range_equal(a, b, same));
  EXPECT_FALSE(range_mismatch(a, b, same).has_value());
  EXPECT_TRUE(range_starts_with(a, b, same));
  EXPECT_TRUE(range_equal_unordered(a, std::vector<int>{3, 2, 1}, same));
  EXPECT_EQ(range_compare(a, b), ordering::greater);
  EXPECT_EQ(range_compare(a, b, [&size](int x, int y) noexcept { return reloco::compare(size(x), size(y)); }),
            ordering::equal);
  // Elements of other types, and containers in containers.
  const std::vector<std::string> words{"a", "bcd"};
  EXPECT_TRUE(range_equal(words, std::vector<std::size_t>{1, 3},
                          [](const std::string &w, std::size_t n) noexcept { return w.size() == n; }));
  const std::vector<std::vector<int>> deep{{1}, {2, 3}};
  EXPECT_TRUE(range_equal(deep, deep, [](const auto &x, const auto &y) noexcept { return range_equal(x, y); }));
}

TEST(RangeCompare, WrappedDeque) {
  reloco::vec_deque<int> d;
  for (int i = 0; i < 20; ++i) {
    ASSERT_TRUE(d.try_push_back(i));
    if (i >= 3) {
      ASSERT_TRUE(d.try_pop_front());
    }
  }
  EXPECT_TRUE(range_equal(d, std::vector<int>{17, 18, 19}));
}

template <typename Set> class RangeCompareSetTest : public ::testing::Test {};
using sets = ::testing::Types<reloco::set<int>, reloco::tree_set<int>, reloco::flat_hash_set<int>>;
TYPED_TEST_SUITE(RangeCompareSetTest, sets, );
TYPED_TEST(RangeCompareSetTest, AnyOrder) {
  const auto a = set_of<TypeParam>({1, 2, 30, 4});
  EXPECT_TRUE(range_equal_unordered(a, set_of<TypeParam>({4, 30, 2, 1})));
  EXPECT_FALSE(range_equal_unordered(a, set_of<TypeParam>({4, 30, 2, 5})));
  EXPECT_FALSE(range_equal_unordered(a, set_of<TypeParam>({4, 30, 2})));
  EXPECT_TRUE(range_equal_unordered(a, std::vector<int>{30, 1, 2, 4})); // another type
  EXPECT_TRUE(range_equal_unordered(TypeParam(), TypeParam()));
}

template <typename Map> class RangeCompareMapTest : public ::testing::Test {};
using maps = ::testing::Types<reloco::map<int, int>, reloco::btree_map<int, int>, reloco::flat_map<int, int>,
                              reloco::flat_hash_map<int, int>>;
TYPED_TEST_SUITE(RangeCompareMapTest, maps, );
TYPED_TEST(RangeCompareMapTest, KeysAndValues) {
  static_assert(reloco::detail::finds_by_key<TypeParam>::value);
  const auto a = map_of<TypeParam>({{1, 10}, {2, 20}, {3, 30}});
  EXPECT_TRUE(range_equal_unordered(a, map_of<TypeParam>({{3, 30}, {1, 10}, {2, 20}})));
  EXPECT_FALSE(range_equal_unordered(a, map_of<TypeParam>({{3, 30}, {1, 11}, {2, 20}})));
  EXPECT_FALSE(range_equal_unordered(a, map_of<TypeParam>({{3, 30}, {4, 10}, {2, 20}})));
}
TEST(RangeCompare, SortedMaps) {
  using map = reloco::map<int, int>;
  const auto a = map_of<map>({{2, 20}, {1, 10}});
  EXPECT_TRUE(range_equal(a, map_of<reloco::btree_map<int, int>>({{1, 10}, {2, 20}})));
  EXPECT_EQ(range_compare(a, map_of<map>({{1, 10}, {2, 21}})), ordering::less);
  EXPECT_EQ(range_compare(a, map_of<map>({{1, 10}})), ordering::greater);
}

TEST(RangeCompare, Constexpr) {
  constexpr reloco::array<int, 3> a{{1, 2, 3}};
  constexpr reloco::array<int, 3> b{{1, 2, 4}};
  static_assert(range_equal(a, a) && !range_equal(a, b));
  static_assert(range_compare(a, b) == ordering::less);
  static_assert(range_equal_unordered(a, a));
  SUCCEED();
}

} // namespace
