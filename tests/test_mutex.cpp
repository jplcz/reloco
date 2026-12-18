// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/mutex.hpp>
#include <reloco/scope.hpp>
#include <reloco/unsafe_cell.hpp>

#include <atomic>
#include <thread>
#include <vector>

TEST(MutexTest, LockUnlockRoundTrips) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::mutex m;
    m.lock();
    m.unlock();
  }
}

TEST(MutexTest, TryLockFailsWhileHeld) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::mutex m;
    m.lock();
    EXPECT_FALSE(m.try_lock());
    m.unlock();
    EXPECT_TRUE(m.try_lock());
    m.unlock();
  }
}

namespace {
// A counter its own lock guards, as Rust's Mutex<i32> is built: the value in an unsafe_cell, and an unsafe impl Sync.
struct locked_counter {
  void bump() const noexcept {
    m.lock();
    RELOCO_UNSAFE("m is held: no other thread reaches n until this thread releases it") {
      ++n.get();
      m.unlock();
    }
  }
  reloco::mutex m;
  reloco::unsafe_cell<int> n{0};
};
} // namespace

template <>
struct RELOCO_UNSAFE("n changes only in bump(), under m") reloco::is_sync<locked_counter> : std::true_type {};

TEST(MutexTest, MutualExclusionAcrossThreads) {
  locked_counter counter;
  auto scoped = reloco::scope([&counter](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> running; // a dropped handle joins: keep them to run together
    for (int i = 0; i < 8; ++i) {
      auto h = s.spawn([&counter]() noexcept {
        for (int j = 0; j < 1000; ++j)
          counter.bump();
      });
      ASSERT_TRUE(h.has_value());
      running.push_back(std::move(*h));
    }
  });
  ASSERT_TRUE(scoped.has_value());
  EXPECT_EQ(std::move(counter.n).into_inner(), 8000);
}

TEST(RecursiveMutexTest, SameThreadCanLockMultipleTimes) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::recursive_mutex m;
    m.lock();
    m.lock();
    m.unlock();
    m.unlock();
    EXPECT_TRUE(m.try_lock());
    m.unlock();
  }
}

TEST(ErrorCheckingMutexTest, RelockingFromSameThreadFailsWithDeadlock) {
  reloco::error_checking_mutex m;
  ASSERT_TRUE(m.lock());
  auto res = m.lock();
  ASSERT_FALSE(res);
  EXPECT_EQ(res.error(), reloco::error::deadlock);
  ASSERT_TRUE(m.unlock());
}

TEST(ErrorCheckingMutexTest, UnlockingFromNonOwnerThreadFails) {
  reloco::error_checking_mutex m;
  ASSERT_TRUE(m.lock());

  std::atomic<reloco::error> observed{reloco::error::invalid_argument};
  auto scoped = reloco::scope([&m, &observed](reloco::thread_scope &s) noexcept {
    auto other = s.spawn([&m, &observed]() noexcept {
      auto res = m.unlock();
      if (!res)
        observed.store(res.error());
    });
    ASSERT_TRUE(other.has_value());
  });
  ASSERT_TRUE(scoped.has_value());

  EXPECT_EQ(observed.load(), reloco::error::invalid_owner);
  ASSERT_TRUE(m.unlock());
}

TEST(ErrorCheckingMutexTest, TryLockFromSameThreadFailsWhileHeld) {
  reloco::error_checking_mutex m;
  ASSERT_TRUE(m.lock());
  EXPECT_FALSE(m.try_lock());
  ASSERT_TRUE(m.unlock());
  EXPECT_TRUE(m.try_lock());
  ASSERT_TRUE(m.unlock());
}

TEST(SharedMutexTest, ExclusiveLockExcludesEverything) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::shared_mutex m;
    m.lock();
    EXPECT_FALSE(m.try_lock());
    EXPECT_FALSE(m.try_lock_shared());
    m.unlock();
  }
}

TEST(SharedMutexTest, MultipleReadersAllowedConcurrently) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::shared_mutex m;
    m.lock_shared();
    EXPECT_TRUE(m.try_lock_shared());
    EXPECT_FALSE(m.try_lock());
    m.unlock_shared();
    m.unlock_shared();
  }
}

TEST(ConditionVariableTest, NotifyOneWakesWaitingThread) {
  reloco::mutex m;
  reloco::condition_variable cv;
  // Changed under m, but shared with the waiter's predicate while the scope runs: an atomic, as Rust requires.
  std::atomic<bool> ready{false};
  bool woke = false;

  auto scoped = reloco::scope([&m, &cv, &ready, &woke](reloco::thread_scope &s) noexcept {
    auto waiter = s.spawn([&m, &cv, &ready, &woke]() noexcept {
      reloco::unique_lock<reloco::mutex> locker(m);
      auto res = cv.wait(locker, [&]() { return ready.load(std::memory_order_relaxed); });
      ASSERT_TRUE(res);
      woke = true;
    });
    ASSERT_TRUE(waiter.has_value());
    {
      reloco::unique_lock<reloco::mutex> locker(m);
      ready.store(true, std::memory_order_relaxed);
    }
    cv.notify_one();
  });
  ASSERT_TRUE(scoped.has_value());

  EXPECT_TRUE(woke);
}

TEST(ConditionVariableTest, WaitFailsIfLockerDoesNotOwnLock) {
  reloco::mutex m;
  reloco::condition_variable cv;
  reloco::unique_lock<reloco::mutex> locker(m, reloco::defer_lock);
  auto res = cv.wait(locker);
  ASSERT_FALSE(res);
  EXPECT_EQ(res.error(), reloco::error::not_locked);
}

TEST(ConditionVariableTest, WaitForFailsIfLockerDoesNotOwnLock) {
  reloco::mutex m;
  reloco::condition_variable cv;
  reloco::unique_lock<reloco::mutex> locker(m, reloco::defer_lock);
  auto res = cv.wait_for(locker, reloco::duration::from_millis(10), []() { return true; });
  ASSERT_FALSE(res);
  EXPECT_EQ(res.error(), reloco::error::not_locked);
}

TEST(ConditionVariableTest, WaitForTimesOutWhenPredicateNeverBecomesTrue) {
  reloco::mutex m;
  reloco::condition_variable cv;

  reloco::unique_lock<reloco::mutex> locker(m);
  auto res = cv.wait_for(locker, reloco::duration::from_millis(20), []() { return false; });
  ASSERT_TRUE(res);
  EXPECT_FALSE(*res);
  EXPECT_TRUE(locker.owns_lock());
}

TEST(ConditionVariableTest, WaitForReturnsTrueWhenPredicateBecomesTrueBeforeTimeout) {
  reloco::mutex m;
  reloco::condition_variable cv;
  // Changed under m, but shared with the waiter's predicate while the scope runs: an atomic, as Rust requires.
  std::atomic<bool> ready{false};
  bool woke = false;

  auto scoped = reloco::scope([&m, &cv, &ready, &woke](reloco::thread_scope &s) noexcept {
    auto waiter = s.spawn([&m, &cv, &ready, &woke]() noexcept {
      reloco::unique_lock<reloco::mutex> locker(m);
      auto res =
          cv.wait_for(locker, reloco::duration::from_secs(10), [&]() { return ready.load(std::memory_order_relaxed); });
      ASSERT_TRUE(res);
      woke = *res;
    });
    ASSERT_TRUE(waiter.has_value());
    {
      reloco::unique_lock<reloco::mutex> locker(m);
      ready.store(true, std::memory_order_relaxed);
    }
    cv.notify_one();
  });
  ASSERT_TRUE(scoped.has_value());

  EXPECT_TRUE(woke);
}
