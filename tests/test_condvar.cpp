// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/condvar.hpp>
#include <reloco/duration.hpp>
#include <reloco/guarded_mutex.hpp>

#include <atomic>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace std::chrono_literals;
const reloco::duration short_timeout = reloco::duration::from_millis(30);
} // namespace

TEST(CondvarTest, WaitWhileWakesAfterProducerChangesValue) {
  reloco::guarded_mutex<int> value(0);
  reloco::condvar cv;
  std::thread producer([&] {
    std::this_thread::sleep_for(10ms);
    {
      auto g = value.lock();
      *g = 7;
      cv.notify_one(g);
    }
  });
  auto g = cv.wait_while(value.lock(), [](int &v) { return v == 0; });
  EXPECT_EQ(*g, 7);
  producer.join();
}

TEST(CondvarTest, WaitWhileReturnsImmediatelyWhenConditionAlreadyHolds) {
  reloco::guarded_mutex<int> value(5);
  reloco::condvar cv;
  auto g = cv.wait_while(value.lock(), [](int &v) { return v == 0; });
  EXPECT_EQ(*g, 5);
}

TEST(CondvarTest, WaitReturnsWithLockHeld) {
  reloco::guarded_mutex<bool> flag(false);
  reloco::condvar cv;
  std::thread notifier([&] {
    std::this_thread::sleep_for(10ms);
    {
      auto g = flag.lock();
      *g = true;
      cv.notify_all(g);
    }
  });
  auto g = flag.lock();
  while (!*g)
    g = cv.wait(std::move(g));
  EXPECT_FALSE(flag.try_lock().has_value());
  notifier.join();
}

TEST(CondvarTest, WaitTimeoutReportsTimeoutWhenNobodyNotifies) {
  reloco::guarded_mutex<int> value(0);
  reloco::condvar cv;
  auto res = cv.wait_timeout(value.lock(), short_timeout);
  EXPECT_TRUE(res.timed_out);
  EXPECT_FALSE(value.try_lock().has_value());
}

TEST(CondvarTest, WaitTimeoutWhileBothOutcomes) {
  reloco::guarded_mutex<int> value(0);
  reloco::condvar cv;
  auto timed_out = cv.wait_timeout_while(value.lock(), short_timeout, [](int &v) { return v == 0; });
  EXPECT_TRUE(timed_out.timed_out);

  timed_out.guard.get_mut() = 1;
  auto ok = cv.wait_timeout_while(std::move(timed_out.guard), short_timeout, [](int &v) { return v == 0; });
  EXPECT_FALSE(ok.timed_out);
}

TEST(CondvarTest, NotifyAllWakesEveryWaiter) {
  reloco::guarded_mutex<bool> go(false);
  reloco::condvar cv;
  std::atomic<int> woke{0};
  std::vector<std::thread> waiters;
  for (int i = 0; i < 3; ++i)
    waiters.emplace_back([&] {
      auto g = cv.wait_while(go.lock(), [](bool &v) { return !v; });
      (void)g;
      woke.fetch_add(1);
    });
  std::this_thread::sleep_for(20ms);
  {
    auto g = go.lock();
    *g = true;
    cv.notify_all(g);
  }
  for (auto &t : waiters)
    t.join();
  EXPECT_EQ(woke.load(), 3);
}
