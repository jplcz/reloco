// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/call_location.hpp>
#include <reloco/mutex.hpp>
#include <reloco/scope.hpp>
#include <reloco/unique_lock.hpp>
#include <reloco/unsafe_cell.hpp>

#include <atomic>
#include <thread>
#include <type_traits>
#include <vector>

TEST(UniqueLockTest, DefaultConstructedOwnsNothing) {
  reloco::unique_lock<reloco::mutex> lk;
  EXPECT_FALSE(lk.owns_lock());
  EXPECT_FALSE(static_cast<bool>(lk));
  EXPECT_EQ(lk.mutex(), nullptr);
}

TEST(UniqueLockTest, ConstructingWithMutexLocksImmediately) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::mutex m;
    {
      reloco::unique_lock<reloco::mutex> lk(m);
      EXPECT_TRUE(lk.owns_lock());
      EXPECT_TRUE(static_cast<bool>(lk));
      EXPECT_EQ(lk.mutex(), &m);
      EXPECT_FALSE(m.try_lock());
    }
    EXPECT_TRUE(m.try_lock());
    m.unlock();
  }
}

TEST(UniqueLockTest, DeferLockDoesNotAcquire) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::mutex m;
    reloco::unique_lock<reloco::mutex> lk(m, reloco::defer_lock);
    EXPECT_FALSE(lk.owns_lock());
    EXPECT_TRUE(m.try_lock());
    m.unlock();
  }
}

TEST(UniqueLockTest, DeferLockThenExplicitLockAcquires) {
  reloco::mutex m;
  reloco::unique_lock<reloco::mutex> lk(m, reloco::defer_lock);
  lk.lock();
  EXPECT_TRUE(lk.owns_lock());
  EXPECT_FALSE(m.try_lock());
}

TEST(UniqueLockTest, TryToLockSucceedsWhenFree) {
  reloco::mutex m;
  reloco::unique_lock<reloco::mutex> lk(m, reloco::try_to_lock);
  EXPECT_TRUE(lk.owns_lock());
}

TEST(UniqueLockTest, TryToLockFailsWhileHeld) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::mutex m;
    m.lock();
    reloco::unique_lock<reloco::mutex> lk(m, reloco::try_to_lock);
    EXPECT_FALSE(lk.owns_lock());
    m.unlock();
  }
}

TEST(UniqueLockTest, AdoptLockRecordsOwnershipOfAlreadyHeldMutex) {
  reloco::mutex m;
  m.lock();
  RELOCO_UNSAFE("m was locked just above, and only lk unlocks it") {
    reloco::unique_lock<reloco::mutex> lk(m, reloco::adopt_lock);
    EXPECT_TRUE(lk.owns_lock());
  }
}

TEST(UniqueLockTest, UnlockThenLockRoundTrips) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::mutex m;
    reloco::unique_lock<reloco::mutex> lk(m);
    lk.unlock();
    EXPECT_FALSE(lk.owns_lock());
    EXPECT_TRUE(m.try_lock());
    m.unlock();
    lk.lock();
    EXPECT_TRUE(lk.owns_lock());
  }
}

TEST(UniqueLockTest, TryLockOnAlreadyUnlockedObjectCanFail) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::mutex m;
    reloco::unique_lock<reloco::mutex> lk(m);
    lk.unlock();
    m.lock();
    EXPECT_FALSE(lk.try_lock());
    m.unlock();
  }
}

TEST(UniqueLockTest, MoveConstructionTransfersOwnership) {
  // Inspects the moved-from object on purpose: reloco defines its state after a move (empty, null), which safe code
  // never reads.

  reloco::mutex m;
  reloco::unique_lock<reloco::mutex> lk1(m);
  reloco::unique_lock<reloco::mutex> lk2(std::move(lk1));
  EXPECT_TRUE(lk2.owns_lock());
  EXPECT_EQ(lk2.mutex(), &m);
}

TEST(UniqueLockTest, MoveAssignmentReleasesPreviouslyHeldMutex) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::mutex m1;
    reloco::mutex m2;
    reloco::unique_lock<reloco::mutex> lk1(m1);
    reloco::unique_lock<reloco::mutex> lk2(m2);
    lk1 = std::move(lk2);
    EXPECT_TRUE(m1.try_lock());
    m1.unlock();
    EXPECT_TRUE(lk1.owns_lock());
    EXPECT_EQ(lk1.mutex(), &m2);
  }
}

TEST(UniqueLockTest, LocksThroughSharedAccess) {
  const reloco::mutex m;
  {
    reloco::unique_lock lk(m);
    static_assert(std::is_same_v<decltype(lk), reloco::unique_lock<reloco::mutex>>);
    EXPECT_TRUE(lk.owns_lock());
    EXPECT_FALSE(reloco::unique_lock<reloco::mutex>(m, reloco::try_to_lock).owns_lock());
  }
  EXPECT_TRUE(reloco::unique_lock(m, reloco::try_to_lock).owns_lock());
}

TEST(UniqueLockTest, ReleaseDetachesWithoutUnlocking) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::mutex m;
    reloco::unique_lock<reloco::mutex> lk(m);
    const reloco::mutex *released = lk.release();
    EXPECT_EQ(released, &m);
    EXPECT_FALSE(lk.owns_lock());
    EXPECT_EQ(lk.mutex(), nullptr);
    EXPECT_FALSE(m.try_lock());
    m.unlock();
  }
}

TEST(UniqueLockTest, SwapExchangesOwnedMutexes) {
  reloco::mutex m1;
  reloco::mutex m2;
  reloco::unique_lock<reloco::mutex> lk1(m1);
  reloco::unique_lock<reloco::mutex> lk2(m2);
  lk1.swap(lk2);
  EXPECT_EQ(lk1.mutex(), &m2);
  EXPECT_EQ(lk2.mutex(), &m1);
}

TEST(UniqueLockTest, FreeSwapFunctionExchangesOwnedMutexes) {
  reloco::mutex m1;
  reloco::mutex m2;
  reloco::unique_lock<reloco::mutex> lk1(m1);
  reloco::unique_lock<reloco::mutex> lk2(m2);
  using reloco::swap;
  swap(lk1, lk2);
  EXPECT_EQ(lk1.mutex(), &m2);
  EXPECT_EQ(lk2.mutex(), &m1);
}

namespace {
// A counter its own lock guards, as Rust's Mutex<i32> is built: the value in an unsafe_cell, and an unsafe impl Sync.
struct locked_counter {
  void bump() const noexcept {
    reloco::unique_lock<const reloco::mutex> lk(m); // reloco's mutex locks through shared access
    RELOCO_UNSAFE("lk holds m: no other thread reaches n until it is released") { ++n.get(); }
  }
  reloco::mutex m;
  reloco::unsafe_cell<int> n{0};
};
} // namespace

template <>
struct RELOCO_UNSAFE("n changes only in bump(), under m") reloco::is_sync<locked_counter> : std::true_type {};

TEST(UniqueLockTest, MutualExclusionAcrossThreads) {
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

TEST(UniqueLockTest, WorksAsConditionVariableLocker) {
  reloco::mutex m;
  reloco::condition_variable cv;
  // Changed under m, but shared with the waiter's predicate while the scope runs: an atomic, as Rust requires.
  std::atomic<bool> ready{false};

  auto scoped = reloco::scope([&m, &cv, &ready](reloco::thread_scope &s) noexcept {
    auto waiter = s.spawn([&m, &cv, &ready]() noexcept {
      reloco::unique_lock<reloco::mutex> lk(m);
      auto result = cv.wait(lk, [&ready]() { return ready.load(std::memory_order_relaxed); });
      EXPECT_TRUE(result.has_value());
    });
    ASSERT_TRUE(waiter.has_value());
    {
      reloco::unique_lock<reloco::mutex> lk(m);
      ready.store(true, std::memory_order_relaxed);
    }
    cv.notify_one();
  });
  ASSERT_TRUE(scoped.has_value());
  EXPECT_TRUE(ready.load(std::memory_order_relaxed));
}

TEST(UniqueLockTest, ExplicitDebugAndReleaseLocationOverloadsBothWork) {
  RELOCO_UNSAFE("test code: each lock is released only by the thread that holds it") {
    reloco::mutex m;

    // Explicit debug_call_location_ref overload, on both the acquiring
    // constructor and lock()/try_lock()/unlock().
    {
      reloco::unique_lock<reloco::mutex> lk(m, reloco::debug_call_location_ref::current());
      EXPECT_TRUE(lk.owns_lock());
      lk.unlock(reloco::debug_call_location_ref::current());
      EXPECT_FALSE(lk.owns_lock());
      EXPECT_TRUE(lk.try_lock(reloco::debug_call_location_ref::current()));
      lk.unlock(reloco::debug_call_location_ref::current());
      lk.lock(reloco::debug_call_location_ref::current());
      EXPECT_TRUE(lk.owns_lock());
    }
    EXPECT_TRUE(m.try_lock());
    m.unlock();

    // Explicit release_call_location_ref overload, on both the acquiring
    // constructor and lock()/try_lock()/unlock() -- carries no data, but
    // must still compile and behave identically.
    {
      reloco::unique_lock<reloco::mutex> lk(m, reloco::release_call_location_ref{});
      EXPECT_TRUE(lk.owns_lock());
      lk.unlock(reloco::release_call_location_ref{});
      EXPECT_FALSE(lk.owns_lock());
      EXPECT_TRUE(lk.try_lock(reloco::release_call_location_ref{}));
      lk.unlock(reloco::release_call_location_ref{});
      lk.lock(reloco::release_call_location_ref{});
      EXPECT_TRUE(lk.owns_lock());
    }
    EXPECT_TRUE(m.try_lock());
    m.unlock();
  }
}

TEST(UniqueLockTest, ExplicitLocationOverloadsOnTaggedConstructors) {
  reloco::mutex m;
  {
    reloco::unique_lock<reloco::mutex> lk(m, reloco::try_to_lock, reloco::debug_call_location_ref::current());
    EXPECT_TRUE(lk.owns_lock());
  }
  {
    reloco::unique_lock<reloco::mutex> lk(m, reloco::try_to_lock, reloco::release_call_location_ref{});
    EXPECT_TRUE(lk.owns_lock());
  }
}
