// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/control_flow.hpp"
#include "reloco/iterator.hpp"
#include "reloco/ordering.hpp"

#include <gtest/gtest.h>

#include <utility>
#include <vector>

using namespace reloco;

namespace {
struct person {
  int age;
  int id;
};
} // namespace

TEST(OrderingTest, IntRoundTrip) {
  EXPECT_EQ(ordering_to_int(ordering::less), -1);
  EXPECT_EQ(ordering_to_int(ordering::equal), 0);
  EXPECT_EQ(ordering_to_int(ordering::greater), 1);
  EXPECT_EQ(ordering_from_int(-42), ordering::less);
  EXPECT_EQ(ordering_from_int(0), ordering::equal);
  EXPECT_EQ(ordering_from_int(7), ordering::greater);
}

TEST(OrderingTest, MinMaxByKeepRustTieRules) {
  const person a{30, 1};
  const person b{30, 2};
  auto by_age = compare_by([](const person &p) noexcept { return p.age; });
  EXPECT_EQ(min_by(a, b, by_age).id, 1); // tie: first
  EXPECT_EQ(max_by(a, b, by_age).id, 2); // tie: second
  EXPECT_EQ(min_by_key(a, b, [](const person &p) noexcept { return p.age; }).id, 1);
  EXPECT_EQ(max_by_key(a, b, [](const person &p) noexcept { return p.age; }).id, 2);
  EXPECT_EQ(min_by_key(person{5, 1}, person{3, 2}, [](const person &p) noexcept { return p.age; }).id, 2);
  EXPECT_EQ(max_by_key(person{5, 1}, person{3, 2}, [](const person &p) noexcept { return p.age; }).id, 1);
}

TEST(OrderingTest, Clamp) {
  EXPECT_EQ(clamp(5, 1, 10), 5);
  EXPECT_EQ(clamp(-5, 1, 10), 1);
  EXPECT_EQ(clamp(50, 1, 10), 10);
  EXPECT_EQ(clamp(3, 3, 3), 3);
}

TEST(OrderingTest, CompareByChainsWithThenWith) {
  auto by_age = compare_by([](const person &p) noexcept { return p.age; });
  auto by_id = compare_by([](const person &p) noexcept { return p.id; });
  const person a{30, 1};
  const person b{30, 2};
  EXPECT_EQ(then_with(by_age(a, b), [&]() noexcept { return by_id(a, b); }), ordering::less);
}

TEST(ControlFlowTest, BreakAndContinue) {
  auto b = control_flow<int>::break_with(7);
  EXPECT_TRUE(b.is_break());
  EXPECT_FALSE(b.is_continue());
  ASSERT_TRUE(b.break_value().has_value());
  EXPECT_EQ(*b.break_value(), 7);
  EXPECT_FALSE(b.continue_value().has_value());

  auto c = control_flow<int, int>::continue_with(3);
  EXPECT_TRUE(c.is_continue());
  EXPECT_EQ(*c.continue_value(), 3);
  EXPECT_FALSE(c.break_value().has_value());
}

TEST(ControlFlowTest, MapBreakAndContinue) {
  auto b = control_flow<int, int>::break_with(2).map_break([](int v) noexcept { return v * 10; });
  EXPECT_EQ(*b.break_value(), 20);
  auto c = control_flow<int, int>::continue_with(2).map_break([](int v) noexcept { return v * 10; });
  EXPECT_TRUE(c.is_continue());
  auto d = control_flow<int, int>::continue_with(2).map_continue([](int v) noexcept { return v + 1; });
  EXPECT_EQ(*d.continue_value(), 3);
  auto e = control_flow<int, int>::break_with(9).map_continue([](int v) noexcept { return v + 1; });
  EXPECT_EQ(*e.break_value(), 9);
}

TEST(ControlFlowTest, TryForEachStopsAtFirstBreak) {
  std::vector<int> v{1, 2, 3, 4};
  int visited = 0;
  auto r = reloco::iter(v).try_for_each([&visited](int x) noexcept {
    ++visited;
    return x == 3 ? control_flow<int>::break_with(x) : control_flow<int>::continue_with();
  });
  ASSERT_TRUE(r.is_break());
  EXPECT_EQ(*r.break_value(), 3);
  EXPECT_EQ(visited, 3);
}

TEST(ControlFlowTest, TryForEachRunsToEndWhenNeverBreaking) {
  std::vector<int> v{1, 2};
  auto r = reloco::iter(v).try_for_each([](int) noexcept { return control_flow<int>::continue_with(); });
  EXPECT_TRUE(r.is_continue());
}

TEST(ControlFlowTest, TryForEachWithResultStopsAtFirstError) {
  std::vector<int> v{1, 2, 3};
  int visited = 0;
  auto r = reloco::iter(v).try_for_each([&visited](int x) noexcept -> result<void> {
    ++visited;
    if (x == 2) {
      return reloco::unexpected(error::invalid_argument);
    }
    return {};
  });
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error(), error::invalid_argument);
  EXPECT_EQ(visited, 2);
}
