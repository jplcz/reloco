// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// known_bits.hpp: tried with everything that can be known about numbers of 4 bits.

#include <gtest/gtest.h>

#include <reloco/known_bits.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace {

using reloco::known_bits;
using reloco::value_range;

constexpr unsigned width = 4;
constexpr std::uint64_t count = 16;

std::vector<known_bits> all_bits() {
  std::vector<known_bits> out;
  for (std::uint64_t zeros = 0; zeros < count; ++zeros) {
    for (std::uint64_t ones = 0; ones < count; ++ones) {
      if ((zeros & ones) == 0) {
        out.push_back(known_bits::of(width, zeros, ones));
      }
    }
  }
  return out;
}
std::vector<value_range> all_ranges() {
  std::vector<value_range> out;
  for (std::uint64_t first = 0; first < count; ++first) {
    for (std::uint64_t last = 0; last < count; ++last) {
      out.push_back(value_range::between(width, first, last));
    }
  }
  return out;
}
// The numbers that x allows, a bit for each.
template <typename Known> std::uint32_t set_of(const Known &x) {
  std::uint32_t s = 0;
  for (std::uint64_t v = 0; v < count; ++v) {
    s |= x.allows(v) ? 1U << v : 0U;
  }
  return s;
}
template <typename F> std::uint32_t image(std::uint32_t a, std::uint32_t b, F f) {
  std::uint32_t s = 0;
  for (std::uint64_t x = 0; x < count; ++x) {
    for (std::uint64_t y = 0; y < count; ++y) {
      s |= (a >> x & b >> y & 1U) != 0 ? 1U << (f(x, y) & (count - 1)) : 0U;
    }
  }
  return s;
}
// The best that can be known if it is one of these numbers.
known_bits best(std::uint32_t set) {
  std::uint64_t zeros = count - 1;
  std::uint64_t ones = count - 1;
  for (std::uint64_t v = 0; v < count; ++v) {
    if ((set >> v & 1U) != 0) {
      ones &= v;
      zeros &= ~v;
    }
  }
  return known_bits::of(width, zeros, ones);
}
std::int64_t with_sign(std::uint64_t v) {
  return v < 8 ? static_cast<std::int64_t>(v) : static_cast<std::int64_t>(v) - 16;
}

TEST(KnownBits, AllOperations) {
  const auto all = all_bits();
  for (const known_bits a : all) {
    const std::uint32_t sa = set_of(a);
    ASSERT_EQ(best(sa), a);
    ASSERT_EQ(~a, best(image(sa, 1, [](std::uint64_t x, std::uint64_t) { return ~x; })));
    for (const known_bits b : all) {
      const std::uint32_t sb = set_of(b);
      // These are the best that there is.
      ASSERT_EQ(a & b, best(image(sa, sb, [](std::uint64_t x, std::uint64_t y) { return x & y; })));
      ASSERT_EQ(a | b, best(image(sa, sb, [](std::uint64_t x, std::uint64_t y) { return x | y; })));
      ASSERT_EQ(a ^ b, best(image(sa, sb, [](std::uint64_t x, std::uint64_t y) { return x ^ y; })));
      ASSERT_EQ(a + b, best(image(sa, sb, [](std::uint64_t x, std::uint64_t y) { return x + y; })));
      ASSERT_EQ(a - b, best(image(sa, sb, [](std::uint64_t x, std::uint64_t y) { return x - y; })));
      ASSERT_EQ(a.either(b), best(sa | sb));
      ASSERT_EQ(a.both(b).has_value(), (sa & sb) != 0);
      if (const auto c = a.both(b); c.has_value()) {
        ASSERT_EQ(set_of(*c), sa & sb);
      }
      // A product is only not wrong.
      const std::uint32_t product = image(sa, sb, [](std::uint64_t x, std::uint64_t y) { return x * y; });
      ASSERT_EQ(product & ~set_of(a * b), 0U);
    }
    for (unsigned by = 0; by < width; ++by) {
      ASSERT_EQ(a.shifted_left(by), best(image(sa, 1, [by](std::uint64_t x, std::uint64_t) { return x << by; })));
      ASSERT_EQ(a.shifted_right(by), best(image(sa, 1, [by](std::uint64_t x, std::uint64_t) { return x >> by; })));
      ASSERT_EQ(a.shifted_right_signed(by), best(image(sa, 1, [by](std::uint64_t x, std::uint64_t) {
                  return static_cast<std::uint64_t>(with_sign(x) >> by);
                })));
    }
    for (std::uint64_t v = 0; v < count; ++v) {
      if (a.allows(v)) {
        ASSERT_TRUE(a.sign_extended(64).allows(static_cast<std::uint64_t>(with_sign(v))));
        ASSERT_TRUE(a.zero_extended(64).allows(v));
        ASSERT_TRUE(a.truncated(3).allows(v & 7U));
        ASSERT_LE(a.min_unsigned(), v);
        ASSERT_GE(a.max_unsigned(), v);
        ASSERT_EQ(v & ((1U << a.trailing_zeros()) - 1U), 0U);
        ASSERT_EQ(v >> (width - a.leading_zeros()), 0U);
      }
    }
  }
}
TEST(KnownBits, Of64Bits) {
  const auto aligned = known_bits::unknown(64) & known_bits::constant(64, ~std::uint64_t{7});
  EXPECT_EQ((aligned + known_bits::constant(64, 4)).trailing_zeros(), 2U);
  EXPECT_EQ((aligned * known_bits::constant(64, 4)).trailing_zeros(), 5U);
  EXPECT_EQ(known_bits::constant(64, 9).value(), 9U);
  EXPECT_EQ(known_bits::constant(64, 0).leading_zeros(), 64U);
  EXPECT_FALSE(aligned.value().has_value());
}

TEST(ValueRange, AllOperations) {
  const auto all = all_ranges();
  for (const value_range a : all) {
    const std::uint32_t sa = set_of(a);
    std::int64_t low = 100;
    std::int64_t high = -100;
    for (std::uint64_t v = 0; v < count; ++v) {
      if (a.allows(v)) {
        ASSERT_LE(a.min_unsigned(), v);
        ASSERT_GE(a.max_unsigned(), v);
        low = std::min(low, with_sign(v));
        high = std::max(high, with_sign(v));
      }
    }
    ASSERT_EQ(a.min_signed(), low);
    ASSERT_EQ(a.max_signed(), high);
    ASSERT_EQ(a.is_full(), sa == 0xFFFFU);
    ASSERT_EQ(sa & ~set_of(a.bits()), 0U);
    ASSERT_EQ(a.bits(), best(sa));
    for (const value_range b : all) {
      const std::uint32_t sb = set_of(b);
      // The ends of a sum are exact, so there is nothing in it that cannot be.
      ASSERT_EQ(set_of(a + b), image(sa, sb, [](std::uint64_t x, std::uint64_t y) { return x + y; }));
      ASSERT_EQ(set_of(a - b), image(sa, sb, [](std::uint64_t x, std::uint64_t y) { return x - y; }));
      const std::uint32_t product = image(sa, sb, [](std::uint64_t x, std::uint64_t y) { return x * y; });
      ASSERT_EQ(product & ~set_of(a * b), 0U);
      ASSERT_EQ(a.contains(b), (sb & ~sa) == 0);
      const std::uint32_t joined = set_of(a.either(b));
      ASSERT_EQ((sa | sb) & ~joined, 0U);
      ASSERT_EQ(a.both(b).has_value(), (sa & sb) != 0);
      if (const auto c = a.both(b); c.has_value()) {
        ASSERT_EQ(sa & sb & ~set_of(*c), 0U);
      }
      for (const value_range c : all) { // no shorter one has all of both
        if (((sa | sb) & ~set_of(c)) == 0) {
          ASSERT_LE((a.either(b).last() - a.either(b).first()) & 15U, (c.last() - c.first()) & 15U);
        }
      }
    }
  }
  for (const known_bits a : all_bits()) {
    ASSERT_EQ(set_of(a) & ~set_of(value_range::from(a)), 0U);
    for (const value_range c : all) {
      if ((set_of(a) & ~set_of(c)) == 0) {
        ASSERT_LE((value_range::from(a).last() - value_range::from(a).first()) & 15U, (c.last() - c.first()) & 15U);
      }
    }
  }
}
TEST(ValueRange, Of64Bits) {
  const auto x = value_range::between(64, ~std::uint64_t{0}, 1); // -1 to 1
  EXPECT_EQ(x.min_signed(), -1);
  EXPECT_EQ(x.max_signed(), 1);
  EXPECT_EQ((x + value_range::constant(64, 1)).max_unsigned(), 2U);
  EXPECT_TRUE((value_range::full(64) + x).is_full());
  EXPECT_TRUE((x * x).is_full());
  EXPECT_EQ((value_range::between(64, 2, 3) * value_range::between(64, 4, 5)).max_unsigned(), 15U);
}

} // namespace
