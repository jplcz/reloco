// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <reloco/coroutine.hpp>
#include <reloco/cron.hpp>
#include <reloco/executor.hpp>
#include <reloco/timer_queue.hpp>

#include <cstdint>
#include <gtest/gtest.h>
#include <string>

namespace {

using reloco::civil_time;
using reloco::cron_schedule;
using reloco::cron_timer;
using reloco::duration;
using reloco::error;
using reloco::string_view;

std::string str(string_view text) {
  std::string out;
  for (const char c : text) {
    out.push_back(c);
  }
  return out;
}
civil_time when(string_view text) {
  const auto t = civil_time::parse_rfc3339(text);
  EXPECT_TRUE(t) << str(text);
  return t ? *t : civil_time();
}
std::string text_of(const reloco::optional<civil_time> &t) {
  if (!t.has_value()) {
    return "never";
  }
  const auto text = t->to_rfc3339();
  return str(text.view());
}
cron_schedule plan(string_view text) {
  const auto s = cron_schedule::parse(text);
  EXPECT_TRUE(s) << str(text);
  return s ? *s : cron_schedule::parse("@yearly").value();
}
std::string after(string_view schedule, string_view t, int offset = 0) {
  return text_of(plan(schedule).next_after(when(t), offset));
}

TEST(Cron, FindsTheNextTime) {
  const string_view now = "2026-12-28T10:20:30Z"; // a Monday
  EXPECT_EQ(after("* * * * *", now), "2026-12-28T10:21:00Z");
  EXPECT_EQ(after("* * * * * *", now), "2026-12-28T10:20:31Z");
  EXPECT_EQ(after("*/15 * * * *", now), "2026-12-28T10:30:00Z");
  EXPECT_EQ(after("20 10 * * *", now), "2026-12-29T10:20:00Z");
  EXPECT_EQ(after("31 20 10 * * *", now), "2026-12-28T10:20:31Z");
  EXPECT_EQ(after("30 20 10 * * *", now), "2026-12-29T10:20:30Z") << "after it, not at it";
  EXPECT_EQ(after("4 1 0 * * *", now), "2026-12-29T00:01:04Z");
  EXPECT_EQ(after("30 2 * * mon-fri", "2027-01-01T12:00:00Z"), "2027-01-04T02:30:00Z");
  EXPECT_EQ(after("5 8-18/5 * * *", now), "2026-12-28T13:05:00Z");
  EXPECT_EQ(after("0 0 31 * *", "2027-01-31T00:00:00Z"), "2027-03-31T00:00:00Z");
  EXPECT_EQ(after("0 0 29 2 *", now), "2028-02-29T00:00:00Z");
  EXPECT_EQ(after("0 0 29 feb *", "2096-03-01T00:00:00Z"), "2104-02-29T00:00:00Z") << "2100 has no such day";
  EXPECT_EQ(after("0 0 29 2 */7", now), "2032-02-29T00:00:00Z") << "a Sunday";
  EXPECT_EQ(after("@yearly", now), "2027-01-01T00:00:00Z");
  EXPECT_EQ(after("@monthly", now), "2027-01-01T00:00:00Z");
  EXPECT_EQ(after("@weekly", now), "2027-01-03T00:00:00Z");
  EXPECT_EQ(after(" @daily ", now), "2026-12-29T00:00:00Z");
  EXPECT_EQ(after("@hourly", now), "2026-12-28T11:00:00Z");
  EXPECT_EQ(after("@hourly", "9999-12-31T23:00:00Z"), "never");
  EXPECT_EQ(after("* * * * * *", "9999-12-31T23:59:59Z"), "never");
  EXPECT_EQ(after("0 0 1 1 *", "0000-01-01T00:00:00Z"), "0001-01-01T00:00:00Z");
}

TEST(Cron, EitherDay) {
  EXPECT_EQ(after("0 0 13 * fri", "2026-12-28T00:00:00Z"), "2027-01-01T00:00:00Z") << "a Friday";
  EXPECT_EQ(after("0 0 13 * fri", "2027-01-08T00:00:00Z"), "2027-01-13T00:00:00Z") << "a Wednesday";
  EXPECT_EQ(after("0 0 */31 * mon", "2026-12-28T00:00:00Z"), "2027-02-01T00:00:00Z") << "both, after a star";
}

TEST(Cron, KnowsOffsets) {
  // Half past two at one hour east of UTC, and at five and a half west.
  EXPECT_EQ(after("30 2 * * *", "2026-12-28T01:29:59Z", 60), "2026-12-28T01:30:00Z");
  EXPECT_EQ(after("30 2 * * *", "2026-12-28T01:30:00Z", 60), "2026-12-29T01:30:00Z");
  EXPECT_EQ(after("30 2 1 * *", "2026-12-28T00:00:00Z", -330), "2027-01-01T08:00:00Z");
  EXPECT_EQ(after("0 0 1 1 *", "2026-12-28T00:00:00Z", 60), "2026-12-31T23:00:00Z");
  EXPECT_TRUE(plan("0 0 1 1 *").matches(when("2026-12-31T23:00:00Z"), 60));
  EXPECT_FALSE(plan("0 0 1 1 *").matches(when("2026-12-31T23:00:00Z")));
}

TEST(Cron, ReadsTheSameInManyWays) {
  EXPECT_TRUE(plan("0 0 * jan,MAR Sun") == plan("  00\t0  * 1,3 7 "));
  EXPECT_TRUE(plan("0 0 * * fri-sun") == plan("0 0 * * 0,5,6"));
  EXPECT_TRUE(plan("0 0 * * fri-7") == plan("0 0 * * 5,6,7"));
  EXPECT_TRUE(plan("50/5 * * * *") == plan("50,55 * * * *"));
  EXPECT_TRUE(plan("0 1 2 3 4") == plan("0 0 1 2 3 4"));
  EXPECT_TRUE(plan("0 0 1 * 1") != plan("0 0 1 * 2"));
  EXPECT_TRUE(reloco::from_str<cron_schedule>("@daily"));
}

TEST(Cron, RefusesWhatIsNoSchedule) {
  for (const string_view text : {"",
                                 " ",
                                 "*",
                                 "* * * *",
                                 "* * * * * * *",
                                 "60 * * * *",
                                 "* 24 * * *",
                                 "* * 0 * *",
                                 "* * 32 * *",
                                 "* * * 0 *",
                                 "* * * 13 *",
                                 "* * * * 8",
                                 "*/0 * * * *",
                                 "*/ * * * *",
                                 "/5 * * * *",
                                 "5- * * * *",
                                 "-5 * * * *",
                                 "9-5 * * * *",
                                 "1,,2 * * * *",
                                 "1, * * * *",
                                 ",1 * * * *",
                                 "1-2-3 * * * *",
                                 "1/2/3 * * * *",
                                 "+1 * * * *",
                                 "1000 * * * *",
                                 "mon * * * *",
                                 "* * * mon *",
                                 "* * * * jan",
                                 "* * * * mo",
                                 "** * * * *",
                                 "*-5 * * * *",
                                 "0 0 30 2 *",
                                 "0 0 31 4,6,9,11 *",
                                 "@reboot",
                                 "@",
                                 "@Daily",
                                 "x"}) {
    EXPECT_EQ(cron_schedule::parse(text).error(), error::invalid_argument) << str(text);
  }
  EXPECT_TRUE(cron_schedule::parse("0 0 30 2 mon")) << "it still comes on Mondays";
}

class dice {
public:
  std::uint32_t roll(std::uint32_t n) {
    state_ = state_ * 1664525U + 1013904223U;
    return (state_ >> 8) % n;
  }
  std::string field(std::uint32_t low, std::uint32_t high) {
    const std::uint32_t a = low + roll(high - low + 1);
    const std::uint32_t b = a + roll(high - a + 1);
    switch (roll(4)) {
    case 0:
      return "*";
    case 1:
      return std::to_string(a);
    case 2:
      return std::to_string(a) + "-" + std::to_string(b);
    default:
      return "*/" + std::to_string(1 + roll(high)) + "," + std::to_string(b);
    }
  }

private:
  std::uint32_t state_{1};
};

TEST(Cron, AgreesWithLookingAtEachMinute) {
  dice random;
  for (int i = 0; i < 300; ++i) {
    const std::string text = random.field(0, 59) + " " + random.field(0, 23) + " " + random.field(1, 31) + " " +
                             random.field(1, 12) + " " + random.field(0, 7);
    const auto s = cron_schedule::parse(text);
    if (!s) {
      continue;
    }
    const int offset = static_cast<int>(random.roll(1681)) - 840;
    const std::int64_t start = 1'700'000'000 + static_cast<std::int64_t>(random.roll(200'000'000));
    const auto next = s->next_after(civil_time::from_unix(start).value(), offset);
    ASSERT_TRUE(next.has_value()) << text;
    ASSERT_TRUE(s->matches(*next, offset)) << text;
    const std::int64_t first_minute = start / 60 * 60 + 60;
    const std::int64_t end = std::min(next->unix_seconds(), start + 86'400 * 10);
    for (std::int64_t t = first_minute; t < end; t += 60) {
      ASSERT_FALSE(s->matches(civil_time::from_unix(t).value(), offset)) << text << " at " << t;
    }
  }
}

TEST(Cron, TimerRunsWorkOnce) {
  cron_timer job(plan("0 * * * *"), when("2026-12-28T10:20:30.25Z"));
  EXPECT_EQ(text_of(job.next()), "2026-12-28T11:00:00Z");
  EXPECT_EQ(job.wait(when("2026-12-28T10:20:30.25Z")), duration::from_mins(1));
  EXPECT_EQ(job.wait(when("2026-12-28T10:59:58.25Z")), duration::from_millis(1750));
  EXPECT_FALSE(job.take(when("2026-12-28T10:59:59.999Z")).has_value());
  EXPECT_EQ(job.wait(when("2026-12-28T11:00:01Z")), duration());
  EXPECT_EQ(text_of(job.take(when("2026-12-28T11:00:01Z"))), "2026-12-28T11:00:00Z");
  EXPECT_FALSE(job.take(when("2026-12-28T11:00:02Z")).has_value());
  // Set back a little: not again.
  EXPECT_FALSE(job.take(when("2026-12-28T10:59:00Z")).has_value());
  EXPECT_FALSE(job.take(when("2026-12-28T11:00:00Z")).has_value());
  EXPECT_EQ(text_of(job.next()), "2026-12-28T12:00:00Z");
}

TEST(Cron, TimerWithAClockThatIsSet) {
  // From a clock that did not know the time to the right one: what is long past does not matter.
  cron_timer nightly(plan("30 2 * * *"), when("1970-01-01T00:00:05Z"));
  EXPECT_FALSE(nightly.take(when("2026-12-28T10:00:00Z")).has_value());
  EXPECT_EQ(text_of(nightly.next()), "2026-12-29T02:30:00Z");
  // But if one of the times was just now, it counts.
  EXPECT_EQ(text_of(nightly.take(when("2027-03-01T02:45:00Z"))), "2027-03-01T02:30:00Z");
  // Far back: planned anew.
  EXPECT_FALSE(nightly.take(when("2026-12-28T01:00:00Z")).has_value());
  EXPECT_EQ(text_of(nightly.next()), "2026-12-28T02:30:00Z");
  nightly.set_utc_offset(120, when("2026-12-28T01:00:00Z"));
  EXPECT_EQ(text_of(nightly.next()), "2026-12-29T00:30:00Z");

  cron_timer last(plan("@yearly"), when("9999-06-01T00:00:00Z"));
  EXPECT_FALSE(last.next().has_value());
  EXPECT_EQ(last.wait(when("9999-06-01T00:00:00Z")), duration::from_mins(1));
  EXPECT_FALSE(last.take(when("9999-12-31T23:59:59Z")).has_value());
}

TEST(Cron, CalendarClock) {
  const reloco::calendar_clock clock(1000);
  EXPECT_FALSE(clock.is_set());
  EXPECT_EQ(clock.at(5).error(), error::not_initialized);
  clock.set(10'000, when("2026-12-28T10:00:00.5Z"));
  EXPECT_EQ(text_of(clock.at(10'000).value()), "2026-12-28T10:00:00.500Z");
  EXPECT_EQ(text_of(clock.at(11'600).value()), "2026-12-28T10:00:02.100Z");
  EXPECT_EQ(text_of(clock.at(8'900).value()), "2026-12-28T09:59:59.400Z");
  EXPECT_EQ(clock.at(~std::uint64_t{0}).error(), error::out_of_range);
  EXPECT_EQ(clock.ticks(duration::from_millis(1500)), 1500U);
  EXPECT_EQ(clock.ticks(duration::from_nanos(1)), 1U);
  EXPECT_EQ(clock.ticks((duration::max)()), ~std::uint64_t{0});
  const reloco::calendar_clock odd(32'768);
  odd.set(0, when("2026-12-28T10:00:00Z"));
  EXPECT_EQ(text_of(odd.at(32'768 * 3 + 16'384).value()), "2026-12-28T10:00:03.500Z");
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> work(const reloco::timer_queue<4> &timers, const reloco::calendar_clock &calendar,
                        const reloco::cell<int> &runs, const reloco::cell<std::uint64_t> &last) {
  cron_timer job(plan("*/10 * * * *"), calendar.at(timers.now()).value());
  for (;;) {
    const std::uint64_t wait = calendar.ticks(job.wait(calendar.at(timers.now()).value()));
    const auto slept = co_await reloco::sleep_until(timers, timers.now() + wait);
    if (!slept) {
      co_return;
    }
    if (job.take(calendar.at(timers.now()).value()).has_value()) {
      runs.set(runs.get() + 1);
      last.set(timers.now());
    }
  }
}

TEST(Cron, WithATimerQueue) {
  const reloco::timer_queue<4> timers;
  const reloco::calendar_clock calendar(1000);
  calendar.set(0, when("2026-12-28T10:09:00Z"));
  const reloco::cell<int> runs{0};
  const reloco::cell<std::uint64_t> last{0};
  reloco::static_executor<2> tasks;
  ASSERT_TRUE(tasks.try_spawn(work(timers, calendar, runs, last)).has_value());
  auto run_to = [&](std::uint64_t end) {
    for (std::uint64_t t = timers.now(); t <= end; t += 500) {
      (void)timers.advance_to(t);
      (void)tasks.run_until_idle();
    }
  };
  run_to(59'500);
  EXPECT_EQ(runs.get(), 0);
  run_to(60'000);
  EXPECT_EQ(runs.get(), 1);
  EXPECT_EQ(last.get(), 60'000U);
  // The clock was slow by eight minutes: that is noticed within one.
  calendar.set(70'000, when("2026-12-28T10:18:10Z"));
  run_to(180'000);
  EXPECT_EQ(runs.get(), 2);
  EXPECT_EQ(last.get(), 180'000U);
}
#endif

} // namespace
