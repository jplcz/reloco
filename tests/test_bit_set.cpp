// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// bit_set.hpp, against a plain list of flags.

#include <gtest/gtest.h>

#include <reloco/bit_set.hpp>
#include <reloco/int_ops.hpp>

#include <cstdint>
#include <random>
#include <vector>

namespace {

using reloco::bit_set;

bit_set of(std::size_t size, const std::vector<std::size_t> &ones) {
  bit_set s;
  EXPECT_TRUE(s.try_resize(size));
  for (const std::size_t i : ones) {
    s.set(i);
  }
  return s;
}
template <typename Set> std::vector<std::size_t> members(const Set &s) {
  std::vector<std::size_t> out;
  for (const std::size_t i : s.ones()) {
    out.push_back(i);
  }
  return out;
}
using list = std::vector<std::size_t>;

TEST(BitSet, Basics) {
  bit_set s;
  EXPECT_EQ(s.size(), 0U);
  EXPECT_TRUE(s.none());
  EXPECT_TRUE(s.all());
  EXPECT_FALSE(s.next_one());
  EXPECT_TRUE(members(s).empty());
  ASSERT_TRUE(s.try_resize(130));
  EXPECT_TRUE(s.insert(129));
  EXPECT_FALSE(s.insert(129));
  s.set(0);
  s.set(64, true);
  s.set(64, false);
  EXPECT_TRUE(s.test(0));
  EXPECT_FALSE(s.test(64));
  EXPECT_EQ(members(s), (list{0, 129}));
  EXPECT_EQ(s.count(), 2U);
  EXPECT_EQ(s.next_one(1), 129U);
  EXPECT_FALSE(s.next_one(130));
  EXPECT_FALSE(s.next_one(5000));
  EXPECT_TRUE(s.remove(0));
  EXPECT_FALSE(s.remove(0));
  s.set_all();
  EXPECT_TRUE(s.all());
  EXPECT_EQ(s.count(), 130U);
  EXPECT_FALSE(s.next_zero());
  s.reset_range(63, 66);
  EXPECT_EQ(s.next_zero(), 63U);
  EXPECT_EQ(s.next_zero(66), reloco::nullopt);
  EXPECT_EQ(s.next_one(63), 66U);
  ASSERT_TRUE(s.try_resize(70)); // all clear again
  EXPECT_TRUE(s.none());
  s.set(3);
  s.reset_all();
  EXPECT_EQ(s.size(), 70U);
  EXPECT_TRUE(s.none());
}

TEST(BitSet, Joining) {
  bit_set a = of(100, {1, 70, 99});
  const bit_set b = of(100, {1, 2, 70});
  EXPECT_TRUE(a.intersects(b));
  EXPECT_FALSE(a.is_subset_of(b));
  EXPECT_TRUE(a.unite(b));
  EXPECT_FALSE(a.unite(b));
  EXPECT_EQ(members(a), (list{1, 2, 70, 99}));
  EXPECT_TRUE(b.is_subset_of(a));
  EXPECT_TRUE(a.intersect(b));
  EXPECT_FALSE(a.intersect(b));
  EXPECT_TRUE(a == b);
  EXPECT_TRUE(a.subtract(of(100, {2, 3})));
  EXPECT_FALSE(a.subtract(of(100, {2, 3})));
  EXPECT_TRUE(a != b);
  const auto copy = a.try_clone();
  ASSERT_TRUE(copy);
  EXPECT_TRUE(*copy == a);
  EXPECT_FALSE(of(3, {}) == of(4, {}));
}

TEST(BitSet, Inline) {
  constexpr auto made = [] {
    reloco::inline_bit_set<32> s;
    s.set_range(4, 8);
    s.reset(5);
    return s;
  }();
  static_assert(made.count() == 3 && made.test(4) && !made.test(5) && made.next_zero(6) == 8U);
  static_assert(sizeof(reloco::inline_bit_set<32>) <= 8);
  EXPECT_EQ(members(made), (list{4, 6, 7}));
}

TEST(BitSet, AgainstFlags) {
  std::mt19937 random(7);
  auto below = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
  for (int round = 0; round < 300; ++round) {
    const std::size_t size = 1 + below(300);
    std::vector<std::uint8_t> flags(size);
    bit_set s = of(size, {});
    for (int step = 0; step < 20; ++step) {
      const std::size_t first = below(size + 1);
      const std::size_t last = reloco::saturating_sum(first, below(size + 1 - first));
      const bool on = below(3) != 0;
      on ? s.set_range(first, last) : s.reset_range(first, last);
      for (std::size_t i = first; i < last; ++i) {
        flags.at(i) = on ? 1 : 0;
      }
      std::size_t count = 0;
      reloco::optional<std::size_t> one;
      reloco::optional<std::size_t> zero;
      for (std::size_t i = size; i-- != 0;) {
        count += flags.at(i);
        (flags.at(i) != 0 ? one : zero) = i;
        ASSERT_EQ(s.test(i), flags.at(i) != 0);
        ASSERT_EQ(s.next_one(i), one);
        ASSERT_EQ(s.next_zero(i), zero);
      }
      ASSERT_EQ(s.count(), count);
      ASSERT_EQ(members(s).size(), count);
      ASSERT_EQ(s.any(), count != 0);
    }
  }
}

} // namespace
