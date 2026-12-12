// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/latch.hpp>
#include <reloco/semaphore.hpp>

#include <atomic>
#include <thread>
#include <vector>

TEST(SemaphoreTest, TryAcquireTakesAvailableUnits) {
  reloco::semaphore sem(2);
  EXPECT_TRUE(sem.try_acquire());
  EXPECT_TRUE(sem.try_acquire());
  EXPECT_FALSE(sem.try_acquire());
  sem.release(2);
  EXPECT_EQ(2u, sem.available());
  sem.release(0);
  EXPECT_EQ(2u, sem.available());
}

TEST(SemaphoreTest, AcquireSleepsUntilRelease) {
  reloco::semaphore sem(0);
  std::atomic<bool> acquired{false};
  std::thread waiter([&sem, &acquired]() noexcept {
    sem.acquire();
    acquired.store(true);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_FALSE(acquired.load());
  sem.release();
  waiter.join();
  EXPECT_TRUE(acquired.load());
  EXPECT_EQ(0u, sem.available());
}

TEST(SemaphoreTest, BoundsConcurrency) {
  static constexpr int kThreads = 8;
  static constexpr int kRounds = 2000;
  static constexpr int kSlots = 3;
  reloco::semaphore sem(kSlots);
  std::atomic<int> inside{0};
  std::atomic<int> peak{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&sem, &inside, &peak]() noexcept {
      for (int i = 0; i < kRounds; ++i) {
        sem.acquire();
        const int now = inside.fetch_add(1) + 1;
        int seen = peak.load();
        while (now > seen && !peak.compare_exchange_weak(seen, now)) {
        }
        inside.fetch_sub(1);
        sem.release();
      }
    });
  }
  for (auto &thread : threads)
    thread.join();
  EXPECT_LE(peak.load(), kSlots);
  EXPECT_EQ(static_cast<std::uint32_t>(kSlots), sem.available());
}

TEST(SemaphoreTest, ReleaseManyWakesEveryWaiter) {
  static constexpr int kThreads = 6;
  reloco::semaphore sem(0);
  std::atomic<int> done{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t)
    threads.emplace_back([&sem, &done]() noexcept {
      sem.acquire();
      done.fetch_add(1);
    });
  sem.release(kThreads);
  for (auto &thread : threads)
    thread.join();
  EXPECT_EQ(kThreads, done.load());
}

#if RELOCO_DETAIL_INSTANT_HAS_NOW
TEST(SemaphoreTest, TryAcquireForTimesOutAndSucceeds) {
  reloco::semaphore sem(0);
  EXPECT_FALSE(sem.try_acquire_for(reloco::duration::from_millis(10)));
  EXPECT_FALSE(sem.try_acquire_for(reloco::duration()));
  std::thread releaser([&sem]() noexcept {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    sem.release();
  });
  EXPECT_TRUE(sem.try_acquire_for(reloco::duration::from_millis(5000)));
  releaser.join();
}
#endif

TEST(LatchTest, ZeroIsAlreadyOpen) {
  reloco::latch l(0);
  EXPECT_TRUE(l.try_wait());
  l.wait();
}

TEST(LatchTest, OpensWhenCountedDown) {
  reloco::latch l(3);
  EXPECT_FALSE(l.try_wait());
  l.count_down(2);
  EXPECT_FALSE(l.try_wait());
  l.count_down();
  EXPECT_TRUE(l.try_wait());
  l.wait();
}

TEST(LatchTest, WaitersWakeOnLastArrival) {
  static constexpr int kThreads = 8;
  reloco::latch start(kThreads);
  reloco::latch finish(1);
  std::atomic<int> passed{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t)
    threads.emplace_back([&start, &finish, &passed]() noexcept {
      start.arrive_and_wait();
      passed.fetch_add(1);
      finish.wait();
    });
  finish.count_down();
  for (auto &thread : threads)
    thread.join();
  EXPECT_EQ(kThreads, passed.load());
}

#ifndef RELOCO_DISABLE_ASSERT
RELOCO_BEGIN_UNSAFE_BUFFER_USAGE // gtest's death-test macros call fprintf
TEST(LatchDeathTest, CountingDownPastZeroAsserts) {
  EXPECT_DEATH(
      {
        reloco::latch l(1);
        l.count_down(2);
      },
      "");
}
RELOCO_END_UNSAFE_BUFFER_USAGE
#endif
