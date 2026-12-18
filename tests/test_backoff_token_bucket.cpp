// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/backoff.hpp>
#include <reloco/random.hpp>
#include <reloco/scope.hpp>
#include <reloco/token_bucket.hpp>

#include <atomic>
#include <cstdint>
#include <thread>

namespace {

reloco::duration ms(std::uint64_t n) { return reloco::duration::from_millis(n); }

// reloco's optional refuses `*` on a temporary: bind first.
reloco::duration next_delay(reloco::retry_backoff &b) {
  const auto d = b.next();
  EXPECT_TRUE(d.has_value());
  return d.has_value() ? *d : reloco::duration::max();
}

} // namespace

TEST(BackoffTest, BurstDoublesUpToCapAndResets) {
  reloco::backoff bo(1, 100);
  EXPECT_EQ(1u, bo.pending_spins());
  bo.spin();
  EXPECT_EQ(2u, bo.pending_spins());
  for (int i = 0; i < 10; ++i)
    bo.spin();
  EXPECT_EQ(100u, bo.pending_spins()); // clamps, does not overshoot to 128
  EXPECT_TRUE(bo.is_saturated());
  bo.reset();
  EXPECT_EQ(1u, bo.pending_spins());
  EXPECT_FALSE(bo.is_saturated());
}

TEST(BackoffTest, SpinUntilWaitsForPredicate) {
  std::atomic<bool> flag{false};
  auto setter_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto setter = s.spawn([&flag]() noexcept { flag.store(true, std::memory_order_release); });
    ASSERT_TRUE(setter.has_value());
    reloco::backoff::spin_until([&flag]() noexcept { return flag.load(std::memory_order_acquire); });
  });
  ASSERT_TRUE(setter_scope.has_value());
  EXPECT_TRUE(flag.load());
}

TEST(RetryBackoffTest, DoublesToCapAndStopsAfterLimit) {
  reloco::retry_backoff b(ms(10), ms(50), 5);
  EXPECT_EQ(ms(10), next_delay(b));
  EXPECT_EQ(ms(20), next_delay(b));
  EXPECT_EQ(ms(40), next_delay(b));
  EXPECT_EQ(ms(50), next_delay(b));
  EXPECT_EQ(ms(50), next_delay(b));
  EXPECT_TRUE(b.exhausted());
  EXPECT_FALSE(b.next().has_value());
  EXPECT_EQ(5u, b.retries());
  b.reset();
  EXPECT_EQ(ms(10), next_delay(b));
}

TEST(RetryBackoffTest, UnlimitedNeverExhaustsAndJitterStaysInRange) {
  reloco::retry_backoff b(ms(8), ms(64));
  reloco::xoshiro256ss rng(1);
  reloco::duration ceiling = ms(8);
  for (int i = 0; i < 100; ++i) {
    const auto d = b.next_jittered(rng);
    ASSERT_TRUE(d.has_value());
    EXPECT_LE(*d, ceiling);
    if (ceiling < ms(64))
      ceiling = ceiling + ceiling;
  }
  EXPECT_FALSE(b.exhausted());
}

TEST(RetryBackoffTest, InitialAboveMaxIsClamped) {
  reloco::retry_backoff b(ms(100), ms(30));
  EXPECT_EQ(ms(30), next_delay(b));
  EXPECT_EQ(ms(30), next_delay(b));
}

TEST(TokenBucketTest, BurstThenSteadyRefill) {
  const reloco::instant t0 = reloco::instant{} + reloco::duration::from_secs(1);
  reloco::token_bucket bucket(3, 1, ms(100), t0);
  EXPECT_EQ(3u, bucket.capacity());
  EXPECT_TRUE(bucket.try_take(t0));
  EXPECT_TRUE(bucket.try_take(t0));
  EXPECT_TRUE(bucket.try_take(t0));
  EXPECT_FALSE(bucket.try_take(t0));
  EXPECT_FALSE(bucket.try_take(t0 + ms(99)));
  EXPECT_TRUE(bucket.try_take(t0 + ms(100)));
  EXPECT_FALSE(bucket.try_take(t0 + ms(150)));
  // The partial period since t0 + 100 ms is kept: the next token arrives at t0 + 200 ms, not 250.
  EXPECT_EQ(ms(50), bucket.time_until(t0 + ms(150)));
  EXPECT_TRUE(bucket.try_take(t0 + ms(200)));
}

TEST(TokenBucketTest, RefillNeverExceedsCapacityAndMultiTake) {
  const reloco::instant t0 = reloco::instant{} + reloco::duration::from_secs(1);
  reloco::token_bucket bucket(10, 2, ms(10), t0);
  EXPECT_TRUE(bucket.try_take(t0, 10));
  EXPECT_EQ(0u, bucket.available(t0));
  EXPECT_EQ(4u, bucket.available(t0 + ms(25)));
  EXPECT_EQ(10u, bucket.available(t0 + reloco::duration::from_secs(3600)));
  EXPECT_FALSE(bucket.try_take(t0 + reloco::duration::from_secs(3600), 11));
  EXPECT_EQ(reloco::duration::max(), bucket.time_until(t0, 11));
  EXPECT_EQ(reloco::duration{}, bucket.time_until(t0 + reloco::duration::from_secs(3600), 10));
}

TEST(TokenBucketTest, ClockGoingBackwardsAddsNothing) {
  const reloco::instant t0 = reloco::instant{} + reloco::duration::from_secs(10);
  reloco::token_bucket bucket(1, 1, ms(10), t0);
  EXPECT_TRUE(bucket.try_take(t0));
  EXPECT_FALSE(bucket.try_take(t0 - ms(500)));
  EXPECT_TRUE(bucket.try_take(t0 + ms(10)));
}

TEST(TokenBucketTest, WaitLongerThanSixtyFourBitsOfNanosecondsIsExact) {
  // 2^40 tokens refilled one per 2^34 ns: the wait for a full bucket is 2^74 ns, past what uint64 nanoseconds hold.
  const std::uint64_t capacity = std::uint64_t{1} << 40U;
  const std::uint64_t period = std::uint64_t{1} << 34U;
  const reloco::instant t0 = reloco::instant{} + reloco::duration::from_secs(1);
  reloco::token_bucket bucket(capacity, 1, reloco::duration::from_nanos(period), t0);
  ASSERT_TRUE(bucket.try_take(t0, capacity));
  const reloco::duration wait = bucket.time_until(t0, capacity);
  // capacity * period ns = 2^74 ns = 18889465931478 s + 580854784 ns.
  EXPECT_EQ(wait.as_secs(), 18889465931478U);
  EXPECT_EQ(wait.subsec_nanos(), 580854784U);
}

TEST(TokenBucketTest, RefillAmountNearSixtyFourBitsDoesNotOverfill) {
  const std::uint64_t half = std::uint64_t{1} << 63U;
  const reloco::instant t0 = reloco::instant{} + reloco::duration::from_secs(1);
  reloco::token_bucket bucket(half + 5, half, ms(10), t0);
  ASSERT_TRUE(bucket.try_take(t0, half + 5));
  EXPECT_EQ(bucket.available(t0 + ms(10)), half); // one period adds 2^63 tokens, 5 short of full
  EXPECT_EQ(bucket.time_until(t0 + ms(10), half + 5), ms(10));
  // 2^63 + 5 missing at 2^63 + 1 per period: two periods. Rounding the count up must not wrap to zero periods.
  reloco::token_bucket big(half + 5, half + 1, ms(10), t0);
  ASSERT_TRUE(big.try_take(t0, half + 5));
  EXPECT_EQ(big.time_until(t0, half + 5), ms(20));
}

TEST(TokenBucketTest, WaitBeyondDurationMaxIsMax) {
  // 2^40 tokens at one per 2^55 ns: about 2^95 ns, more than a duration holds. Part of a period has already passed,
  // which must not be taken off the saturated value.
  const std::uint64_t capacity = std::uint64_t{1} << 40U;
  const reloco::instant t0 = reloco::instant{} + reloco::duration::from_secs(1);
  reloco::token_bucket bucket(capacity, 1, reloco::duration::from_nanos(std::uint64_t{1} << 55U), t0);
  ASSERT_TRUE(bucket.try_take(t0, capacity));
  EXPECT_EQ(bucket.time_until(t0 + ms(1), capacity), reloco::duration::max());
}
