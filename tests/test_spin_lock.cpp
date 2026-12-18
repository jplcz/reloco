// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/guarded_mutex.hpp>
#include <reloco/scope.hpp>
#include <reloco/spin_lock.hpp>

#include <thread>
#include <vector>

TEST(SpinLockTest, DefaultConstructedIsUnlocked) {
  reloco::spin_lock lock;
  EXPECT_FALSE(lock.is_locked());
}

TEST(SpinLockTest, LockThenUnlockRoundTrips) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::spin_lock lock;
    lock.lock();
    EXPECT_TRUE(lock.is_locked());
    lock.unlock();
    EXPECT_FALSE(lock.is_locked());
  }
}

TEST(SpinLockTest, TryLockSucceedsWhenFree) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::spin_lock lock;
    EXPECT_TRUE(lock.try_lock());
    EXPECT_TRUE(lock.is_locked());
    lock.unlock();
  }
}

TEST(SpinLockTest, TryLockFailsWhileHeld) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::spin_lock lock;
    lock.lock();
    EXPECT_FALSE(lock.try_lock());
    lock.unlock();
  }
}

TEST(SpinLockTest, MutualExclusionAcrossThreads) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::spin_lock lock;
    int counter = 0;
    auto threads_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
      std::vector<reloco::scoped_join_handle<void>> threads; // a dropped handle joins: keep them to run together
      for (int i = 0; i < 8; ++i) {
        {
          auto h = s.spawn([&]() noexcept {
            for (int j = 0; j < 1000; ++j) {
              lock.lock();
              ++counter;
              lock.unlock();
            }
          });
          ASSERT_TRUE(h.has_value());
          threads.push_back(std::move(*h));
        }
      }
    });
    ASSERT_TRUE(threads_scope.has_value());
    EXPECT_EQ(counter, 8000);
  }
}

TEST(SpinLockTest, WorksAsGuardedMutexBackend) {
  reloco::guarded_mutex<int, reloco::spin_lock> m(5);
  {
    auto g = m.lock();
    *g = 6;
  }
  EXPECT_EQ(*m.lock(), 6);
}

TEST(SpinLockTest, GuardedMutexTryLockFailsWhileHeld) {
  reloco::guarded_mutex<int, reloco::spin_lock> m(0);
  auto g1 = m.lock();
  auto g2 = m.try_lock();
  EXPECT_FALSE(g2.has_value());
}
