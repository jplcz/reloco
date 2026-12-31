// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/sketch.hpp>
#include <reloco/string_view.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <random>

namespace {

using number = std::uint64_t;

template <unsigned P> void counts_different() {
  const double expected = 1.04 / std::sqrt(static_cast<double>(1U << P));
  double squares = 0;
  double sum = 0;
  int n = 0;
  for (number seed = 0; seed < 40; ++seed) {
    reloco::hyperloglog<number, P> all;
    number next = 1;
    for (number i = 1; i <= 200'000; ++i) {
      all.add(i << 20U | seed);
      if (i == next) {
        const double off = static_cast<double>(all.estimate()) / static_cast<double>(i) - 1;
        if (i * 50 < (1U << P)) {
          // Only values that share a register are guessed at: this many, give or take.
          EXPECT_LE(std::fabs(off), 5 / std::sqrt(2.0 * (1U << P)) + 1.0 / static_cast<double>(i)) << P << " " << i;
        } else {
          EXPECT_LT(std::fabs(off), 5 * expected) << P << " " << i;
          squares += off * off;
          sum += off;
          ++n;
        }
        next = next + next / 2 + 1;
      }
    }
  }
  EXPECT_LT(std::sqrt(squares / n), 1.1 * expected) << P;
  EXPECT_LT(std::fabs(sum / n), 0.3 * expected) << P; // neither too many nor too few, also in between
}

TEST(Hyperloglog, IsNearEnough) {
  counts_different<8>();
  counts_different<12>();
  counts_different<14>();
}

// So few registers scatter more than the formula says, and more upwards; the same with random numbers as hashes.
TEST(Hyperloglog, FewRegisters) {
  double squares = 0;
  constexpr number rounds = 500;
  for (number seed = 0; seed < rounds; ++seed) {
    reloco::hyperloglog<number, 4> h;
    for (number i = 1; i <= 2000; ++i) {
      h.add(i << 20U | seed);
    }
    const double off = static_cast<double>(h.estimate()) / 2000 - 1;
    squares += off * off;
  }
  EXPECT_NEAR(std::sqrt(squares / rounds), 0.30, 0.05);
}

TEST(Hyperloglog, LargeNumbersAndLimits) {
  // Registers as so many values leave them, about: all the same is close to the middle.
  reloco::hyperloglog<number, 10> h;
  reloco::array<std::uint8_t, 1024> r{};
  EXPECT_EQ(h.estimate(), 0U);
  for (unsigned i = 1; i <= 55; ++i) {
    r.as_span().fill(static_cast<std::uint8_t>(i));
    ASSERT_TRUE(h.load(r));
    const double wanted = 0.7213475 * 1024 * std::pow(2.0, i);
    if (i <= 47) {
      EXPECT_NEAR(static_cast<double>(h.estimate()) / wanted, 1.0, 1e-3) << i;
    } else {
      EXPECT_GT(static_cast<double>(h.estimate()), wanted / 1000) << i;
    }
  }
  r[3] = 56;
  EXPECT_FALSE(h.load(r));
  reloco::hyperloglog<number, 16> full;
  full.add_hash(0);
  EXPECT_EQ(full.registers()[0], 49);
  EXPECT_EQ(full.estimate(), 1U);
  full.clear();
  EXPECT_EQ(full.estimate(), 0U);
}

TEST(Hyperloglog, Merge) {
  reloco::hyperloglog<number> a;
  reloco::hyperloglog<number> b;
  reloco::hyperloglog<number> both;
  for (number i = 0; i < 30'000; ++i) {
    (i % 3 == 0 ? a : b).add(i);
    a.add(i / 2);
    both.add(i);
  }
  a.merge(b);
  EXPECT_TRUE(a.registers() == both.registers());
  reloco::hyperloglog<reloco::string_view> names;
  names.add("a");
  names.add("a");
  names.add("b");
  EXPECT_EQ(names.estimate(), 2U);
}

TEST(CountMinSketch, NeverTooFew) {
  std::mt19937 random(5);
  std::map<number, std::uint32_t> real;
  reloco::count_min_sketch<number, 512, 4> sketch;
  reloco::count_min_sketch<number, 512, 4> other;
  constexpr unsigned n = 100'000;
  for (unsigned i = 0; i < n; ++i) {
    // Few that come often, and many that seldom do.
    const number value = random() % 2 == 0 ? random() % 10 : random() % 20'000;
    ++real[value];
    if (i % 2 == 0) {
      EXPECT_GE(sketch.add(value), 1U);
    } else {
      (void)other.add(value);
    }
  }
  sketch.merge(other);
  EXPECT_EQ(sketch.total(), n);
  std::size_t far_off = 0;
  for (const auto &[value, count] : real) {
    const std::uint32_t got = sketch.estimate(value);
    ASSERT_GE(got, count);
    far_off += got - count > 2.72 * n / 512 ? 1U : 0U;
  }
  EXPECT_LT(far_off, real.size() / 50);
}

TEST(CountMinSketch, Counters) {
  reloco::count_min_sketch<reloco::string_view, 64, 3, std::uint8_t> s;
  EXPECT_EQ(s.estimate("a"), 0U);
  EXPECT_EQ(s.add("a", 200), 200U);
  EXPECT_EQ(s.add("a", 100), 255U);
  EXPECT_EQ(s.total(), 300U);
  s.fade();
  EXPECT_EQ(s.estimate("a"), 127U);
  s.clear();
  EXPECT_EQ(s.estimate("a"), 0U);
  EXPECT_EQ(s.total(), 0U);
}

TEST(MinHash, HowMuchIsTheSame) {
  for (const std::uint32_t same : {0U, 100U, 500U, 900U, 1000U}) {
    reloco::min_hash<std::uint32_t, 1024> a;
    reloco::min_hash<std::uint32_t, 1024> b;
    reloco::min_hash<std::uint32_t, 1024> both;
    for (std::uint32_t i = 0; i < 1000; ++i) {
      a.add(i);
      a.add(i);
      const std::uint32_t other = i < same ? i : i + 5000;
      b.add(other);
      both.add(i);
      both.add(other);
    }
    const unsigned expected = same * 1000 / (2000 - same);
    EXPECT_NEAR(a.likeness(b), expected, 50);
    EXPECT_EQ(a.likeness(b), b.likeness(a));
    EXPECT_EQ(a.likeness(a), 1000U);
    a.merge(b);
    EXPECT_EQ(a.likeness(both), 1000U);
    reloco::min_hash<std::uint32_t, 1024> loaded;
    loaded.load(a.numbers());
    EXPECT_EQ(loaded.likeness(both), 1000U);
    a.clear();
    EXPECT_EQ(a.likeness(reloco::min_hash<std::uint32_t, 1024>()), 1000U);
  }
}

} // namespace
