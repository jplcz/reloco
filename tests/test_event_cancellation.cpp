// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/cancellation.hpp>
#include <reloco/event.hpp>

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

TEST(EventTest, ManualResetReleasesEveryWaiterUntilReset) {
  static constexpr int kThreads = 4;
  reloco::event ev;
  EXPECT_FALSE(ev.is_set());
  std::atomic<int> through{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < kThreads; ++i) {
    threads.emplace_back([&ev, &through]() noexcept {
      ev.wait();
      through.fetch_add(1);
    });
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_EQ(0, through.load());
  ev.set();
  for (auto &t : threads)
    t.join();
  EXPECT_EQ(kThreads, through.load());
  EXPECT_TRUE(ev.is_set());
  ev.wait(); // stays set
  ev.reset();
  EXPECT_FALSE(ev.is_set());
}

TEST(EventTest, WaitForTimesOutAndSucceeds) {
  reloco::event ev;
  EXPECT_FALSE(ev.wait_for(reloco::duration::from_millis(10)));
  reloco::event set(true);
  EXPECT_TRUE(set.wait_for(reloco::duration::from_millis(10)));
}

TEST(AutoResetEventTest, EachSetLetsOneWaitThrough) {
  reloco::auto_reset_event ev;
  EXPECT_FALSE(ev.try_wait());
  ev.set();
  ev.set(); // signals do not accumulate
  EXPECT_TRUE(ev.try_wait());
  EXPECT_FALSE(ev.try_wait());
  ev.set();
  ev.reset();
  EXPECT_FALSE(ev.try_wait());
}

TEST(AutoResetEventTest, WakesSleepersOneAtATime) {
  static constexpr int kThreads = 3;
  reloco::auto_reset_event ev;
  std::atomic<int> through{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < kThreads; ++i) {
    threads.emplace_back([&ev, &through]() noexcept {
      ev.wait();
      through.fetch_add(1);
    });
  }
  for (int expected = 1; expected <= kThreads; ++expected) {
    ev.set();
    while (through.load() < expected)
      std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_EQ(expected, through.load());
  }
  for (auto &t : threads)
    t.join();
  EXPECT_FALSE(ev.wait_for(reloco::duration::from_millis(5)));
}

TEST(CancellationTest, DefaultTokenIsNeverCancelled) {
  const reloco::cancellation_token token;
  EXPECT_FALSE(token.can_be_cancelled());
  EXPECT_FALSE(token.is_cancelled());
  EXPECT_TRUE(token.check().has_value());
  EXPECT_FALSE(token.wait_for(reloco::duration::from_millis(5)));
}

TEST(CancellationTest, CancelReachesEveryToken) {
  reloco::cancellation_source source;
  const auto a = source.token();
  const auto b = a; // tokens copy freely
  EXPECT_TRUE(a.can_be_cancelled());
  EXPECT_FALSE(b.is_cancelled());
  source.cancel();
  source.cancel(); // idempotent
  EXPECT_TRUE(source.is_cancelled());
  EXPECT_TRUE(a.is_cancelled());
  const auto r = b.check();
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(reloco::error::operation_canceled, r.error());
  a.wait(); // returns at once
}

TEST(CancellationTest, WaitForReturnsEarlyOnCancel) {
  reloco::cancellation_source source;
  const auto token = source.token();
  std::atomic<bool> cancelled{false};
  const auto start = std::chrono::steady_clock::now();
  std::thread worker(
      [token, &cancelled]() noexcept { cancelled.store(token.wait_for(reloco::duration::from_secs(10))); });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  source.cancel();
  worker.join();
  EXPECT_TRUE(cancelled.load());
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(5));
}
