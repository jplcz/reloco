// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// scoped_map.hpp: names that are hidden until a scope ends.

#include <gtest/gtest.h>

#include <reloco/error.hpp>
#include <reloco/random.hpp>
#include <reloco/scoped_map.hpp>

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

namespace {

using reloco::error;

TEST(ScopedMap, HidesUntilTheScopeEnds) {
  reloco::scoped_map<int, char> names;
  ASSERT_TRUE(names.try_insert(1, 'a'));
  EXPECT_EQ(names.try_insert(1, 'b').error(), error::already_exists);
  ASSERT_TRUE(names.push_scope());
  EXPECT_FALSE(names.find_here(1).has_value());
  EXPECT_EQ(names.find(1), 'a');
  ASSERT_TRUE(names.try_insert(1, 'c'));
  *names.find(1) = 'd';
  EXPECT_EQ(names.find(1), 'd');
  names.pop_scope();
  EXPECT_EQ(names.find(1), 'a');
  EXPECT_EQ(names.depth(), 0U);
}
TEST(ScopedMap, LikeAStackOfMaps) {
  reloco::xoshiro256ss random(2);
  reloco::scoped_map<std::uint64_t, int> names;
  std::vector<std::map<std::uint64_t, int>> model(1);
  for (int round = 0; round < 50000; ++round) {
    const std::uint64_t key = reloco::uniform_below(random, 200) * 16;
    const std::uint64_t what = reloco::uniform_below(random, 20);
    if (what == 0 && model.size() < 12) {
      ASSERT_TRUE(names.push_scope());
      model.emplace_back();
    } else if (what == 1 && model.size() > 1) {
      names.pop_scope();
      model.resize(model.size() - 1);
    } else if (what < 10) {
      ASSERT_EQ(names.try_insert(key, round).has_value(), model.at(model.size() - 1).emplace(key, round).second);
    }
    int expected = -1;
    for (const auto &scope : model) {
      expected = scope.count(key) != 0 ? scope.at(key) : expected;
    }
    ASSERT_EQ(names.contains(key), expected >= 0);
    if (expected >= 0) {
      ASSERT_EQ(names.find(key), expected);
    }
  }
}

} // namespace
