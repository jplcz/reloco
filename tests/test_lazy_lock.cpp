// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <atomic>
#include <gtest/gtest.h>
#include <reloco/lazy_lock.hpp>
#include <reloco/scope.hpp>
#include <reloco/send_sync.hpp>

#include <string>
#include <thread>
#include <vector>

TEST(LazyLockTest, DeducesTypeFromClosureReturnType) {
  reloco::lazy_lock config([]() -> std::string { return "hello"; });
  EXPECT_EQ(*config, "hello");
}

TEST(LazyLockTest, RunsTheClosureExactlyOnce) {
  int calls = 0;
  reloco::lazy_lock value([&] {
    ++calls;
    return 42;
  });

  EXPECT_EQ(*value, 42);
  EXPECT_EQ(*value, 42);
  EXPECT_EQ(calls, 1);
}

TEST(LazyLockTest, OperatorArrowAccessesMembers) {
  reloco::lazy_lock value([] { return std::string("hello world"); });
  EXPECT_EQ(value->size(), 11u);
}

TEST(LazyLockTest, GetReturnsTheValue) {
  reloco::lazy_lock value([] { return 7; });
  const int &v = value.get();
  EXPECT_EQ(v, 7);
}

TEST(LazyLockTest, ConcurrentDereferenceFromMultipleThreadsRunsTheClosureExactlyOnce) {
  std::atomic<int> calls{0};
  reloco::lazy_lock value([&]() -> int {
    calls.fetch_add(1, std::memory_order_relaxed);
    return 123;
  });

  auto threads_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> threads; // a dropped handle joins: keep them to run together
    for (int i = 0; i < 8; ++i) {
      {
        auto h = s.spawn([&]() noexcept { EXPECT_EQ(*value, 123); });
        ASSERT_TRUE(h.has_value());
        threads.push_back(std::move(*h));
      }
    }
  });
  ASSERT_TRUE(threads_scope.has_value());

  EXPECT_EQ(calls.load(), 1);
}

TEST(LazyLockTest, IsSendAndSyncWhenTAndFAreSendAndSync) {
  auto init = [] { return 1; };
  using lazy_type = reloco::lazy_lock<int, decltype(init)>;
  EXPECT_TRUE(reloco::is_send_v<lazy_type>);
  EXPECT_TRUE(reloco::is_sync_v<lazy_type>);
}

TEST(LazyLockTest, GetMutForcesAndLendsTheValue) {
  reloco::lazy_lock lazy([]() noexcept { return 1; });
  EXPECT_FALSE(lazy.try_get_if_initialized().has_value());
  EXPECT_FALSE(lazy.try_get_mut_if_initialized().has_value());
  lazy.get_mut() += 1;
  ASSERT_TRUE(lazy.try_get_if_initialized().has_value());
  EXPECT_EQ(*lazy, 2);
}
