// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/random.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <numeric>

// Reference outputs from each generator's published implementation.
TEST(RandomTest, Splitmix64MatchesReference) {
  reloco::splitmix64 rng(1234567);
  EXPECT_EQ(6457827717110365317ULL, rng.next());
  EXPECT_EQ(3203168211198807973ULL, rng.next());
  EXPECT_EQ(9817491932198370423ULL, rng.next());
}

TEST(RandomTest, Xoshiro256ssMatchesReference) {
  auto rng = reloco::xoshiro256ss::from_state({1, 2, 3, 4});
  EXPECT_EQ(11520ULL, rng.next());
  EXPECT_EQ(0ULL, rng.next());
  EXPECT_EQ(1509978240ULL, rng.next());
  EXPECT_EQ(1215971899390074240ULL, rng.next());
}

TEST(RandomTest, Pcg32MatchesReference) {
  reloco::pcg32 rng(42, 54); // pcg32_srandom_r(&rng, 42u, 54u) in the PCG demo
  const std::array<std::uint32_t, 6> expected{0xa15c02b7u, 0x7b47f409u, 0xba1d3330u,
                                              0x83d2f293u, 0xbfa4784bu, 0xcbed606eu};
  for (const auto value : expected)
    EXPECT_EQ(value, rng.next());
}

TEST(RandomTest, JumpGivesDistinctDeterministicStreams) {
  reloco::xoshiro256ss a(7);
  reloco::xoshiro256ss b(7);
  b.jump();
  reloco::xoshiro256ss c(7);
  c.jump();
  EXPECT_NE(a.next(), b.next());
  (void)c.next();
  EXPECT_EQ(b.next(), c.next());
}

TEST(RandomTest, UniformBelowCoversRangeEvenly) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    reloco::xoshiro256ss rng(1);
    std::array<int, 6> counts{};
    static constexpr int draws = 60000;
    for (int i = 0; i < draws; ++i)
      ++counts[reloco::uniform_below(rng, 6)];
    for (const int c : counts) {
      EXPECT_GT(c, draws / 6 - 600);
      EXPECT_LT(c, draws / 6 + 600);
    }
    EXPECT_EQ(0u, reloco::uniform_below(rng, 1));
  }
}

TEST(RandomTest, UniformInHonoursInclusiveBoundsAndFullRanges) {
  reloco::pcg32 rng(3);
  bool saw_lo = false;
  bool saw_hi = false;
  for (int i = 0; i < 2000; ++i) {
    const int v = reloco::uniform_in(rng, -3, 3);
    ASSERT_GE(v, -3);
    ASSERT_LE(v, 3);
    saw_lo |= v == -3;
    saw_hi |= v == 3;
  }
  EXPECT_TRUE(saw_lo && saw_hi);
  EXPECT_EQ(5, reloco::uniform_in(rng, 5, 5));
  const auto i8 =
      reloco::uniform_in(rng, std::numeric_limits<std::int8_t>::min(), std::numeric_limits<std::int8_t>::max());
  (void)i8;
  const auto any = reloco::uniform_in(rng, std::numeric_limits<std::int64_t>::min(),
                                      std::numeric_limits<std::int64_t>::max()); // the whole range: no overflow
  (void)any;
}

TEST(RandomTest, Bernoulli) {
  reloco::xoshiro256ss rng(9);
  int heads = 0;
  for (int i = 0; i < 10000; ++i) {
    heads += reloco::bernoulli(rng, 1, 4) ? 1 : 0;
  }
  EXPECT_GT(heads, 2200);
  EXPECT_LT(heads, 2800);
  EXPECT_FALSE(reloco::bernoulli(rng, 0, 1000));
  EXPECT_TRUE(reloco::bernoulli(rng, 1000, 1000));
}

#ifdef RELOCO_ENABLE_FLOAT
TEST(RandomTest, UniformUnitAndBernoulli) {
  reloco::xoshiro256ss rng(9);
  int heads = 0;
  for (int i = 0; i < 10000; ++i) {
    const double u = reloco::uniform_unit(rng);
    ASSERT_GE(u, 0.0);
    ASSERT_LT(u, 1.0);
    heads += reloco::bernoulli(rng, 0.25) ? 1 : 0;
  }
  EXPECT_GT(heads, 2200);
  EXPECT_LT(heads, 2800);
  EXPECT_FALSE(reloco::bernoulli(rng, 0.0));
  EXPECT_TRUE(reloco::bernoulli(rng, 1.0));
}
#endif

TEST(RandomTest, ShufflePermutesAndIsSeedDeterministic) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    std::array<int, 20> a{};
    std::iota(a.begin(), a.end(), 0);
    auto b = a;
    reloco::xoshiro256ss r1(5);
    reloco::xoshiro256ss r2(5);
    reloco::shuffle(reloco::span<int>(a), r1);
    reloco::shuffle(reloco::span<int>(b), r2);
    EXPECT_EQ(a, b);
    auto sorted = a;
    std::sort(sorted.begin(), sorted.end());
    for (int i = 0; i < 20; ++i)
      EXPECT_EQ(i, sorted[static_cast<std::size_t>(i)]);
    std::array<int, 20> identity{};
    std::iota(identity.begin(), identity.end(), 0);
    EXPECT_NE(identity, a);
  }
}

TEST(RandomTest, WorksAsUniformRandomBitGenerator) {
  static_assert(reloco::pcg32::max() == 0xFFFFFFFFu);
  reloco::pcg32 rng(1);
  std::array<int, 5> v{1, 2, 3, 4, 5};
  std::shuffle(v.begin(), v.end(), rng);
  EXPECT_EQ(15, std::accumulate(v.begin(), v.end(), 0));
}
