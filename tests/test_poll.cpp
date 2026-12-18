// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/poll.hpp>
#include <reloco/waker.hpp>

#include <string>

namespace {

struct counter_future {
  int polls_left;
  reloco::waker saved;

  reloco::poll<int> poll(reloco::context &cx) noexcept {
    if (polls_left == 0)
      return reloco::poll<int>::ready(99);
    --polls_left;
    saved = cx.get_waker();
    return reloco::poll<int>::pending();
  }
};

struct not_a_future {
  int poll(int) { return 0; }
};

void bump(void *data) noexcept {
  RELOCO_UNSAFE("test code: casts recover the type the test stored; pointers point at live objects the test made") {
    ++*static_cast<int *>(data);
  }
}

} // namespace

TEST(PollTest, ReadyAndPending) {
  auto r = reloco::poll<std::string>::ready("x");
  EXPECT_TRUE(r.is_ready());
  EXPECT_EQ(r.value(), "x");
  EXPECT_EQ(*std::move(r).into_ready(), "x");

  auto p = reloco::poll<int>::pending();
  EXPECT_TRUE(p.is_pending());
  EXPECT_FALSE(std::move(p).into_ready().has_value());
}

TEST(PollTest, MapTransformsOnlyReady) {
  auto r = reloco::poll<int>::ready(2).map([](int v) { return v * 5; });
  EXPECT_EQ(r.value(), 10);
  EXPECT_TRUE(reloco::poll<int>::pending().map([](int v) { return v; }).is_pending());
}

TEST(PollTest, FutureTrait) {
  static_assert(reloco::is_future_v<counter_future>);
  static_assert(!reloco::is_future_v<not_a_future>);
  static_assert(!reloco::is_future_v<int>);
  static_assert(std::is_same_v<reloco::future_output_t<counter_future>, int>);
}

TEST(WakerTest, WakeCallsCallbackAndNoopDoesNothing) {
  int woken = 0;
  reloco::waker w(&bump, &woken);
  w.wake();
  w.wake_by_ref();
  w.clone().wake();
  EXPECT_EQ(woken, 3);
  EXPECT_TRUE(w.will_wake(w.clone()));

  reloco::waker noop;
  EXPECT_TRUE(noop.is_noop());
  EXPECT_FALSE(w.will_wake(noop));
  noop.wake();
  EXPECT_EQ(woken, 3);
}

TEST(WakerTest, SchedulerLoopDrivesFutureViaContext) {
  int woken = 0;
  reloco::waker w(&bump, &woken);
  reloco::context cx(w);
  counter_future f{2, {}};

  EXPECT_TRUE(f.poll(cx).is_pending());
  f.saved.wake();
  EXPECT_TRUE(f.poll(cx).is_pending());
  auto done = f.poll(cx);
  ASSERT_TRUE(done.is_ready());
  EXPECT_EQ(done.value(), 99);
  EXPECT_EQ(woken, 1);
}
