// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/rw_lock.hpp>
#include <reloco/scope.hpp>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

TEST(RwLockTest, DefaultConstructsValue) {
  reloco::rw_lock<int> m;
  EXPECT_EQ(*m.read(), 0);
}

TEST(RwLockTest, ConstructsFromValue) {
  reloco::rw_lock<int> m(42);
  EXPECT_EQ(*m.read(), 42);
}

TEST(RwLockTest, WriteGrantsMutableAccess) {
  reloco::rw_lock<int> m(1);
  {
    auto g = m.write();
    *g = 2;
  }
  EXPECT_EQ(*m.read(), 2);
}

TEST(RwLockTest, ReadGuardGetMatchesOperatorStar) {
  reloco::rw_lock<int> m(5);
  auto g = m.read();
  EXPECT_EQ(g.get(), 5);
  EXPECT_EQ(*g, 5);
}

TEST(RwLockTest, WriteGuardGetAndGetMutMatchOperatorStar) {
  reloco::rw_lock<int> m(5);
  auto g = m.write();
  EXPECT_EQ(g.get(), 5);
  g.get_mut() += 1;
  EXPECT_EQ(g.get(), 6);
  EXPECT_EQ(*g, 6);
}

TEST(RwLockTest, ArrowOperatorReachesMembers) {
  reloco::rw_lock<std::string> m(std::string("hello"));
  {
    auto g = m.write();
    g->append(" world");
  }
  auto g = m.read();
  EXPECT_EQ(g->size(), 11u);
  EXPECT_EQ(*g, "hello world");
}

TEST(RwLockTest, MultipleReadGuardsAllowedConcurrently) {
  reloco::rw_lock<int> m(0);
  auto g1 = m.read();
  auto g2 = m.try_read();
  ASSERT_TRUE(g2.has_value());
  EXPECT_EQ(**g2, 0);
}

TEST(RwLockTest, TryReadFailsWhileWriteHeld) {
  reloco::rw_lock<int> m(0);
  auto g1 = m.write();
  auto g2 = m.try_read();
  ASSERT_FALSE(g2.has_value());
  EXPECT_EQ(g2.error(), reloco::error::busy);
}

TEST(RwLockTest, TryWriteFailsWhileReadHeld) {
  reloco::rw_lock<int> m(0);
  auto g1 = m.read();
  auto g2 = m.try_write();
  ASSERT_FALSE(g2.has_value());
  EXPECT_EQ(g2.error(), reloco::error::busy);
}

TEST(RwLockTest, TryWriteFailsWhileWriteHeld) {
  reloco::rw_lock<int> m(0);
  auto g1 = m.write();
  auto g2 = m.try_write();
  ASSERT_FALSE(g2.has_value());
  EXPECT_EQ(g2.error(), reloco::error::busy);
}

TEST(RwLockTest, TryReadSucceedsWhenFree) {
  reloco::rw_lock<int> m(7);
  auto g = m.try_read();
  ASSERT_TRUE(g.has_value());
  EXPECT_EQ(**g, 7);
}

TEST(RwLockTest, TryWriteSucceedsWhenFree) {
  reloco::rw_lock<int> m(7);
  auto g = m.try_write();
  ASSERT_TRUE(g.has_value());
  EXPECT_EQ(**g, 7);
}

TEST(RwLockTest, ReadGuardReleasesLockOnDestruction) {
  reloco::rw_lock<int> m(0);
  {
    auto g = m.read();
  }
  auto g2 = m.try_write();
  EXPECT_TRUE(g2.has_value());
}

TEST(RwLockTest, WriteGuardReleasesLockOnDestruction) {
  reloco::rw_lock<int> m(0);
  {
    auto g = m.write();
  }
  auto g2 = m.try_read();
  EXPECT_TRUE(g2.has_value());
}

TEST(RwLockTest, UnsafeGetMutBypassesLocking) {
  reloco::rw_lock<int> m(1);

  RELOCO_UNSAFE(
      "the test holds the only reference to m and no guard is alive, so the unlocked access races with nothing") {
    m.unsafe_get_mut() = 9;
  }

  EXPECT_EQ(*m.read(), 9);
}

TEST(RwLockTest, MoveConstructingReadGuardTransfersOwnership) {
  reloco::rw_lock<int> m(3);
  auto g1 = m.read();
  reloco::rw_lock<int>::read_guard g2(std::move(g1));
  EXPECT_EQ(*g2, 3);
}

TEST(RwLockTest, MoveConstructingWriteGuardTransfersOwnership) {
  reloco::rw_lock<int> m(3);
  auto g1 = m.write();
  reloco::rw_lock<int>::write_guard g2(std::move(g1));
  *g2 = 4;
  EXPECT_EQ(*g2, 4);
}

TEST(RwLockTest, MutualExclusionOfWritersAcrossThreads) {
  reloco::rw_lock<int> counter(0);
  auto threads_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> threads; // a dropped handle joins: keep them to run together
    for (int i = 0; i < 8; ++i) {
      {
        auto h = s.spawn([&]() noexcept {
          for (int j = 0; j < 1000; ++j) {
            auto g = counter.write();
            ++*g;
          }
        });
        ASSERT_TRUE(h.has_value());
        threads.push_back(std::move(*h));
      }
    }
  });
  ASSERT_TRUE(threads_scope.has_value());
  EXPECT_EQ(*counter.read(), 8000);
}

TEST(RwLockTest, ReadersObserveWriterResultsAcrossThreads) {
  reloco::rw_lock<int> value(0);
  auto writer_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto writer = s.spawn([&]() noexcept {
      auto g = value.write();
      *g = 42;
    });
    ASSERT_TRUE(writer.has_value());
  });
  ASSERT_TRUE(writer_scope.has_value());

  std::atomic<int> observed{0};
  auto readers_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> readers; // a dropped handle joins: keep them to run together
    for (int i = 0; i < 8; ++i) {
      {
        auto h = s.spawn([&]() noexcept { observed.fetch_add(*value.read(), std::memory_order_relaxed); });
        ASSERT_TRUE(h.has_value());
        readers.push_back(std::move(*h));
      }
    }
  });
  ASSERT_TRUE(readers_scope.has_value());
  EXPECT_EQ(observed.load(std::memory_order_relaxed), 42 * 8);
}

TEST(RwLockTest, GetMutAndIntoInner) {
  reloco::rw_lock<std::string> lock(std::string("a"));
  lock.get_mut() += "b";
  EXPECT_EQ(std::move(lock).into_inner(), "ab");
}
