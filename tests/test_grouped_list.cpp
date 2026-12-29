// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// grouped_list.hpp, and vector::try_assign.

#include <gtest/gtest.h>

#include <reloco/graph.hpp>
#include <reloco/grouped_list.hpp>
#include <reloco/string.hpp>

#include <cstdint>
#include <random>
#include <vector>

namespace {

using reloco::error;
using reloco::grouped_list;
using numbers = std::vector<int>;

template <typename List> numbers at(const List &l, std::size_t key) {
  numbers out;
  for (const int v : l[key]) {
    out.push_back(v);
  }
  return out;
}

TEST(GroupedList, Builds) {
  grouped_list<int> l;
  EXPECT_TRUE(l.empty());
  ASSERT_TRUE(l.try_build(4, [](auto &&add) noexcept {
    add(2, 20);
    add(0, 1);
    add(2, 21);
    add(3, 30);
    add(0, 2);
  }));
  EXPECT_EQ(l.size(), 4U);
  EXPECT_EQ(l.item_count(), 5U);
  EXPECT_EQ(at(l, 0), (numbers{1, 2}));
  EXPECT_EQ(at(l, 1), numbers{});
  EXPECT_EQ(at(l, 2), (numbers{20, 21}));
  EXPECT_EQ(at(l, 3), (numbers{30}));
  l[2][0] = 7;
  EXPECT_EQ(l.items()[2], 7);
  ASSERT_TRUE(l.try_build(2, [](auto &&) noexcept {})); // and again
  EXPECT_EQ(l.item_count(), 0U);
  EXPECT_TRUE(l[1].empty());
  ASSERT_TRUE(l.try_build(0, [](auto &&) noexcept {}));
  EXPECT_TRUE(l.empty());
}

TEST(GroupedList, Refuses) {
  grouped_list<int> l;
  EXPECT_EQ(l.try_build(3, [](auto &&add) noexcept { add(3, 1); }).error(), error::out_of_range);
  EXPECT_TRUE(l.empty());
  // The second time something else than the first: one key for another, one less, one more.
  for (int how = 0; how < 3; ++how) {
    int calls = 0;
    const auto r = l.try_build(3, [&](auto &&add) noexcept {
      const bool second = calls++ != 0;
      add(second && how == 0 ? 1U : 0U, 1);
      if (!(second && how == 1)) {
        add(2, 1);
      }
      if (second && how == 2) {
        add(2, 1);
      }
    });
    EXPECT_EQ(calls, 2);
    EXPECT_EQ(r.error(), error::invalid_state) << how;
    EXPECT_TRUE(l.empty());
    EXPECT_EQ(l.item_count(), 0U);
  }
}

TEST(GroupedList, OwnersAndGraphs) {
  grouped_list<reloco::string> names;
  ASSERT_TRUE(names.try_build(2, [](auto &&add) noexcept {
    for (const std::size_t key : {1U, 0U, 1U}) {
      auto s = reloco::string::try_create(key == 0 ? "zero, which is long enough to be allocated" : "one");
      if (s) {
        add(key, std::move(*s));
      }
    }
  }));
  EXPECT_EQ(names[1].size(), 2U);
  EXPECT_TRUE(names[1][1].view() == "one");

  grouped_list<std::uint32_t> edges;
  ASSERT_TRUE(edges.try_build(4, [](auto &&add) noexcept {
    add(3, 1U);
    add(1, 0U);
    add(3, 2U);
    add(2, 0U);
  }));
  reloco::array<std::uint32_t, 4> order{};
  reloco::array<std::uint32_t, 4> memory{};
  const auto sorted = reloco::topological_sort(edges.size(), edges, order.as_span(), memory.as_span());
  ASSERT_TRUE(sorted);
  EXPECT_EQ((*sorted)[0], 3U);
  EXPECT_EQ((*sorted)[3], 0U);
}

TEST(GroupedList, AgainstLists) {
  std::mt19937 random(3);
  grouped_list<int> l;
  for (int round = 0; round < 200; ++round) {
    const std::size_t keys = 1 + random() % 40;
    std::vector<std::size_t> of(random() % 200);
    std::vector<numbers> want(keys);
    for (std::size_t i = 0; i < of.size(); ++i) {
      of.at(i) = random() % keys;
      want.at(of.at(i)).push_back(static_cast<int>(i));
    }
    ASSERT_TRUE(l.try_build(keys, [&](auto &&add) noexcept {
      for (std::size_t i = 0; i < of.size(); ++i) {
        add(of.at(i), static_cast<int>(i));
      }
    }));
    for (std::size_t k = 0; k < keys; ++k) {
      ASSERT_EQ(at(l, k), want.at(k));
    }
  }
}

TEST(Vector, TryAssign) {
  reloco::vector<int> v;
  ASSERT_TRUE(v.try_assign(3, 7));
  ASSERT_TRUE(v.try_push_back(9));
  const std::size_t room = v.capacity();
  ASSERT_TRUE(v.try_assign(2, 5));
  EXPECT_EQ(v.size(), 2U);
  EXPECT_EQ(v[0] + v[1], 10);
  EXPECT_EQ(v.capacity(), room);
  ASSERT_TRUE(v.try_assign(0, 5));
  EXPECT_TRUE(v.empty());
}

} // namespace
