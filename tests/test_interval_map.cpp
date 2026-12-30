// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/interval_map.hpp>

#include <cstdint>
#include <limits>

namespace {

using reloco::error;
using reloco::inline_interval_map;
using reloco::interval_map;

template <typename Map> std::size_t entries(const Map &m) { return m.entries().size(); }

TEST(IntervalMap, CutsAndJoins) {
  interval_map<std::uint32_t, int> m;
  EXPECT_TRUE(m.empty());
  EXPECT_FALSE(m.find(5).has_value());
  ASSERT_TRUE(m.try_assign({10, 19}, 1));
  ASSERT_TRUE(m.try_assign({30, 39}, 1));
  EXPECT_EQ(entries(m), 2U);
  EXPECT_FALSE(m.contains(9));
  EXPECT_TRUE(m.contains(10));
  EXPECT_TRUE(m.contains(19));
  EXPECT_FALSE(m.contains(20));
  EXPECT_EQ(m.find(35)->first, 30U);
  EXPECT_EQ(m.find(35)->last, 39U);

  ASSERT_TRUE(m.try_assign({20, 29}, 1)); // now all is one
  ASSERT_EQ(entries(m), 1U);
  EXPECT_EQ(m.entries()[0].first, 10U);
  EXPECT_EQ(m.entries()[0].last, 39U);

  ASSERT_TRUE(m.try_assign({15, 16}, 2)); // one becomes three
  ASSERT_EQ(entries(m), 3U);
  EXPECT_EQ(m.find(14)->value, 1);
  EXPECT_EQ(m.find(15)->value, 2);
  EXPECT_EQ(m.find(17)->value, 1);
  EXPECT_EQ(m.find(17)->first, 17U);
  EXPECT_EQ(m.find(17)->last, 39U);

  ASSERT_TRUE(m.try_erase({12, 20}));
  ASSERT_EQ(entries(m), 2U);
  EXPECT_EQ(m.find(11)->last, 11U);
  EXPECT_EQ(m.find(21)->first, 21U);
  EXPECT_FALSE(m.contains(15));
  m.clear();
  EXPECT_TRUE(m.empty());
}

TEST(IntervalMap, InsertsOnlyWhereNothingIs) {
  interval_map<int, int> m;
  ASSERT_TRUE(m.try_insert({-5, 5}, 1));
  EXPECT_EQ(m.try_insert({5, 9}, 2).error(), error::already_exists);
  EXPECT_EQ(m.try_insert({-9, 9}, 2).error(), error::already_exists);
  EXPECT_TRUE(m.try_insert({6, 9}, 2));
  EXPECT_EQ(m.try_insert({3, 2}, 2).error(), error::invalid_argument);
  EXPECT_EQ(m.try_assign({3, 2}, 2).error(), error::invalid_argument);
  EXPECT_EQ(m.try_erase({3, 2}).error(), error::invalid_argument);
  EXPECT_EQ(entries(m), 2U);
}

TEST(IntervalMap, Queries) {
  inline_interval_map<std::uint32_t, char, 8> m;
  ASSERT_TRUE(m.try_assign({100, 199}, 'a'));
  ASSERT_TRUE(m.try_assign({200, 299}, 'b'));
  ASSERT_TRUE(m.try_assign({400, 499}, 'c'));
  EXPECT_TRUE(m.covers({150, 250}));
  EXPECT_TRUE(m.covers({100, 299}));
  EXPECT_FALSE(m.covers({99, 299}));
  EXPECT_FALSE(m.covers({100, 300}));
  EXPECT_FALSE(m.covers({250, 450}));
  EXPECT_FALSE(m.covers({300, 399}));
  EXPECT_FALSE(m.covers({200, 100}));
  EXPECT_EQ(m.overlapping({250, 450}).size(), 2U);
  EXPECT_EQ(m.overlapping({300, 399}).size(), 0U);
  EXPECT_EQ(m.overlapping({0, 0xFFFFFFFFU}).size(), 3U);
  EXPECT_EQ(m.overlapping({250, 200}).size(), 0U);
  EXPECT_EQ(m.entries()[1].keys().start, 200U);

  EXPECT_EQ(m.find_gap(10, {100, 1000}).value(), 300U);
  EXPECT_EQ(m.find_gap(100, {100, 1000}).value(), 300U);
  EXPECT_EQ(m.find_gap(101, {100, 1000}).value(), 500U);
  EXPECT_EQ(m.find_gap(10, {100, 1000}, 64).value(), 320U);
  EXPECT_EQ(m.find_gap(72, {100, 1000}, 64).value(), 320U);
  EXPECT_EQ(m.find_gap(90, {100, 1000}, 64).value(), 512U);
  EXPECT_FALSE(m.find_gap(502, {100, 1000}).has_value());
  EXPECT_EQ(m.find_gap(501, {100, 1000}).value(), 500U);
  EXPECT_FALSE(m.find_gap(1, {150, 250}).has_value());
  EXPECT_FALSE(m.find_gap(0, {0, 1000}).has_value());
  EXPECT_EQ(m.find_gap(100, {0, 1000}).value(), 0U);
}

TEST(IntervalMap, FullStorageChangesNothing) {
  inline_interval_map<std::uint8_t, int, 3> m;
  ASSERT_TRUE(m.try_assign({0, 255}, 1));
  ASSERT_TRUE(m.try_assign({100, 110}, 2));
  ASSERT_EQ(entries(m), 3U);
  EXPECT_EQ(m.try_assign({50, 60}, 2).error(), error::capacity_exceeded);
  EXPECT_EQ(m.try_erase({50, 60}).error(), error::capacity_exceeded);
  EXPECT_TRUE(m.covers({0, 255}));
  EXPECT_EQ(m.find(55)->value, 1);
  EXPECT_TRUE(m.try_assign({90, 120}, 3)); // as many as before
  EXPECT_TRUE(m.try_erase({0, 89}));
  EXPECT_EQ(entries(m), 2U);
}

struct incomparable { // so that nothing is joined
  int v;
};
TEST(IntervalMap, ValuesThatCannotBeCompared) {
  inline_interval_map<int, incomparable, 4> m;
  ASSERT_TRUE(m.try_assign({0, 4}, {1}));
  ASSERT_TRUE(m.try_assign({5, 9}, {1}));
  EXPECT_EQ(entries(m), 2U);
}

/** Against a table of all keys, at both ends of their type. */
template <typename Key> void compare_with_a_table() {
  constexpr int low = std::numeric_limits<Key>::min();
  inline_interval_map<Key, int, 40> m;
  reloco::array<int, 256> table{};
  std::uint32_t random = 12345;
  auto next = [&random](std::uint32_t below) {
    random = random * 1664525U + 1013904223U;
    return (random >> 8U) % below;
  };
  for (int round = 0; round < 4000; ++round) {
    const std::uint32_t from = next(256);
    std::uint32_t to = from + next(next(4) == 0 ? 200 : 12);
    to = to > 255 ? 255 : to;
    const int value = static_cast<int>(next(4)); // 0 is none
    const reloco::range_inclusive<Key> keys{static_cast<Key>(low + static_cast<int>(from)),
                                            static_cast<Key>(low + static_cast<int>(to))};
    const auto done = value == 0 ? m.try_erase(keys) : m.try_assign(keys, value);
    if (done) {
      for (std::uint32_t i = from; i <= to; ++i) {
        table[i] = value;
      }
    } else {
      ASSERT_EQ(done.error(), error::capacity_exceeded);
    }
    std::size_t runs = 0;
    for (std::size_t i = 0; i < 256; ++i) {
      const auto e = m.find(static_cast<Key>(low + static_cast<int>(i)));
      ASSERT_EQ(e.has_value() ? e->value : 0, table[i]) << "key " << i << " in round " << round;
      runs += table[i] != 0 && (i == 0 || table[i - 1] != table[i]) ? 1U : 0U;
    }
    ASSERT_EQ(entries(m), runs) << "round " << round;
    // The first gap, by looking at every place.
    const std::uint32_t count = 1 + next(20) % 20;
    const std::uint32_t alignment = 1U << next(4);
    int expected = -1;
    for (std::uint32_t i = from; std::uint64_t{i} + count <= std::uint64_t{to} + 1 && expected < 0; ++i) {
      const auto key = static_cast<std::uint8_t>(low + static_cast<int>(i));
      bool is_free = key % alignment == 0;
      for (std::uint32_t k = 0; k < count; ++k) {
        is_free = is_free && table[std::size_t{i} + k] == 0;
      }
      expected = is_free ? static_cast<int>(i) : -1;
    }
    const auto gap = m.find_gap(static_cast<std::uint8_t>(count), keys, static_cast<std::uint8_t>(alignment));
    ASSERT_EQ(gap.has_value() ? static_cast<int>(*gap) - low : -1, expected) << "round " << round;
  }
}
TEST(IntervalMap, ComparedWithATable) {
  compare_with_a_table<std::uint8_t>();
  compare_with_a_table<std::int8_t>();
}

} // namespace
