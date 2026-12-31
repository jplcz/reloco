// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// sized_int.hpp: integers of a width that is known at run time.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/error.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/random.hpp>
#include <reloco/sized_int.hpp>
#include <reloco/span.hpp>

#include <cstdint>
#include <functional>
#include <string>

namespace {

using reloco::error;
using number = reloco::sized_int<128>;

static_assert((number::from_signed(12, -5) + number::from_unsigned(12, 4095)) == number::from_signed(12, -6));
static_assert(number::max_signed(7) == number::from_unsigned(7, 63));
static_assert(number::from_unsigned(100, 1).shifted_left(99).is_negative());

std::string text(const number &n, bool with_sign) {
  reloco::array<char, number::text_size> room{};
  const reloco::span<char> out(room);
  const auto written = with_sign ? n.write_signed(out) : n.write_unsigned(out);
  std::string s;
  for (const char c : *written) {
    s += c;
  }
  return s;
}

TEST(SizedInt, OfAnyWidthLikeOf64Bits) {
  reloco::xoshiro256ss random(6);
  for (int round = 0; round < 60000; ++round) {
    const auto w = static_cast<unsigned>(1 + reloco::uniform_below(random, 32));
    const std::uint64_t all = (std::uint64_t{1} << w) - 1U;
    const auto sign = [w](std::uint64_t v) noexcept {
      return static_cast<std::int64_t>((v ^ std::uint64_t{1} << (w - 1)) - (std::uint64_t{1} << (w - 1)));
    };
    const std::uint64_t x = random() >> reloco::uniform_below(random, 64) & all;
    const std::uint64_t y = random() >> reloco::uniform_below(random, 64) & all;
    const std::int64_t sx = sign(x);
    const std::int64_t sy = sign(y);
    const std::int64_t lowest = -(std::int64_t{1} << (w - 1));
    const number a = number::from_unsigned(w, x);
    const number b = number::from_signed(w, sy);
    ASSERT_EQ(b, number::from_unsigned(w, y));
    ASSERT_EQ(a.to_signed(), sx);
    const auto sum = reloco::checked_add(x, y);
    const auto product = reloco::checked_mul(x, y);
    const auto signed_product = reloco::checked_mul(sx, sy);
    ASSERT_TRUE(sum && product && signed_product);
    ASSERT_EQ((a + b).to_unsigned(), (x + y) & all);
    ASSERT_EQ((a - b).to_unsigned(), (x - y) & all);
    ASSERT_EQ((a * b).to_unsigned(), (x * y) & all);
    ASSERT_EQ((a & b).to_unsigned(), x & y);
    ASSERT_EQ((a | b).to_unsigned(), x | y);
    ASSERT_EQ((a ^ b).to_unsigned(), x ^ y);
    ASSERT_EQ((~a).to_unsigned(), ~x & all);
    ASSERT_EQ((-a).to_unsigned(), (0 - x) & all);
    ASSERT_EQ(a.checked_add_unsigned(b).has_value(), *sum <= all);
    ASSERT_EQ(a.checked_subtract_unsigned(b).has_value(), x >= y);
    ASSERT_EQ(a.checked_multiply_unsigned(b).has_value(), *product <= all);
    const auto fits = [lowest](std::int64_t v) noexcept { return v >= lowest && v < -lowest; };
    ASSERT_EQ(a.checked_add_signed(b).has_value(), fits(sx + sy));
    ASSERT_EQ(a.checked_subtract_signed(b).has_value(), fits(sx - sy));
    ASSERT_EQ(a.checked_multiply_signed(b).has_value(), fits(*signed_product));
    if (fits(*signed_product)) {
      ASSERT_EQ(a.checked_multiply_signed(b), number::from_signed(w, *signed_product));
    }
    if (y == 0) {
      ASSERT_EQ(a.divide_unsigned(b).error(), error::division_by_zero);
      ASSERT_EQ(a.remainder_signed(b).error(), error::division_by_zero);
    } else {
      ASSERT_EQ(a.divide_unsigned(b), number::from_unsigned(w, x / y));
      ASSERT_EQ(a.remainder_unsigned(b), number::from_unsigned(w, x % y));
      ASSERT_EQ(a.remainder_signed(b), number::from_signed(w, sx % sy));
      if (fits(sx / sy)) {
        ASSERT_EQ(a.divide_signed(b), number::from_signed(w, sx / sy));
      } else {
        ASSERT_EQ(a.divide_signed(b).error(), error::integer_overflow);
      }
    }
    const auto by = static_cast<unsigned>(reloco::uniform_below(random, 40));
    ASSERT_EQ(a.shifted_left(by).to_unsigned(), by >= w ? 0 : x << by & all);
    ASSERT_EQ(a.shifted_right(by).to_unsigned(), by >= w ? 0 : x >> by);
    ASSERT_EQ(a.shifted_right_signed(by).to_signed(), by >= w ? (sx < 0 ? -1 : 0) : sx >> by);
    ASSERT_EQ(a.compare_unsigned(b) < 0, x < y);
    ASSERT_EQ(a.compare_signed(b) < 0, sx < sy);
    ASSERT_EQ(a.sign_extended(100).to_signed(), sx);
    ASSERT_EQ(a.sign_extended(100).truncated(w), a);
    ASSERT_EQ(a.zero_extended(100).to_unsigned(), x);
    ASSERT_EQ(text(a, true), std::to_string(sx));
    ASSERT_EQ(text(a, false), std::to_string(x));
  }
}
TEST(SizedInt, WiderThan64Bits) {
  const auto a = number::parse(100, "0xFFFFFFFFFFFFFFFFFFFFFFFFF");
  ASSERT_TRUE(a);
  EXPECT_EQ(a->to_signed(), -1);
  EXPECT_EQ(a->to_unsigned().error(), error::out_of_range);
  EXPECT_EQ(a->count_ones(), 100U);
  EXPECT_EQ(text(*a, false), "1267650600228229401496703205375");
  EXPECT_EQ(text(number::min_signed(128), true), "-170141183460469231731687303715884105728");
  EXPECT_EQ(number::parse(128, "-170141183460469231731687303715884105728"), number::min_signed(128));
  EXPECT_EQ(number::parse(128, "-170141183460469231731687303715884105729").error(), error::out_of_range);
  EXPECT_EQ(number::parse(4, "16").error(), error::out_of_range);
  EXPECT_EQ(number::parse(4, "-9").error(), error::out_of_range);
  EXPECT_EQ(number::parse(4, "-8"), number::from_signed(4, -8));
  EXPECT_FALSE(number::parse(4, "").has_value());
  EXPECT_FALSE(number::parse(4, "-").has_value());
  const number one = number::from_unsigned(128, 1);
  EXPECT_EQ(one.shifted_left(90).trailing_zeros(), 90U);
  EXPECT_EQ(one.shifted_left(90).leading_zeros(), 37U);
  EXPECT_EQ(number(9).trailing_zeros(), 9U);
  EXPECT_EQ(one.shifted_left(90).divide_unsigned(one.shifted_left(70)), one.shifted_left(20));
  EXPECT_EQ(one.shifted_left(64).to_signed().error(), error::out_of_range);
  EXPECT_NE(std::hash<number>()(one), std::hash<number>()(one.truncated(64)));
}

} // namespace
