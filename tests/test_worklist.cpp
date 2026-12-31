// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// worklist.hpp: what is still to be done, each only once.

#include <gtest/gtest.h>

#include <reloco/random.hpp>
#include <reloco/worklist.hpp>

#include <cstddef>
#include <cstdint>
#include <set>
#include <vector>

namespace {

TEST(Worklist, OldestFirstAndOnlyOnce) {
  reloco::worklist todo;
  EXPECT_FALSE(todo.pop().has_value());
  ASSERT_TRUE(todo.try_resize(4));
  EXPECT_TRUE(todo.push(2));
  EXPECT_FALSE(todo.push(2));
  EXPECT_TRUE(todo.push(0));
  EXPECT_EQ(todo.pop(), 2U);
  EXPECT_TRUE(todo.push(2));
  EXPECT_TRUE(todo.contains(0));
  EXPECT_EQ(todo.size(), 2U);
  EXPECT_EQ(todo.pop(), 0U);
  EXPECT_EQ(todo.pop(), 2U);
  EXPECT_TRUE(todo.empty());
}
TEST(Worklist, LikeAQueueAndASet) {
  reloco::xoshiro256ss random(3);
  reloco::worklist fifo;
  reloco::ordered_worklist ordered;
  ASSERT_TRUE(fifo.try_resize(150));
  ASSERT_TRUE(ordered.try_resize(150));
  fifo.push_all();
  ordered.push_all();
  std::vector<std::uint32_t> queue; // from `done` on
  std::size_t done = 0;
  std::set<std::uint32_t> set;
  for (std::uint32_t i = 0; i < 150; ++i) {
    queue.push_back(i);
    set.insert(i);
  }
  std::set<std::uint32_t> in_queue = set;
  for (int round = 0; round < 50000; ++round) {
    if (reloco::uniform_below(random, 2) == 0) {
      const auto item = static_cast<std::uint32_t>(reloco::uniform_below(random, 150));
      const bool added = in_queue.insert(item).second;
      ASSERT_EQ(fifo.push(item), added);
      if (added) {
        queue.push_back(item);
      }
      ASSERT_EQ(ordered.push(item), set.insert(item).second);
    } else {
      const auto a = fifo.pop();
      ASSERT_EQ(a.has_value(), done < queue.size());
      if (a.has_value()) {
        ASSERT_EQ(*a, queue.at(done));
        ++done;
        in_queue.erase(*a);
      }
      const auto b = ordered.pop();
      ASSERT_EQ(b.has_value(), !set.empty());
      if (b.has_value()) {
        ASSERT_EQ(set.count(*b), 1U);
        ASSERT_EQ(set.lower_bound(*b) == set.begin(), true);
        set.erase(*b);
      }
    }
    ASSERT_EQ(fifo.size() + done, queue.size());
    ASSERT_EQ(ordered.size(), set.size());
  }
}

} // namespace
