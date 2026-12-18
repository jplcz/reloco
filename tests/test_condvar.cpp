// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/condvar.hpp>
#include <reloco/duration.hpp>
#include <reloco/guarded_mutex.hpp>
#include <reloco/scope.hpp>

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
  auto scoped = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto producer = s.spawn([&]() noexcept {
      std::this_thread::sleep_for(10ms);
      {
        auto g = value.lock();
        *g = 7;
        cv.notify_one(g);
      }
    });
    ASSERT_TRUE(producer.has_value());
    auto g = cv.wait_while(value.lock(), [](int &v) { return v == 0; });
    EXPECT_EQ(*g, 7);
  });
  ASSERT_TRUE(scoped.has_value());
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
  auto scoped = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto notifier = s.spawn([&]() noexcept {
      std::this_thread::sleep_for(10ms);
      {
        auto g = flag.lock();
        *g = true;
        cv.notify_all(g);
      }
    });
    ASSERT_TRUE(notifier.has_value());
    auto g = flag.lock();
    while (!*g)
      g = cv.wait(std::move(g));
    EXPECT_FALSE(flag.try_lock().has_value());
  });
  ASSERT_TRUE(scoped.has_value());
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
  auto waiters_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> waiters; // a dropped handle joins: keep them to run together
    for (int i = 0; i < 3; ++i) {
      auto h = s.spawn([&]() noexcept {
        auto g = cv.wait_while(go.lock(), [](bool &v) { return !v; });
        (void)g;
        woke.fetch_add(1);
      });
      ASSERT_TRUE(h.has_value());
      waiters.push_back(std::move(*h));
    }
    std::this_thread::sleep_for(20ms);
    {
      auto g = go.lock();
      *g = true;
      cv.notify_all(g);
    }
  });
  ASSERT_TRUE(waiters_scope.has_value());
  EXPECT_EQ(woke.load(), 3);
}

namespace {
struct queue_state {
  int unrelated = 0;
  int ready = 0;
};
} // namespace

TEST(CondvarTest, MappedGuardWaitWhileSeesNarrowedValue) {
  reloco::guarded_mutex<queue_state> state;
  reloco::condvar cv;
  auto scoped = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto producer = s.spawn([&]() noexcept {
      std::this_thread::sleep_for(10ms);
      {
        auto g = state.lock().map([](queue_state &s) -> int & { return s.ready; });
        *g = 3;
        cv.notify_all(g);
      }
    });
    ASSERT_TRUE(producer.has_value());
    auto g = state.lock().map([](queue_state &s) -> int & { return s.ready; });
    auto woken = cv.wait_while(std::move(g), [](int &ready) { return ready == 0; });
    EXPECT_EQ(*woken, 3);
  });
  ASSERT_TRUE(scoped.has_value());
}

TEST(CondvarTest, MappedGuardWaitTimeoutWhileTimesOutAndKeepsLock) {
  reloco::guarded_mutex<queue_state> state;
  reloco::condvar cv;
  auto g = state.lock().map([](queue_state &s) -> int & { return s.ready; });
  auto result = cv.wait_timeout_while(std::move(g), short_timeout, [](int &ready) { return ready == 0; });
  EXPECT_TRUE(result.timed_out);
  *result.guard = 1;
  EXPECT_EQ(*result.guard, 1);
}
