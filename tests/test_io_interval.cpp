// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// interval.hpp, on the manual platform's clock. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/io/coroutine.hpp>
#include <reloco/io/interval.hpp>
#include <reloco/io/manual_platform.hpp>

#include <cstdint>
#include <vector>

namespace {

using reloco::duration;
using reloco::error;
using reloco::instant;
namespace io = reloco::io;
using reactor = io::basic_reactor<io::manual_platform>;

constexpr duration ms(std::uint64_t n) { return duration::from_millis(n); }

struct plan {
  std::vector<std::uint64_t> due;
  std::uint64_t missed;
};
/** Ticks of 10 ms from 0 on, each taken when it is due, but the second one at 47 ms. */
plan late_once(io::missed_ticks policy) {
  const instant zero{};
  io::interval_schedule s(zero, ms(10), policy);
  plan p{{}, 0};
  instant now = zero;
  for (int i = 0; i < 8; ++i) {
    now = i == 1 ? zero + ms(47) : (now < s.next() ? s.next() : now);
    const auto t = s.take(now);
    p.due.push_back((t.due - zero).as_millis());
    p.missed += t.missed;
  }
  return p;
}

TEST(IoIntervalSchedule, MissedTicks) {
  using list = std::vector<std::uint64_t>;
  const auto burst = late_once(io::missed_ticks::burst);
  EXPECT_EQ(burst.due, (list{0, 10, 20, 30, 40, 50, 60, 70}));
  EXPECT_EQ(burst.missed, 0U);
  const auto skip = late_once(io::missed_ticks::skip);
  EXPECT_EQ(skip.due, (list{0, 40, 50, 60, 70, 80, 90, 100}));
  EXPECT_EQ(skip.missed, 3U);
  const auto delay = late_once(io::missed_ticks::delay);
  EXPECT_EQ(delay.due, (list{0, 40, 57, 67, 77, 87, 97, 107}));
  EXPECT_EQ(delay.missed, 3U);
}

class IoIntervalTest : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  reactor r;
};

TEST_F(IoIntervalTest, CallsItsHandlerUntilStopped) {
  const test_cell<io::interval<reactor>> every(r, ms(10));
  const instant began = r.now();
  const test_cell<std::vector<std::uint64_t>> at{};
  every->on_tick([&](io::interval_tick t) noexcept {
    EXPECT_EQ(t.due, r.now());
    at->push_back((r.now() - began).as_millis());
    if (at->size() == 4) {
      every->stop();
    }
  });
  every->start();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*at, (std::vector<std::uint64_t>{0, 10, 20, 30}));

  at->clear();
  every->reset(); // the next one a whole period from now
  every->start();
  ASSERT_TRUE(r.run_until(r.now() + ms(9)));
  EXPECT_TRUE(at->empty());
}

TEST_F(IoIntervalTest, StopsWhenDestroyed) {
  {
    io::interval<reactor> every(r, ms(1));
    every.on_tick([](io::interval_tick) noexcept { ADD_FAILURE(); });
    every.start();
  }
  ASSERT_TRUE(r.run());
}

#if RELOCO_HAS_COROUTINES

reloco::task<void> count_ticks(const reactor &r, const reactor::cancel_signal &stop, std::vector<std::uint64_t> &at) {
  const instant began = r.now();
  io::interval<reactor> every(r, ms(10), io::missed_ticks::skip);
  for (;;) {
    auto t = co_await io::tick(every, stop);
    if (!t) {
      EXPECT_EQ(t.error(), error::operation_canceled);
      break;
    }
    at.push_back((t->due - began).as_millis());
    if (at.size() == 2) {
      (void)co_await io::sleep_for(r, ms(25)); // 10 to 35: misses 20 and 30
    }
    if (at.size() == 4) {
      stop.emit();
    }
  }
  auto next = co_await io::tick(every); // the tick that was cancelled still comes
  EXPECT_TRUE(next);
  at.push_back((next->due - began).as_millis());
}

TEST_F(IoIntervalTest, Coroutines) {
  reactor::cancel_signal stop(r);
  std::vector<std::uint64_t> at;
  ASSERT_TRUE(io::spawn(r, count_ticks(r, stop, at)));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(at, (std::vector<std::uint64_t>{0, 10, 30, 40, 50}));
}

#endif // RELOCO_HAS_COROUTINES

} // namespace
