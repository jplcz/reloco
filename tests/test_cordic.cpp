// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/cordic.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>

namespace {

using reloco::angle32;

constexpr double circle = 4294967296.0;
const double tau = 2 * std::acos(-1.0);

double off_by(angle32 a, double radians) {
  const double d = static_cast<double>(a.raw()) - radians / tau * circle;
  return std::fabs(std::remainder(d, circle));
}

TEST(Cordic, Angles) {
  static_assert(angle32::from_degrees(90).raw() == 0x40000000U);
  static_assert(angle32::from_degrees(-90) == angle32::from_degrees(270));
  static_assert(angle32::from_degrees(1500, 1000) == angle32::from_degrees(15, 10));
  static_assert((angle32::from_degrees(10) - angle32::from_degrees(350)).degrees() == 20);
  static_assert((-angle32::from_degrees(30)).degrees(100) == -3000);
  static_assert(angle32::from_degrees(180).degrees() == -180);
  EXPECT_EQ(angle32::from_degrees(-123'456'789, 1'000'000).degrees(1'000'000), -123'456'789);
  EXPECT_LE(off_by(angle32::from_degrees(2'000'000'001, 4'000'000'000U), 2'000'000'001 / 4e9 / 360 * tau), 1.0);
}

TEST(Cordic, SineAndCosine) {
  constexpr auto right = reloco::sin_cos(angle32::from_degrees(90));
  static_assert(right.sin.raw() == 1 << 30 && right.cos.raw() <= 1 && right.cos.raw() >= -1);
  std::mt19937 random(3);
  double worst = 0;
  for (int i = 0; i < 300'000; ++i) {
    const auto raw = i < 4096 ? static_cast<std::uint32_t>(i) << 20U : static_cast<std::uint32_t>(random());
    const double a = raw / circle * tau;
    const auto got = reloco::sin_cos(angle32::from_raw(raw));
    worst = std::max({worst, std::fabs(got.sin.raw() - std::sin(a) * (1 << 30)),
                      std::fabs(got.cos.raw() - std::cos(a) * (1 << 30))});
  }
  EXPECT_LT(worst, 2.0);
}

TEST(Cordic, Polar) {
  static_assert(reloco::to_polar(3, 4).length == 5);
  static_assert(reloco::to_polar(0, 0).length == 0);
  std::mt19937 random(4);
  double angle = 0;
  double length = 0;
  for (unsigned i = 0; i < 300'000; ++i) {
    const unsigned shift = i % 31;
    const auto x = static_cast<std::int32_t>(static_cast<std::uint32_t>(random())) / (1 << shift);
    const auto y =
        static_cast<std::int32_t>(static_cast<std::uint32_t>(random())) / (1 << (i % 3 == 0 ? shift : i % 7));
    if (x == 0 && y == 0) {
      continue;
    }
    const auto got = reloco::to_polar(x, y);
    angle = std::max(angle, off_by(got.angle, std::atan2(y, x)));
    length = std::max(length, std::fabs(got.length - std::hypot(x, y)));
  }
  EXPECT_LT(angle, 2.0);
  EXPECT_LT(length, 0.51);
  for (const std::int32_t x : {INT32_MIN, -1, 0, 1, INT32_MAX}) {
    for (const std::int32_t y : {INT32_MIN, -1, 0, 1, INT32_MAX}) {
      if (x != 0 || y != 0) {
        const auto got = reloco::to_polar(x, y);
        EXPECT_LT(off_by(got.angle, std::atan2(y, x)), 2.0) << x << " " << y;
        EXPECT_LT(std::fabs(got.length - std::hypot(x, y)), 0.51) << x << " " << y;
      }
    }
  }
}

} // namespace
