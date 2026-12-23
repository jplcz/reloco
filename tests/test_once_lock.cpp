// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <atomic>
#include <gtest/gtest.h>
#include <reloco/error.hpp>
#include <reloco/once_lock.hpp>
#include <reloco/scope.hpp>
#include <reloco/send_sync.hpp>
#include <reloco/thread.hpp>

#include <string>

TEST(OnceLockTest, StartsEmpty) {
  reloco::once_lock<int> cell;
  EXPECT_FALSE(cell.try_get());
  EXPECT_FALSE(cell.try_get_mut());
}

TEST(OnceLockTest, TrySetInitializesAnEmptyCell) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    reloco::once_lock<int> cell;
    ASSERT_TRUE(cell.try_set(42));
    ASSERT_TRUE(cell.try_get());
    EXPECT_EQ(cell.try_get().value(), 42);
  }
}

TEST(OnceLockTest, TrySetFailsOnAnAlreadyInitializedCell) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    reloco::once_lock<int> cell;
    ASSERT_TRUE(cell.try_set(1));

    auto second = cell.try_set(2);
    ASSERT_FALSE(second);
    EXPECT_EQ(second.error(), reloco::error::already_exists);
    EXPECT_EQ(cell.try_get().value(), 1); // unchanged
  }
}

TEST(OnceLockTest, GetMutAllowsInPlaceMutation) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    reloco::once_lock<std::string> cell;
    ASSERT_TRUE(cell.try_set("hello"));

    auto mut = cell.try_get_mut();
    ASSERT_TRUE(mut);
    mut.value() += " world";

    const auto get_v = cell.try_get();
    ASSERT_TRUE(get_v);

    EXPECT_EQ(get_v.value(), "hello world");
  }
}

TEST(OnceLockTest, GetOrTryInitRunsInitializerExactlyOnceOnAnEmptyCell) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    reloco::once_lock<int> cell;
    int init_calls = 0;

    auto first = cell.get_or_try_init([&]() -> reloco::result<int> {
      ++init_calls;
      return 7;
    });
    ASSERT_TRUE(first);
    EXPECT_EQ(first.value(), 7);
    EXPECT_EQ(init_calls, 1);

    auto second = cell.get_or_try_init([&]() -> reloco::result<int> {
      ++init_calls;
      return 99;
    });
    ASSERT_TRUE(second);
    EXPECT_EQ(second.value(), 7);   // still the first value
    EXPECT_EQ(init_calls, 1); // initializer not called again
  }
}

TEST(OnceLockTest, GetOrTryInitPropagatesInitializerFailureAndAllowsRetry) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    reloco::once_lock<int> cell;

    auto failed =
        cell.get_or_try_init([]() -> reloco::result<int> { return reloco::unexpected(reloco::error::out_of_range); });
    ASSERT_FALSE(failed);
    EXPECT_EQ(failed.error(), reloco::error::out_of_range);
    EXPECT_FALSE(cell.try_get()); // still empty, may retry

    auto retried = cell.get_or_try_init([]() -> reloco::result<int> { return 5; });
    ASSERT_TRUE(retried);
    EXPECT_EQ(retried.value(), 5);
  }
}

TEST(OnceLockTest, GetOrInitRunsInitializerExactlyOnceOnAnEmptyCell) {
  reloco::once_lock<int> cell;
  int init_calls = 0;

  const int &first = cell.get_or_init([&]() -> int {
    ++init_calls;
    return 7;
  });
  EXPECT_EQ(first, 7);
  EXPECT_EQ(init_calls, 1);

  const int &second = cell.get_or_init([&]() -> int {
    ++init_calls;
    return 99;
  });
  EXPECT_EQ(second, 7);       // still the first value
  EXPECT_EQ(&first, &second); // same underlying storage
  EXPECT_EQ(init_calls, 1);   // initializer not called again
}

TEST(OnceLockTest, GetOrInitReturnsExistingValueWithoutCallingInitializer) {
  reloco::once_lock<int> cell;
  ASSERT_TRUE(cell.try_set(42));

  bool called = false;
  const int &value = cell.get_or_init([&]() -> int {
    called = true;
    return 0;
  });
  EXPECT_EQ(value, 42);
  EXPECT_FALSE(called);
}

TEST(OnceLockTest, TakeResetsAnInitializedCellAndReturnsThePreviousValue) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    reloco::once_lock<int> cell;
    ASSERT_TRUE(cell.try_set(3));

    auto taken = cell.take();
    ASSERT_TRUE(taken);
    EXPECT_EQ(*taken, 3);
    EXPECT_FALSE(cell.try_get());

    ASSERT_TRUE(cell.try_set(4));
    EXPECT_EQ(cell.try_get().value(), 4);
  }
}

TEST(OnceLockTest, TakeOnAnEmptyCellFailsWithNotInitialized) {
  reloco::once_lock<int> cell;
  auto taken = cell.take();
  ASSERT_FALSE(taken);
  EXPECT_EQ(taken.error(), reloco::error::not_initialized);
}

TEST(OnceLockTest, ConcurrentGetOrTryInitFromMultipleThreadsRunsInitializerExactlyOnce) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    reloco::once_lock<int> cell;
    std::atomic<int> init_calls{0};

    auto worker = [&]() noexcept -> int {
      auto result = cell.get_or_try_init([&]() -> reloco::result<int> {
        init_calls.fetch_add(1, std::memory_order_relaxed);
        return 123;
      });
      return result ? result.value() : -1;
    };

    auto h1_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
      auto h1 = s.spawn(worker);
      auto h2 = s.spawn(worker);
      auto h3 = s.spawn(worker);
      ASSERT_TRUE(h1);
      ASSERT_TRUE(h2);
      ASSERT_TRUE(h3);

      EXPECT_EQ(std::move(*h1).join(), 123);
      EXPECT_EQ(std::move(*h2).join(), 123);
      EXPECT_EQ(std::move(*h3).join(), 123);
    });
    ASSERT_TRUE(h1_scope.has_value());
    EXPECT_EQ(init_calls.load(), 1);
  }
}

TEST(OnceLockTest, OnceLockIsSendAndSyncWhenTIsSendAndSync) {
  EXPECT_TRUE(reloco::is_send_v<reloco::once_lock<int>>);
  EXPECT_TRUE(reloco::is_sync_v<reloco::once_lock<int>>);
}

TEST(OnceLockTest, WaitBlocksUntilAnotherThreadSetsIt) {
  const reloco::once_lock<int> lock;
  auto waited = reloco::scope([&lock](reloco::thread_scope &s) noexcept {
    auto waiter = s.spawn([&lock]() noexcept { return lock.wait(); });
    ASSERT_TRUE(waiter);
    ASSERT_TRUE(lock.try_set(9).has_value());
    EXPECT_EQ(std::move(*waiter).join(), 9);
  });
  ASSERT_TRUE(waited.has_value());
  EXPECT_EQ(lock.wait(), 9);
}

TEST(OnceLockTest, IntoInnerTakesTheValue) {
  reloco::once_lock<int> lock;
  ASSERT_TRUE(lock.try_set(4).has_value());
  const auto taken = std::move(lock).into_inner();
  ASSERT_TRUE(taken.has_value());
  EXPECT_EQ(*taken, 4);
}
