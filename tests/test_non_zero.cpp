// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/non_zero.hpp>

#include <cstdint>
#include <type_traits>

using reloco::error;
using reloco::non_zero;

TEST(NonZeroTest, TryCreateSucceedsForNonZeroValue) {
  const auto result = non_zero<int>::try_create(42);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value().get(), 42);
}

TEST(NonZeroTest, TryCreateFailsForZero) {
  const auto result = non_zero<int>::try_create(0);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::invalid_argument);
}

TEST(NonZeroTest, UnsafeCreateWrapsTheValue) {

  const auto nz = non_zero<int>::unsafe_create(7);
  EXPECT_EQ(nz.get(), 7);
}

TEST(NonZeroTest, ImplicitConversionToUnderlyingType) {

  const auto nz = non_zero<int>::unsafe_create(5);
  const int value = nz;
  EXPECT_EQ(value, 5);
  EXPECT_EQ(nz + 1, 6);
}

TEST(NonZeroTest, Comparisons) {

  const auto a = non_zero<int>::unsafe_create(3);
  const auto b = non_zero<int>::unsafe_create(3);
  const auto c = non_zero<int>::unsafe_create(5);

  EXPECT_TRUE(a == b);
  EXPECT_FALSE(a == c);
  EXPECT_TRUE(a != c);
  EXPECT_TRUE(a < c);
  EXPECT_TRUE(c > a);
  EXPECT_TRUE(a <= b);
  EXPECT_TRUE(a >= b);
}

TEST(NonZeroTest, WorksWithDifferentIntegralTypes) {
  EXPECT_TRUE(non_zero<uint8_t>::try_create(1).has_value());
  EXPECT_FALSE(non_zero<uint8_t>::try_create(0).has_value());

  EXPECT_TRUE(non_zero<int64_t>::try_create(-1).has_value());
  EXPECT_FALSE(non_zero<int64_t>::try_create(0).has_value());
}

TEST(NonZeroTest, IsConstexprConstructible) {

  constexpr auto nz = non_zero<int>::unsafe_create(9);
  static_assert(nz.get() == 9, "non_zero<T>::get() must be usable in a constant expression");
}

TEST(NonZeroRustTest, CheckedAndSaturatingArithmetic) {
  using u8 = reloco::non_zero<std::uint8_t>;
  using i8 = reloco::non_zero<std::int8_t>;
  const u8 big = u8::try_create(200).value();
  EXPECT_FALSE(big.checked_add(100).has_value());
  EXPECT_EQ(big.checked_add(55)->get(), 255);
  EXPECT_EQ(big.saturating_add(100).get(), 255);
  EXPECT_FALSE(big.checked_mul(u8::try_create(2).value()).has_value());
  EXPECT_EQ(u8::try_create(2).value().checked_pow(7)->get(), 128);
  EXPECT_FALSE(u8::try_create(2).value().checked_pow(8).has_value());
  const i8 neg = i8::try_create(-100).value();
  EXPECT_EQ(neg.saturating_mul(i8::try_create(2).value()).get(), -128);
  EXPECT_EQ(neg.saturating_mul(i8::try_create(-2).value()).get(), 127);
  EXPECT_FALSE(i8::min_value().checked_abs().has_value());
  EXPECT_EQ(i8::min_value().unsigned_abs().get(), 128u);
  EXPECT_EQ(neg.checked_neg()->get(), 100);
  EXPECT_TRUE(neg.is_negative());
}

TEST(NonZeroRustTest, Bits) {
  const auto x = reloco::non_zero<std::uint32_t>::try_create(40).value(); // 0b101000
  EXPECT_EQ(x.leading_zeros(), 26u);
  EXPECT_EQ(x.trailing_zeros(), 3u);
  EXPECT_EQ(x.count_ones(), 2u);
  EXPECT_FALSE(x.is_power_of_two());
  EXPECT_TRUE(reloco::non_zero<std::uint32_t>::try_create(64).value().is_power_of_two());
  EXPECT_EQ(x.ilog2(), 5u);
  EXPECT_EQ(x.ilog10(), 1u);
  EXPECT_EQ(reloco::non_zero<std::uint64_t>::try_create(999).value().ilog10(), 2u);
}
