// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/duration.hpp>
#include <reloco/error.hpp>

#include <cstdint>

TEST(DurationTest, FromSecsRoundTrips) {
  auto d = reloco::duration::from_secs(5);
  EXPECT_EQ(d.as_secs(), 5u);
  EXPECT_EQ(d.subsec_nanos(), 0u);
}

TEST(DurationTest, FromMillisSplitsSecsAndNanos) {
  auto d = reloco::duration::from_millis(1'500);
  EXPECT_EQ(d.as_secs(), 1u);
  EXPECT_EQ(d.subsec_nanos(), 500'000'000u);
  EXPECT_EQ(d.subsec_millis(), 500u);
  EXPECT_EQ(d.as_millis(), 1'500u);
}

TEST(DurationTest, FromMicrosSplitsSecsAndNanos) {
  auto d = reloco::duration::from_micros(2'250'000);
  EXPECT_EQ(d.as_secs(), 2u);
  EXPECT_EQ(d.subsec_nanos(), 250'000'000u);
  EXPECT_EQ(d.subsec_micros(), 250'000u);
  EXPECT_EQ(d.as_micros(), 2'250'000u);
}

TEST(DurationTest, FromNanosSplitsSecsAndNanos) {
  auto d = reloco::duration::from_nanos(3'000'000'123);
  EXPECT_EQ(d.as_secs(), 3u);
  EXPECT_EQ(d.subsec_nanos(), 123u);
  EXPECT_EQ(d.as_nanos(), 3'000'000'123u);
}

TEST(DurationTest, IsZero) {
  EXPECT_TRUE(reloco::duration().is_zero());
  EXPECT_TRUE(reloco::duration::from_secs(0).is_zero());
  EXPECT_FALSE(reloco::duration::from_nanos(1).is_zero());
}

TEST(DurationTest, ComparisonOperators) {
  auto a = reloco::duration::from_millis(100);
  auto b = reloco::duration::from_millis(200);
  EXPECT_TRUE(a < b);
  EXPECT_TRUE(a <= b);
  EXPECT_TRUE(b > a);
  EXPECT_TRUE(b >= a);
  EXPECT_TRUE(a == reloco::duration::from_millis(100));
  EXPECT_TRUE(a != b);
  EXPECT_FALSE(a > b);
}

TEST(DurationTest, AdditionCarriesNanosOverflowIntoSecs) {
  auto a = reloco::duration::from_millis(700);
  auto b = reloco::duration::from_millis(500);
  auto c = a + b;
  EXPECT_EQ(c.as_secs(), 1u);
  EXPECT_EQ(c.subsec_nanos(), 200'000'000u);
}

TEST(DurationTest, ConstexprUsable) {
  constexpr auto d = reloco::duration::from_secs(1);
  static_assert(d.as_secs() == 1, "constexpr from_secs");
  SUCCEED();
}

TEST(DurationTest, CheckedAddCarriesNanosAndDetectsOverflow) {
  auto sum = reloco::duration::from_millis(1'600).checked_add(reloco::duration::from_millis(700));
  ASSERT_TRUE(sum.has_value());
  EXPECT_EQ(sum.value(), reloco::duration::from_millis(2'300));

  auto overflow = reloco::duration::max().checked_add(reloco::duration::from_nanos(1));
  ASSERT_FALSE(overflow.has_value());
  EXPECT_EQ(overflow.error(), reloco::error::integer_overflow);
  EXPECT_FALSE(reloco::duration::from_secs(UINT64_MAX).checked_add(reloco::duration::from_secs(1)).has_value());
}

TEST(DurationTest, SaturatingArithmeticClampsInsteadOfWrapping) {
  const auto one = reloco::duration::from_secs(1);
  EXPECT_EQ(reloco::duration::max().saturating_add(one), reloco::duration::max());
  EXPECT_EQ(reloco::duration::max() + one, reloco::duration::max());
  EXPECT_EQ(one.saturating_sub(reloco::duration::from_secs(5)), reloco::duration());
  EXPECT_EQ(reloco::duration::from_secs(5).saturating_sub(one), reloco::duration::from_secs(4));
  EXPECT_EQ(reloco::duration::max().saturating_mul(2), reloco::duration::max());
}

TEST(DurationTest, CheckedMulCarriesAndDetectsOverflow) {
  auto p = reloco::duration::from_millis(1'500).checked_mul(3);
  ASSERT_TRUE(p.has_value());
  EXPECT_EQ(p.value(), reloco::duration::from_millis(4'500));
  EXPECT_EQ(reloco::duration::from_secs(7).checked_mul(0).value(), reloco::duration());
  EXPECT_FALSE(reloco::duration::from_secs(UINT64_MAX / 2 + 1).checked_mul(2).has_value());
  EXPECT_FALSE(reloco::duration::max().checked_mul(2).has_value());
}

TEST(DurationTest, AbsDiffIsSymmetric) {
  const auto a = reloco::duration::from_millis(250);
  const auto b = reloco::duration::from_secs(1);
  EXPECT_EQ(a.abs_diff(b), reloco::duration::from_millis(750));
  EXPECT_EQ(b.abs_diff(a), reloco::duration::from_millis(750));
  EXPECT_EQ(a.abs_diff(a), reloco::duration());
}

#if RELOCO_DETAIL_DURATION_HAS_TIMESPEC

TEST(DurationTest, ConvertsToTimespec) {
  auto d = reloco::duration::from_nanos(2'000'000'042);
  auto ts = reloco::duration_cast<struct timespec>(d);
  EXPECT_EQ(ts.tv_sec, 2);
  EXPECT_EQ(ts.tv_nsec, 42);
}

#endif

#if RELOCO_DETAIL_DURATION_HAS_TIMEVAL

TEST(DurationTest, ConvertsToTimevalTruncatingSubMicros) {
  auto d = reloco::duration::from_nanos(3'000'042'999);
  auto tv = reloco::duration_cast<struct timeval>(d);
  EXPECT_EQ(tv.tv_sec, 3);
  EXPECT_EQ(tv.tv_usec, 42);
}

#endif

TEST(DurationRustTest, FromMinsAndHours) {
  EXPECT_EQ(reloco::duration::from_mins(3).as_secs(), 180u);
  EXPECT_EQ(reloco::duration::from_hours(2).as_secs(), 7200u);
}
