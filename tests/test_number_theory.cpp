// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// number_theory.hpp, line_fit.hpp and curve.hpp, against slower ways to the same results.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/curve.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/line_fit.hpp>
#include <reloco/number_theory.hpp>
#include <reloco/random.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <vector>

namespace {

using reloco::error;
using reloco::point2i;
constexpr std::uint64_t most = ~std::uint64_t{0};

static_assert(reloco::gcd(12, 18) == 6);
static_assert(reloco::is_prime(97) && !reloco::is_prime(1) && !reloco::is_prime(91));

TEST(NumberTheory, MulDiv) {
  reloco::xoshiro256ss random(1);
  for (int i = 0; i < 300000; ++i) {
    const std::uint64_t q = random.next() >> random.next() % 64U;
    const std::uint64_t c = random.next() >> random.next() % 64U | 1U;
    const std::uint64_t rest = random.next() % c;
    const reloco::detail::wide_uint n = reloco::detail::wide_product(q, c);
    const std::uint64_t low = n.low + rest;
    const auto divided = reloco::detail::wide_divide({n.high + (low < rest ? 1U : 0U), low}, c);
    ASSERT_EQ(divided.quotient, q);
    ASSERT_EQ(divided.remainder, rest);
    const std::uint64_t a = random.next() % 1000;
    const std::uint64_t b = random.next() % 1000;
    const std::uint64_t d = 1 + random.next() % 1000;
    ASSERT_EQ(reloco::mul_div(a, b, d).value_or(~std::uint64_t{0}), (2 * a * b + d) / (2 * d));
    ASSERT_EQ(reloco::mul_div(a, b, d, reloco::rounding::down).value_or(~std::uint64_t{0}), a * b / d);
    ASSERT_EQ(reloco::mul_div(a, b, d, reloco::rounding::up).value_or(~std::uint64_t{0}), (a * b + d - 1) / d);
  }
  EXPECT_EQ(reloco::mul_div(most, most, most).value_or(0), most);
  EXPECT_EQ(reloco::mul_div(most, most - 1, most).value_or(0), most - 1);
  EXPECT_EQ(reloco::mul_div(most, 2, 1).error(), error::integer_overflow);
  EXPECT_EQ(reloco::mul_div(most, most, most - 1).error(), error::integer_overflow);
  EXPECT_EQ(reloco::mul_div(1, 1, 0).error(), error::division_by_zero);
}

TEST(NumberTheory, DivisorsAndInverses) {
  for (std::uint64_t a = 0; a < 120; ++a) {
    for (std::uint64_t b = 0; b < 120; ++b) {
      ASSERT_EQ(reloco::gcd(a, b), std::gcd(a, b));
      ASSERT_EQ(reloco::lcm(a, b).value_or(~std::uint64_t{0}), std::lcm(a, b));
      if (b == 0) {
        continue;
      }
      std::uint64_t expected = most;
      for (std::uint64_t x = 0; x < b && expected == most; ++x) {
        expected = a * x % b == 1 % b ? x : expected;
      }
      ASSERT_EQ(reloco::mod_inverse(a, b).value_or(~std::uint64_t{0}), expected) << a << " " << b;
      std::uint64_t power = 1 % b;
      for (std::uint64_t e = 0; e < 12; ++e) {
        ASSERT_EQ(reloco::mod_pow(a, e, b), power);
        power = power * a % b;
      }
    }
  }
  reloco::xoshiro256ss random(2);
  for (int i = 0; i < 20000; ++i) {
    const std::uint64_t m = random.next() | 1U;
    const std::uint64_t a = random.next();
    const auto inverse = reloco::mod_inverse(a, m);
    ASSERT_EQ(inverse.has_value(), reloco::gcd(a, m) == 1);
    ASSERT_TRUE(!inverse || (*inverse < m && reloco::mod_mul(a, *inverse, m) == 1));
  }
  EXPECT_EQ(reloco::lcm(most, most - 1).error(), error::integer_overflow);
}

TEST(NumberTheory, Primes) {
  std::vector<char> composite(100000);
  for (std::size_t p = 2; p < composite.size(); ++p) {
    for (std::size_t k = p * p; composite.at(p) == 0 && k < composite.size(); k += p) {
      composite.at(k) = 1;
    }
    ASSERT_EQ(reloco::is_prime(p), composite.at(p) == 0) << p;
  }
  EXPECT_FALSE(reloco::is_prime(0));
  EXPECT_TRUE(reloco::is_prime(18446744073709551557U)); // the largest of 64 bits
  EXPECT_TRUE(reloco::is_prime((std::uint64_t{1} << 61U) - 1));
  EXPECT_FALSE(reloco::is_prime(3215031751U));          // passes for 2, 3, 5 and 7
  EXPECT_FALSE(reloco::is_prime(3825123056546413051U)); // passes up to 23
  EXPECT_FALSE(reloco::is_prime(4294967291U * std::uint64_t{4294967279U}));
}

/** @brief |a - b| of fractions with small numbers, as top and bottom. */
reloco::fraction off_by(const reloco::fraction &a, const reloco::fraction &b) {
  const std::uint64_t x = reloco::saturating_product(a.top, b.bottom);
  const std::uint64_t y = reloco::saturating_product(b.top, a.bottom);
  return {x > y ? x - y : y - x, a.bottom * b.bottom};
}

TEST(NumberTheory, NearestFraction) {
  reloco::xoshiro256ss random(3);
  for (int i = 0; i < 20000; ++i) {
    const reloco::fraction f{random.next() % 200, 1 + random.next() % 200};
    const std::uint64_t max_bottom = 1 + random.next() % 25;
    const std::uint64_t max_top = i % 2 == 0 ? most : random.next() % 25;
    const auto found = reloco::nearest_fraction(f.top, f.bottom, max_bottom, max_top);
    if (f.top / f.bottom > max_top) {
      ASSERT_EQ(found.error(), error::integer_overflow);
      continue;
    }
    ASSERT_TRUE(found);
    ASSERT_TRUE(found->bottom != 0 && found->bottom <= max_bottom && found->top <= max_top);
    ASSERT_EQ(reloco::gcd(found->top, found->bottom), 1U);
    const reloco::fraction off = off_by(*found, f);
    for (std::uint64_t b = 1; b <= max_bottom; ++b) {
      const std::uint64_t whole = reloco::saturating_product(f.top, b) / f.bottom;
      for (std::uint64_t t = whole; t - whole <= 1 && t <= max_top; ++t) {
        const reloco::fraction other = off_by({t, b}, f);
        ASSERT_LE(off.top * other.bottom, other.top * off.bottom)
            << f.top << "/" << f.bottom << " up to " << max_top << "/" << max_bottom << ": " << found->top << "/"
            << found->bottom << " but " << t << "/" << b;
      }
    }
  }
  const auto sound = reloco::nearest_fraction(48000, 44100, 100);
  ASSERT_TRUE(sound);
  EXPECT_EQ(sound->top, 86U);
  EXPECT_EQ(sound->bottom, 79U);
  const auto large = reloco::nearest_fraction(most, most - 1, 1000);
  ASSERT_TRUE(large);
  EXPECT_EQ(large->top, large->bottom);
  EXPECT_EQ(reloco::nearest_fraction(1, 0, 5).error(), error::invalid_argument);
}

TEST(NumberTheory, Congruences) {
  for (std::uint64_t m = 1; m < 14; ++m) {
    for (std::uint64_t n = 1; n < 14; ++n) {
      for (std::uint64_t r = 0; r < m; ++r) {
        for (std::uint64_t s = 0; s < n; ++s) {
          const std::uint64_t all = std::lcm(m, n);
          std::uint64_t expected = most;
          for (std::uint64_t x = 0; x < all && expected == most; ++x) {
            expected = x % m == r && x % n == s ? x : expected;
          }
          const auto both = reloco::solve_congruences({r, m}, {s, n});
          ASSERT_EQ(both.has_value(), expected != most);
          ASSERT_TRUE(!both || (both->rest == expected && both->divisor == all));
        }
      }
    }
  }
  const std::uint64_t p = 4294967291U;
  const std::uint64_t q = 4294967279U;
  const auto both = reloco::solve_congruences({p - 1, p}, {5, q});
  ASSERT_TRUE(both);
  EXPECT_EQ(both->rest % p, p - 1);
  EXPECT_EQ(both->rest % q, 5U);
}

TEST(LineFit, LeastSquares) {
  reloco::xoshiro256ss random(4);
  for (int i = 0; i < 3000; ++i) {
    const std::size_t n = 2 + random.next() % 20;
    reloco::line_fit fit;
    reloco::line_fit first;
    reloco::line_fit rest;
    double sx = 0;
    double sy = 0;
    double sxx = 0;
    double sxy = 0;
    bool line = false;
    std::int32_t x0 = 0;
    fit.add(77, 99);
    for (std::size_t k = 0; k < n; ++k) {
      const auto x = static_cast<std::int32_t>(random.next() % 2001) - 1000;
      const auto y = static_cast<std::int32_t>(random.next() % 200001) - 100000;
      fit.add(x, y);
      (k % 2 == 0 ? first : rest).add(x, y);
      line = line || (k != 0 && x != x0);
      x0 = x;
      sx += x;
      sy += y;
      sxx += double{1} * x * x;
      sxy += double{1} * x * y;
    }
    fit.remove(77, 99);
    first.merge(rest);
    const double count = static_cast<double>(n);
    const double slope = (count * sxy - sx * sy) / (count * sxx - sx * sx);
    if (!line) {
      continue;
    }
    const std::int64_t at = static_cast<std::int64_t>(random.next() % 4001) - 2000;
    const auto y = fit.at(at);
    const auto rise = fit.slope(16);
    ASSERT_TRUE(y && rise);
    ASSERT_NEAR(static_cast<double>(*y), sy / count + slope * (static_cast<double>(at) - sx / count), 0.51);
    ASSERT_NEAR(static_cast<double>(*rise), slope * 65536, 0.6);
    ASSERT_EQ(first.at(at).value_or(0), *y);
  }
  reloco::line_fit fit;
  EXPECT_EQ(fit.at(0).error(), error::invalid_state);
  fit.add(5, 5);
  fit.add(5, 6);
  EXPECT_EQ(fit.slope().error(), error::invalid_state);
  fit.clear();
  constexpr std::int32_t low = std::numeric_limits<std::int32_t>::min();
  constexpr std::int32_t high = std::numeric_limits<std::int32_t>::max();
  for (int i = 0; i < 1000; ++i) {
    fit.add(low, low);
    fit.add(high, high);
  }
  EXPECT_EQ(fit.slope(32).value_or(0), std::int64_t{1} << 32U);
  EXPECT_EQ(fit.at(12345).value_or(0), 12345);
}

TEST(Curve, ThroughAllPoints) {
  reloco::xoshiro256ss random(5);
  for (int i = 0; i < 4000; ++i) {
    const bool rises = i % 2 == 0;
    const std::uint64_t step = i % 3 == 0 ? 100000000 : 200;
    std::vector<point2i> points;
    std::int64_t x = -1000000000;
    std::int64_t y = -1000000000;
    const std::size_t n = 1 + random.next() % 8;
    for (std::size_t k = 0; k < n; ++k) {
      points.push_back({static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)});
      x += static_cast<std::int64_t>(1 + (random.next() % step >> random.next() % 20));
      const auto by = static_cast<std::int64_t>(random.next() % step >> random.next() % 20);
      y += rises || random.next() % 2 == 0 ? by : -by;
    }
    const auto made = reloco::curve::try_create(points);
    ASSERT_TRUE(made);
    for (const point2i &p : points) {
      ASSERT_EQ(made->linear(p.x), p.y);
      ASSERT_EQ(made->smooth(p.x), p.y);
    }
    ASSERT_EQ(made->linear(-2000000000), points.at(0).y);
    ASSERT_EQ(made->smooth(2000000000), points.at(n - 1).y);
    for (std::size_t k = 1; k < n; ++k) {
      const point2i a = points.at(k - 1);
      const point2i b = points.at(k);
      std::int32_t last = a.y;
      const std::int64_t width = std::int64_t{b.x} - a.x;
      for (int part = 0; part <= 20; ++part) {
        const auto at = static_cast<std::int32_t>(a.x + width * part / 20);
        const double expected = a.y + static_cast<double>(b.y - a.y) * (at - a.x) / static_cast<double>(width);
        ASSERT_NEAR(made->linear(at), expected, 0.51);
        const std::int32_t now = made->smooth(at);
        ASSERT_TRUE(b.y >= a.y ? now + 1 >= last && now <= b.y : now - 1 <= last && now >= b.y);
        last = now;
      }
    }
  }
}

TEST(Curve, IsSmooth) {
  // A parabola from its points at 0, 100, ... : much nearer than with straight lines.
  std::vector<point2i> points;
  for (std::int32_t x = 0; x <= 2000; x += 100) {
    points.push_back({x, x * x});
  }
  const auto made = reloco::curve::try_create(points);
  ASSERT_TRUE(made);
  for (std::int32_t x = 100; x < 1900; ++x) {
    ASSERT_NEAR(made->smooth(x), x * x, 1) << x;
  }
  EXPECT_EQ(made->linear(1050) - 1050 * 1050, 2500);
  const reloco::array<point2i, 2> bad{{{5, 1}, {5, 2}}};
  EXPECT_EQ(reloco::curve::try_create(bad.as_span()).error(), error::invalid_argument);
  EXPECT_EQ(reloco::curve::try_create(bad.as_span().first(0)).error(), error::invalid_argument);
  EXPECT_TRUE(reloco::curve::try_create(bad.as_span().first(1)));
}

} // namespace
