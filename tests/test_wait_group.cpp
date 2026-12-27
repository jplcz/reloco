// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <atomic>
#include <chrono>
#include <gtest/gtest.h>
#include <reloco/scope.hpp>
#include <reloco/wait_group.hpp>

#include <thread>
#include <utility>
#include <vector>

TEST(WaitGroupTest, WaitReturnsImmediatelyWithNoOutstandingClones) {
  auto wg = reloco::wait_group::try_create();
  ASSERT_TRUE(wg);
  std::move(*wg).wait();
  SUCCEED();
}

TEST(WaitGroupTest, WaitBlocksUntilEveryCloneIsDropped) {
  auto wg = reloco::wait_group::try_create();
  ASSERT_TRUE(wg);

  std::atomic<bool> worker_done{false};
  {
    reloco::wait_group copy = *wg;
    auto worker_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
      auto worker = s.spawn([clone = test_take(copy), &worker_done]() mutable noexcept {
        worker_done.store(true, std::memory_order_release);
        // clone destroyed here, releasing its outstanding unit
      });
      ASSERT_TRUE(worker.has_value());
    });
    ASSERT_TRUE(worker_scope.has_value());
  }

  std::move(*wg).wait();
  EXPECT_TRUE(worker_done.load(std::memory_order_acquire));
}

TEST(WaitGroupTest, WaitBlocksUntilAllClonesAcrossMultipleThreadsAreDropped) {
  constexpr int kWorkers = 8;
  auto wg = reloco::wait_group::try_create();
  ASSERT_TRUE(wg);

  std::atomic<int> completed{0};
  auto threads_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> threads; // a dropped handle joins: keep them to run together
    for (int i = 0; i < kWorkers; ++i) {
      reloco::wait_group copy = *wg;
      {
        auto h = s.spawn([clone = test_take(copy), &completed]() mutable noexcept {
          completed.fetch_add(1, std::memory_order_relaxed);
        });
        ASSERT_TRUE(h.has_value());
        threads.push_back(std::move(*h));
      }
    }

    test_take(*wg).wait();
  });
  ASSERT_TRUE(threads_scope.has_value());

  EXPECT_EQ(completed.load(), kWorkers);
}

TEST(WaitGroupTest, CopyIncrementsOutstandingCount) {
  auto wg_result = reloco::wait_group::try_create();
  ASSERT_TRUE(wg_result);
  reloco::wait_group wg = std::move(*wg_result);

  // Clone before moving wg itself into the waiter thread below.
  reloco::wait_group clone1 = wg;
  reloco::wait_group clone2 = clone1;

  std::atomic<bool> waited{false};
  auto waiter_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto waiter = s.spawn([w = test_take(wg), &waited]() mutable noexcept {
      test_take(w).wait();
      waited.store(true, std::memory_order_release);
    });
    ASSERT_TRUE(waiter.has_value());

    // Best-effort: gives the waiter a chance to actually block on the two
    // still-outstanding clones below before we check it hasn't finished yet.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_FALSE(waited.load(std::memory_order_acquire));

    {
      reloco::wait_group drop1 = test_take(clone1);
      reloco::wait_group drop2 = test_take(clone2);
      (void)drop1;
      (void)drop2;
    } // drop1/drop2 destroyed here, releasing the remaining outstanding units.
  });
  ASSERT_TRUE(waiter_scope.has_value());
  EXPECT_TRUE(waited.load(std::memory_order_acquire));
}
