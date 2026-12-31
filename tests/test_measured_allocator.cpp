// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// measured_allocator.hpp: that the numbers are right after each way to get, change and give back memory.

#include <gtest/gtest.h>

#include "given_allocator.hpp"

#include <reloco/default_allocator.hpp>
#include <reloco/measured_allocator.hpp>
#include <reloco/random.hpp>
#include <reloco/string.hpp>
#include <reloco/vector.hpp>

#include <cstring>
#include <thread>
#include <vector>

namespace {

using reloco::default_allocator;
using reloco::measured_allocator;

/** Vectors grow, shrink and end: what is live is what they have, and in the end nothing. */
TEST(MeasuredAllocator, CountsWhatContainersHave) {
  measured_allocator a("test", default_allocator());
  {
    reloco::vector<std::uint32_t> v(a.ref());
    ASSERT_TRUE(v.try_reserve(100));
    const auto s = a.stats();
    EXPECT_EQ(s.blocks, 1U);
    EXPECT_EQ(s.live, v.capacity() * sizeof(std::uint32_t));
    EXPECT_EQ(s.allocations, 1U);
    for (std::uint32_t i = 0; i < 1000; ++i) {
      ASSERT_TRUE(v.try_push_back(i));
      ASSERT_EQ(a.stats().live, v.capacity() * sizeof(std::uint32_t));
    }
    EXPECT_EQ(a.stats().blocks, 1U);
    EXPECT_EQ(v[999], 999U);
  }
  EXPECT_EQ(a.stats().live, 0U);
  EXPECT_EQ(a.stats().blocks, 0U);
  EXPECT_GE(a.stats().peak, 4000U);
  EXPECT_EQ(a.stats().failures, 0U);
  a.reset_peak();
  EXPECT_EQ(a.stats().peak, 0U);
  EXPECT_EQ(a.name(), reloco::string_view("test"));
}

/** Nothing above the limit, also not by growing; what was there stays. */
TEST(MeasuredAllocator, KeepsToItsLimit) {
  measured_allocator a("small", default_allocator(), 64);
  reloco::vector<std::byte> v(a.ref());
  ASSERT_TRUE(v.try_resize(64));
  v[63] = std::byte{7};
  EXPECT_FALSE(v.try_reserve(65));
  EXPECT_EQ(a.stats().failures, 1U);
  EXPECT_EQ(a.stats().live, 64U);
  EXPECT_EQ(v[63], std::byte{7});
  reloco::vector<std::byte> other(a.ref());
  EXPECT_FALSE(other.try_reserve(1));
  v = reloco::vector<std::byte>(a.ref());
  EXPECT_TRUE(other.try_reserve(64));
  EXPECT_LE(a.stats().peak, 64U);
}

/** One on top of another: the lower one sees the sum. */
TEST(MeasuredAllocator, OneInAnother) {
  measured_allocator whole("whole", default_allocator());
  measured_allocator part("part", whole.ref(), 1000);
  reloco::vector<std::byte> a(whole.ref());
  reloco::vector<std::byte> b(part.ref());
  ASSERT_TRUE(a.try_reserve(300) && b.try_reserve(200));
  EXPECT_EQ(part.stats().live, b.capacity());
  EXPECT_EQ(whole.stats().live, a.capacity() + b.capacity());
}

/** An allocator below that cannot resize, and one that fails: the bytes are copied, and nothing is counted twice. */
TEST(MeasuredAllocator, BelowWithoutReallocate) {
  measured_allocator a("test", given_allocator<71>());
  RELOCO_UNSAFE("each block is used within its size and freed once") {
    auto p = a.ref().allocate(16, 8);
    ASSERT_TRUE(p);
    std::memset(p->ptr, 0x5A, 16);
    EXPECT_FALSE(a.ref().expand_in_place(p->ptr, 16, 32));
    EXPECT_EQ(a.stats().live, 16U);
    p = a.ref().reallocate(p->ptr, 16, 4096, 8);
    ASSERT_TRUE(p);
    EXPECT_EQ(std::memcmp(p->ptr, "\x5A\x5A\x5A\x5A\x5A\x5A\x5A\x5A\x5A\x5A\x5A\x5A\x5A\x5A\x5A\x5A", 16), 0);
    EXPECT_EQ(a.stats().live, 4096U);
    EXPECT_EQ(a.stats().blocks, 1U);
    blocks_left<71> = 0;
    EXPECT_FALSE(a.ref().reallocate(p->ptr, 4096, 8192, 8));
    EXPECT_FALSE(a.ref().allocate(1, 1));
    blocks_left<71> = -1;
    EXPECT_EQ(a.stats().failures, 2U);
    EXPECT_EQ(a.stats().live, 4096U);
    a.ref().deallocate(p->ptr, 4096);
  }
  EXPECT_EQ(a.stats().live, 0U);
  EXPECT_EQ(a.stats().blocks, 0U);
}

/** Many threads at once, with a limit: never more than that, and 0 in the end. */
TEST(MeasuredAllocator, ManyThreads) {
  constexpr std::size_t limit = 20'000;
  measured_allocator a("shared", default_allocator(), limit);
  std::vector<std::thread> all;
  for (unsigned t = 0; t < 4; ++t) {
    all.emplace_back([&a, t] {
      reloco::xoshiro256ss random(std::uint64_t{t} + 1U);
      for (int i = 0; i < 2000; ++i) {
        reloco::vector<std::byte> v(a.ref());
        (void)v.try_reserve(static_cast<std::size_t>(random() % 9000U));
        (void)v.try_reserve(static_cast<std::size_t>(random() % 9000U));
      }
    });
  }
  for (std::thread &t : all) {
    t.join();
  }
  EXPECT_EQ(a.stats().live, 0U);
  EXPECT_EQ(a.stats().blocks, 0U);
  EXPECT_LE(a.stats().peak, limit);
  EXPECT_GT(a.stats().peak, 0U);
}

} // namespace
