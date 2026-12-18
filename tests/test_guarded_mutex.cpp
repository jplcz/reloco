// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/guarded_mutex.hpp>
#include <reloco/scope.hpp>

#include <string>
#include <thread>
#include <vector>

TEST(GuardedMutexTest, DefaultConstructsValue) {
  reloco::guarded_mutex<int> m;
  EXPECT_EQ(*m.lock(), 0);
}

TEST(GuardedMutexTest, ConstructsFromValue) {
  reloco::guarded_mutex<int> m(42);
  EXPECT_EQ(*m.lock(), 42);
}

TEST(GuardedMutexTest, InPlaceConstructsValueFromArgs) {
  reloco::guarded_mutex<std::string> m(std::in_place, std::size_t{3}, 'x');
  EXPECT_EQ(*m.lock(), "xxx");
}

TEST(GuardedMutexTest, PiecewiseConstructsValueAndMutex) {
  reloco::guarded_mutex<std::string> m(std::piecewise_construct, reloco::forward_as_tuple(std::size_t{2}, 'y'),
                                       reloco::tuple<>{});
  EXPECT_EQ(*m.lock(), "yy");
}

TEST(GuardedMutexTest, LockGrantsMutableAccess) {
  reloco::guarded_mutex<int> m(1);
  {
    auto g = m.lock();
    *g = 2;
  }
  EXPECT_EQ(*m.lock(), 2);
}

TEST(GuardedMutexTest, GuardGetAndGetMutMatchOperatorStar) {
  reloco::guarded_mutex<int> m(5);
  auto g = m.lock();
  EXPECT_EQ(g.get(), 5);
  g.get_mut() += 1;
  EXPECT_EQ(g.get(), 6);
  EXPECT_EQ(*g, 6);
}

TEST(GuardedMutexTest, ArrowOperatorReachesMembers) {
  reloco::guarded_mutex<std::string> m(std::string("hello"));
  {
    auto g = m.lock();
    g->append(" world");
  }
  EXPECT_EQ(*m.lock(), "hello world");
}

TEST(GuardedMutexTest, TryLockFailsWhileHeld) {
  reloco::guarded_mutex<int> m(0);
  auto g1 = m.lock();
  auto g2 = m.try_lock();
  ASSERT_FALSE(g2.has_value());
  EXPECT_EQ(g2.error(), reloco::error::busy);
}

TEST(GuardedMutexTest, TryLockSucceedsWhenFree) {
  reloco::guarded_mutex<int> m(7);
  auto g = m.try_lock();
  ASSERT_TRUE(g.has_value());
  EXPECT_EQ(*g.value(), 7);
}

TEST(GuardedMutexTest, GuardReleasesLockOnDestruction) {
  reloco::guarded_mutex<int> m(0);
  {
    auto g = m.lock();
  }
  auto g2 = m.try_lock();
  EXPECT_TRUE(g2.has_value());
}

TEST(GuardedMutexTest, UnsafeGetMutBypassesLocking) {
  reloco::guarded_mutex<int> m(1);

  RELOCO_UNSAFE(
      "the test holds the only reference to m and no guard is alive, so the unlocked access races with nothing") {
    m.unsafe_get_mut() = 9;
  }

  EXPECT_EQ(*m.lock(), 9);
}

TEST(GuardedMutexTest, MoveConstructingGuardTransfersOwnership) {
  reloco::guarded_mutex<int> m(3);
  auto g1 = m.lock();
  reloco::guarded_mutex<int>::guard g2(std::move(g1));
  *g2 = 4;
  // The moved-from guard no longer holds the lock; a second lock attempt
  // from the (now sole) owning guard would deadlock, so we simply verify
  // the value was updated through the moved-to guard before it releases.
  EXPECT_EQ(*g2, 4);
}

TEST(GuardedMutexTest, MutualExclusionAcrossThreads) {
  reloco::guarded_mutex<int> counter(0);
  auto threads_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> threads; // a dropped handle joins: keep them to run together
    for (int i = 0; i < 8; ++i) {
      {
        auto h = s.spawn([&]() noexcept {
          for (int j = 0; j < 1000; ++j) {
            auto g = counter.lock();
            ++*g;
          }
        });
        ASSERT_TRUE(h.has_value());
        threads.push_back(std::move(*h));
      }
    }
  });
  ASSERT_TRUE(threads_scope.has_value());
  EXPECT_EQ(*counter.lock(), 8000);
}

TEST(GuardedMutexTest, WorksWithRecursiveMutexBackend) {
  reloco::guarded_mutex<int, reloco::recursive_mutex> m(5);
  auto g = m.lock();
  *g = 6;
  EXPECT_EQ(*g, 6);
}

namespace {
struct pair_of_ints {
  int a;
  int b;
};
} // namespace

TEST(GuardedMutexExtrasTest, IntoInnerReturnsTheValue) {
  reloco::guarded_mutex<std::string> m(std::string("owned"));
  EXPECT_EQ(std::move(m).into_inner(), "owned");
}

TEST(GuardedMutexExtrasTest, MappedGuardProjectsAndKeepsTheLockHeld) {
  reloco::guarded_mutex<pair_of_ints> m(pair_of_ints{1, 2});
  {
    auto part = m.lock().map([](pair_of_ints &p) -> int & { return p.b; });
    EXPECT_EQ(*part, 2);
    *part = 7;
    EXPECT_FALSE(m.try_lock());
  }
  auto g = m.try_lock();
  ASSERT_TRUE(g);
  EXPECT_EQ((*g)->b, 7);
  EXPECT_EQ((*g)->a, 1);
}

TEST(GuardedMutexExtrasTest, MappedGuardMovesWithoutDoubleUnlock) {
  reloco::guarded_mutex<pair_of_ints> m(pair_of_ints{1, 2});
  auto part = m.lock().map([](pair_of_ints &p) -> int & { return p.a; });
  auto moved = std::move(part);
  EXPECT_EQ(*moved, 1);
  EXPECT_FALSE(m.try_lock());
}
