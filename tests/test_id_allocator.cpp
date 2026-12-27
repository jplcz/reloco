// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// id_allocator.hpp: ids from a bitmap.

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/id_allocator.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/mutex.hpp>

#include <algorithm>
#include <array>
#include <set>
#include <vector>

namespace {

using reloco::error;

template <typename Ids> void uses_every_id(const Ids &ids) {
  const std::size_t count = ids.capacity();
  for (std::size_t i = 0; i < count; ++i) {
    const auto id = ids.try_allocate();
    ASSERT_TRUE(id);
    EXPECT_EQ(*id, i); // the lowest
    EXPECT_TRUE(ids.contains(i));
  }
  EXPECT_EQ(ids.size(), count);
  EXPECT_EQ(ids.try_allocate().error(), error::capacity_exceeded);
  EXPECT_EQ(ids.try_allocate_next().error(), error::capacity_exceeded);
  for (const std::size_t i : {count - 1U, count / 2U, std::size_t{0}}) {
    ids.release(i);
    EXPECT_FALSE(ids.contains(i));
    const auto again = ids.try_allocate();
    ASSERT_TRUE(again);
    EXPECT_EQ(*again, i);
  }
  for (std::size_t i = 0; i < count; ++i) {
    ids.release(i);
  }
  EXPECT_EQ(ids.size(), 0U);
}

TEST(IdAllocatorTest, UsesEveryId) {
  uses_every_id(reloco::inline_id_allocator<1>());
  uses_every_id(reloco::inline_id_allocator<63>());
  uses_every_id(reloco::inline_id_allocator<64>());
  uses_every_id(reloco::inline_id_allocator<65>());
  uses_every_id(reloco::inline_id_allocator<1000>());
  reloco::array<reloco::id_word, reloco::id_words_for(300)> words;
  uses_every_id(reloco::id_allocator(words.as_span(), 300));
  uses_every_id(reloco::id_allocator(words.as_span(), 10)); // fewer than there is room for
}

TEST(IdAllocatorTest, LowestAfterReleases) {
  const reloco::inline_id_allocator<256> ids;
  for (int i = 0; i < 200; ++i) {
    ASSERT_TRUE(ids.try_allocate());
  }
  ids.release(130);
  ids.release(7);
  ids.release(70);
  for (const std::size_t expected : {7U, 70U, 130U, 200U}) {
    const auto id = ids.try_allocate();
    ASSERT_TRUE(id);
    EXPECT_EQ(*id, expected);
  }
}

TEST(IdAllocatorTest, NextGoesAround) {
  const reloco::inline_id_allocator<70> ids;
  for (std::size_t i = 0; i < 200; ++i) {
    const auto id = ids.try_allocate_next();
    ASSERT_TRUE(id);
    EXPECT_EQ(*id, i % 70U);
    ids.release(*id);
  }
  ASSERT_TRUE(ids.reserve(61)); // 200 % 70 is 60
  EXPECT_EQ(ids.try_allocate_next().value_or(99), 60U);
  EXPECT_EQ(ids.try_allocate_next().value_or(99), 62U);
}

TEST(IdAllocatorTest, Reserve) {
  const reloco::inline_id_allocator<100> ids;
  ASSERT_TRUE(ids.reserve(0));
  ASSERT_TRUE(ids.reserve(99));
  EXPECT_EQ(ids.reserve(99).error(), error::already_exists);
  EXPECT_EQ(ids.reserve(100).error(), error::out_of_bounds);
  EXPECT_FALSE(ids.contains(100));
  EXPECT_EQ(ids.try_allocate().value_or(99), 1U);
  EXPECT_EQ(ids.size(), 3U);
}

TEST(IdAllocatorTest, Lease) {
  const reloco::inline_id_allocator<4> ids;
  {
    auto first = ids.try_lease();
    ASSERT_TRUE(first);
    EXPECT_EQ(first->id(), 0U);
    const auto moved = std::move(*first);
    EXPECT_EQ(moved.id(), 0U);
    EXPECT_EQ(ids.size(), 1U);
  }
  EXPECT_EQ(ids.size(), 0U);
  auto kept = ids.try_lease();
  ASSERT_TRUE(kept);
  const std::size_t id = std::move(*kept).keep();
  EXPECT_TRUE(ids.contains(id));
}

TEST(IdAllocatorTest, ThreadsNeverShareAnId) {
  static constexpr std::size_t count = 130;
  static constexpr int rounds = 20'000;
  const reloco::inline_id_allocator<count> ids;
  reloco::array<std::atomic<int>, count> owners{};
  std::atomic<int> clashes{0};
  with_threads([&](scoped_threads &threads) {
    for (int t = 0; t < 4; ++t) {
      threads.spawn([&, t]() noexcept {
        std::array<std::size_t, 30> mine{};
        for (int i = 0; i < rounds / 30; ++i) {
          for (std::size_t &id : mine) { // 120 of 130 at most, so there always is one
            const auto got = t % 2 == 0 ? ids.try_allocate() : ids.try_allocate_next();
            id = got ? *got : count;
            if (id == count) {
              ++clashes;
            } else if (owners[id].fetch_add(1) != 0) {
              ++clashes;
            }
          }
          for (const std::size_t id : mine) {
            if (id != count) {
              owners[id].fetch_sub(1);
              ids.release(id);
            }
          }
        }
      });
    }
  });
  EXPECT_EQ(clashes.load(), 0);
  EXPECT_EQ(ids.size(), 0U);
}

TEST(IdAllocatorDeathTest, Misuse) {
  const reloco::inline_id_allocator<10> ids;
  EXPECT_DEATH(ids.release(3), "");
  EXPECT_DEATH(ids.release(10), "");
}

} // namespace
