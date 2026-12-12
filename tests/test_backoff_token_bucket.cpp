// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/backoff.hpp>
#include <reloco/random.hpp>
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
  std::thread setter([&flag]() noexcept { flag.store(true, std::memory_order_release); });
  reloco::backoff::spin_until([&flag]() noexcept { return flag.load(std::memory_order_acquire); });
  setter.join();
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
