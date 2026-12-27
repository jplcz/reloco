// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/io/coroutine.hpp>
#include <reloco/io/manual_platform.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/scope.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#if RELOCO_HAS_COROUTINES

namespace {

using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::task;
using reloco::io::interest;
using reloco::io::io_events;
using reloco::io::manual_platform;
using reloco::io::manual_source;
using reactor = reloco::io::basic_reactor<manual_platform>;

namespace io = reloco::io;

class IoCoroutineTest : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  reloco::instant now() const noexcept { return r.now(); }
  reactor r;
};

error error_of(const result<void> &v) noexcept { return v ? error{} : v.error(); }

// ---- coroutine bodies (free functions: a coroutine lambda's captures die with the lambda) ----

task<int> read_one(const reactor &re, manual_source &src, std::string &log) {
  auto ev = co_await io::wait_ready(re, &src, interest::readable());
  if (!ev) {
    co_return reloco::unexpected(ev.error());
  }
  log += "ready;";
  co_return 42;
}

task<void> read_until_cancelled(const reactor &re, manual_source &src, const reactor::cancel_signal &sig) {
  auto ev = co_await io::wait_ready(re, &src, interest::readable(), sig);
  co_await std::move(ev); // propagates the error
}

task<void> long_sleep(const reactor &re, const reactor::cancel_signal &sig, bool &was_cancelled) {
  auto s = co_await io::sleep_for(re, duration::from_secs(3600), sig);
  was_cancelled = !s && s.error() == error::operation_canceled;
}

task<void> tick_three_times(const reactor &re, std::vector<std::uint64_t> &at) {
  const auto t0 = re.now();
  for (int i = 0; i < 3; ++i) {
    auto s = co_await io::sleep_for(re, duration::from_millis(250));
    co_await std::move(s);
    at.push_back((re.now() - t0).as_millis());
  }
}

task<void> emit_after(const reactor &re, duration d, const reactor::cancel_signal &sig) {
  auto s = co_await io::sleep_for(re, d);
  co_await std::move(s);
  sig.emit();
}

task<int> inner(const reactor &re, manual_source &src) {
  auto ev = co_await io::wait_ready(re, &src, interest::readable());
  co_await std::move(ev);
  co_return 7;
}

task<int> outer(const reactor &re, manual_source &src) {
  auto a = co_await inner(re, src);
  const int v = co_await std::move(a);
  co_await io::schedule(re);
  co_return v * 6;
}

task<void> sleep_then_mark(const reactor &re, bool &flag) {
  (void)co_await io::sleep_for(re, duration::from_secs(1));
  flag = true;
}

task<void> write_letters(const reactor &re, char c, int n, std::string &log) {
  for (int i = 0; i < n; ++i) {
    log += c;
    co_await io::schedule(re);
  }
}

task<void> wait_then_log(const reactor &re, const reactor::event &ev, char c, std::string &log) {
  auto w = co_await io::wait_event(re, ev);
  co_await std::move(w);
  log += c;
}

reloco::local_task<void> wait_with_timeout(const reactor &re, const reactor::event &ev, error &got) {
  auto w = co_await io::with_timeout(re, duration::from_secs(2),
                                     [&re, &ev](const auto &sig) noexcept { return io::wait_event(re, ev, sig); });
  got = w ? error{} : w.error();
}

reloco::local_task<void> set_after(const reactor &re, const reactor::event &ev, duration d) {
  (void)co_await io::sleep_for(re, d);
  ev.set();
}

} // namespace

TEST_F(IoCoroutineTest, EventResumesEveryWaitingTask) {
  reactor::event ev(r);
  std::string log;
  ASSERT_TRUE(io::spawn(r, wait_then_log(r, ev, 'a', log)));
  ASSERT_TRUE(io::spawn(r, wait_then_log(r, ev, 'b', log)));
  (void)r.poll();
  (void)r.poll();
  EXPECT_EQ(log, "");
  ASSERT_TRUE(io::spawn(r, set_after(r, ev, duration::from_secs(1))));
  EXPECT_TRUE(r.run());
  EXPECT_EQ(log.size(), 2U);
  ASSERT_TRUE(io::spawn(r, wait_then_log(r, ev, 'c', log))); // set: finishes at once
  EXPECT_TRUE(r.run());
  EXPECT_EQ(log.size(), 3U);
}

TEST_F(IoCoroutineTest, EventWaitTimesOutOrIsSetInTime) {
  reactor::event ev(r);
  error got = error::invalid_state;
  const auto start = now();
  ASSERT_TRUE(io::spawn(r, wait_with_timeout(r, ev, got)));
  EXPECT_TRUE(r.run());
  EXPECT_EQ(got, error::timed_out);
  EXPECT_EQ((now() - start).as_secs(), 2U);

  got = error::invalid_state;
  ASSERT_TRUE(io::spawn(r, wait_with_timeout(r, ev, got)));
  ASSERT_TRUE(io::spawn(r, set_after(r, ev, duration::from_secs(1))));
  EXPECT_TRUE(r.run());
  EXPECT_EQ(got, error{});
}

TEST_F(IoCoroutineTest, WaitReadyResumesOnReadiness) {
  manual_source rx;
  std::string log;
  result<int> outcome = reloco::unexpected(error::invalid_state);
  ASSERT_TRUE(io::spawn(r, read_one(r, rx, log), [&outcome](result<int> &&v) noexcept { outcome = std::move(v); }));
  EXPECT_EQ(log, ""); // spawn starts from the reactor, not inline
  (void)r.poll();
  EXPECT_EQ(rx.hooked(), 1U); // suspended in the wait
  EXPECT_FALSE(outcome.has_value());
  rx.set(io_events::readable());
  (void)r.poll();
  ASSERT_TRUE(outcome.has_value());
  EXPECT_EQ(outcome.value(), 42);
  EXPECT_EQ(log, "ready;");
  EXPECT_EQ(rx.hooked(), 0U); // the oneshot watch is gone with the awaiter
  EXPECT_EQ(r.outstanding_work(), 0U);
}

TEST_F(IoCoroutineTest, ReadinessAlreadyThereResumesAtOnce) {
  manual_source rx;
  rx.set(io_events::readable());
  std::string log;
  int value = 0;
  ASSERT_TRUE(io::spawn(r, read_one(r, rx, log), [&value](result<int> &&v) noexcept { value = v ? v.value() : -1; }));
  EXPECT_TRUE(r.run());
  EXPECT_EQ(value, 42);
}

TEST_F(IoCoroutineTest, CancelSignalEndsTheWait) {
  manual_source rx;
  reactor::cancel_signal stop(r);
  error got = error::invalid_state;
  ASSERT_TRUE(
      io::spawn(r, read_until_cancelled(r, rx, stop), [&got](result<void> &&v) noexcept { got = error_of(v); }));
  (void)r.poll();
  EXPECT_EQ(rx.hooked(), 1U);
  stop.emit();
  EXPECT_TRUE(r.run()); // returns: nothing is left once the task ends
  EXPECT_EQ(got, error::operation_canceled);
  EXPECT_EQ(rx.hooked(), 0U);
}

TEST_F(IoCoroutineTest, AlreadyEmittedSignalCancelsAtOnce) {
  reactor::cancel_signal stop(r);
  stop.emit();
  bool cancelled = false;
  const auto start = now();
  ASSERT_TRUE(io::spawn(r, long_sleep(r, stop, cancelled)));
  EXPECT_TRUE(r.run());
  EXPECT_TRUE(cancelled);
  EXPECT_EQ(now(), start); // never slept
}

TEST_F(IoCoroutineTest, SleepsInSequence) {
  std::vector<std::uint64_t> at;
  ASSERT_TRUE(io::spawn(r, tick_three_times(r, at)));
  EXPECT_TRUE(r.run()); // the manual clock jumps to each deadline
  EXPECT_EQ(at, (std::vector<std::uint64_t>{250, 500, 750}));
}

TEST_F(IoCoroutineTest, ReadWithTimeoutUsesOneSignal) {
  // A sleeping helper emits the signal the read waits on: whichever comes first wins.
  manual_source rx;
  reactor::cancel_signal timed_out(r);
  error got = error::invalid_state;
  ASSERT_TRUE(
      io::spawn(r, read_until_cancelled(r, rx, timed_out), [&got](result<void> &&v) noexcept { got = error_of(v); }));
  ASSERT_TRUE(io::spawn(r, emit_after(r, duration::from_secs(5), timed_out)));
  const auto start = now();
  EXPECT_TRUE(r.run());
  EXPECT_EQ(got, error::operation_canceled);
  EXPECT_EQ((now() - start).as_secs(), 5U);
}

TEST_F(IoCoroutineTest, TasksAwaitTasks) {
  manual_source rx;
  int value = 0;
  ASSERT_TRUE(io::spawn(r, outer(r, rx), [&value](result<int> &&v) noexcept { value = v ? v.value() : -1; }));
  (void)r.poll();
  rx.set(io_events::readable());
  EXPECT_TRUE(r.run());
  EXPECT_EQ(value, 42);
}

TEST_F(IoCoroutineTest, SpawnKeepsRunGoingUntilTheTaskEnds) {
  // Nothing else is armed: run() still waits for the sleeping task.
  bool done = false;
  ASSERT_TRUE(io::spawn(r, sleep_then_mark(r, done)));
  EXPECT_EQ(r.outstanding_work(), 2U); // the spawn's guard and the scheduling completion
  EXPECT_TRUE(r.run());
  EXPECT_TRUE(done);
  EXPECT_EQ(r.outstanding_work(), 0U);
}

TEST_F(IoCoroutineTest, ManyTasksInterleave) {
  std::string log;
  ASSERT_TRUE(io::spawn(r, write_letters(r, 'a', 3, log)));
  ASSERT_TRUE(io::spawn(r, write_letters(r, 'b', 3, log)));
  EXPECT_TRUE(r.run());
  EXPECT_EQ(log, "ababab");
}

#if RELOCO_IO_HAS_POSIX && defined(RELOCO_IO_PLATFORM)

namespace {

using mt_reactor = reloco::io::basic_reactor<RELOCO_IO_PLATFORM, reloco::io::multi_threaded>;
constexpr int pool_steps = 50;

task<void> hop_around(const mt_reactor &re, std::atomic<int> &total) {
  for (int i = 0; i < pool_steps; ++i) {
    co_await io::schedule(re);
    total.fetch_add(1);
    if (i % 10 == 0) {
      (void)co_await io::sleep_for(re, duration::from_micros(100));
    }
  }
}

task<void> sleep_forever(const mt_reactor &re, const mt_reactor::cancel_signal &sig, std::atomic<int> &cancelled) {
  auto s = co_await io::sleep_for(re, duration::from_secs(3600), sig);
  if (!s && s.error() == error::operation_canceled) {
    cancelled.fetch_add(1);
  }
}

} // namespace

TEST(IoCoroutineThreads, ManyTasksOnAThreadPool) {
  mt_reactor r;
  ASSERT_TRUE(r.open());
  constexpr int tasks = 64;
  std::atomic<int> total{0};
  std::atomic<int> finished{0};
  for (int i = 0; i < tasks; ++i) {
    ASSERT_TRUE(io::spawn(r, hop_around(r, total), [&finished](result<void> &&) noexcept { finished.fetch_add(1); }));
  }
  auto pool_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> pool; // a dropped handle joins: keep them to run together
    for (int i = 0; i < 4; ++i) {
      {
        auto h = s.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
        ASSERT_TRUE(h.has_value());
        pool.push_back(std::move(*h));
      }
    }
  });
  ASSERT_TRUE(pool_scope.has_value());
  EXPECT_EQ(finished.load(), tasks);
  EXPECT_EQ(total.load(), tasks * pool_steps);
}

TEST(IoCoroutineThreads, CancelFromAnotherThread) {
  mt_reactor r;
  ASSERT_TRUE(r.open());
  mt_reactor::cancel_signal stop(r);
  constexpr int tasks = 32;
  std::atomic<int> cancelled{0};
  for (int i = 0; i < tasks; ++i) {
    ASSERT_TRUE(io::spawn(r, sleep_forever(r, stop, cancelled)));
  }
  auto pool_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> pool; // a dropped handle joins: keep them to run together
    for (int i = 0; i < 3; ++i) {
      {
        auto h = s.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
        ASSERT_TRUE(h.has_value());
        pool.push_back(std::move(*h));
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    {
      auto canceller = s.spawn([&stop]() noexcept { stop.emit(); });
      ASSERT_TRUE(canceller.has_value());
    } // a dropped handle joins
  });
  ASSERT_TRUE(pool_scope.has_value());
  EXPECT_EQ(cancelled.load(), tasks);
}

#endif

// ---- timeouts, when_all, when_any, strands ----

namespace {

task<int> sleep_and_return(const reactor &re, duration d, int value) {
  auto s = co_await io::sleep_for(re, d);
  co_await std::move(s);
  co_return value;
}

task<int> sleep_and_return_unless(const reactor &re, duration d, int value, const reactor::cancel_signal &stop) {
  auto s = co_await io::sleep_for(re, d, stop);
  co_await std::move(s);
  co_return value;
}

task<void> sleep_void(const reactor &re, duration d) {
  auto s = co_await io::sleep_for(re, d);
  co_await std::move(s);
}

task<void> sleep_with_timeout(const reactor &re, duration sleep, duration limit, error &got) {
  auto s =
      co_await io::with_timeout(re, limit, [&re, sleep](auto &sig) noexcept { return io::sleep_for(re, sleep, sig); });
  got = s ? error{} : s.error();
}

task<void> sleep_with_timeout_or_stop(const reactor &re, const reactor::cancel_signal &stop, error &got) {
  auto s = co_await io::with_timeout(
      re, duration::from_secs(10),
      [&re](auto &sig) noexcept { return io::sleep_for(re, duration::from_secs(60), sig); }, stop);
  got = s ? error{} : s.error();
}

task<void> both(const reactor &re, int &a_out, error &b_out) {
  auto [a, b] =
      co_await io::when_all(sleep_and_return(re, duration::from_secs(3), 1), sleep_void(re, duration::from_secs(2)));
  a_out = a ? a.value() : -1;
  b_out = b ? error{} : b.error();
}

task<void> race(const reactor &re, const reactor::cancel_signal &stop, std::size_t &index, int &value) {
  auto first = co_await io::when_any(stop, sleep_and_return_unless(re, duration::from_secs(5), 5, stop),
                                     sleep_and_return_unless(re, duration::from_secs(1), 1, stop),
                                     sleep_and_return_unless(re, duration::from_secs(9), 9, stop));
  index = first.index;
  value = first.value ? first.value.value() : -1;
}

} // namespace

TEST_F(IoCoroutineTest, WithTimeoutTimesOut) {
  error got = error::invalid_state;
  const auto start = now();
  ASSERT_TRUE(io::spawn(r, sleep_with_timeout(r, duration::from_secs(60), duration::from_secs(2), got)));
  EXPECT_TRUE(r.run());
  EXPECT_EQ(got, error::timed_out);
  EXPECT_EQ((now() - start).as_secs(), 2U);
}

TEST_F(IoCoroutineTest, WithTimeoutLetsAFasterWaitFinish) {
  error got = error::invalid_state;
  const auto start = now();
  ASSERT_TRUE(io::spawn(r, sleep_with_timeout(r, duration::from_secs(1), duration::from_secs(5), got)));
  EXPECT_TRUE(r.run()); // returns at 1 s: the timeout's timer went away with the awaiter
  EXPECT_EQ(got, error{});
  EXPECT_EQ((now() - start).as_secs(), 1U);
}

TEST_F(IoCoroutineTest, WithTimeoutAlsoHonoursAnOuterSignal) {
  reactor::cancel_signal stop(r);
  error got = error::invalid_state;
  ASSERT_TRUE(io::spawn(r, sleep_with_timeout_or_stop(r, stop, got)));
  (void)r.poll();
  stop.emit();
  EXPECT_TRUE(r.run());
  EXPECT_EQ(got, error::operation_canceled); // cancelled, not timed out
}

TEST_F(IoCoroutineTest, WhenAllWaitsForEveryTask) {
  int a = 0;
  error b = error::invalid_state;
  const auto start = now();
  ASSERT_TRUE(io::spawn(r, both(r, a, b)));
  EXPECT_TRUE(r.run());
  EXPECT_EQ(a, 1);
  EXPECT_EQ(b, error{});
  EXPECT_EQ((now() - start).as_secs(), 3U); // concurrently: the longest, not the sum
}

TEST_F(IoCoroutineTest, WhenAnyTakesTheFirstAndStopsTheRest) {
  reactor::cancel_signal stop(r);
  std::size_t index = 99;
  int value = 0;
  const auto start = now();
  ASSERT_TRUE(io::spawn(r, race(r, stop, index, value)));
  EXPECT_TRUE(r.run());
  EXPECT_EQ(index, 1U);
  EXPECT_EQ(value, 1);
  EXPECT_EQ((now() - start).as_secs(), 1U); // the others ended on the signal
  EXPECT_TRUE(stop.emitted());
}

#if RELOCO_IO_HAS_POSIX && defined(RELOCO_IO_PLATFORM)

namespace {

struct shared_counter {
  int value = 0; // not atomic: the strand must keep the increments apart
  bool inside = false;
  bool overlapped = false;
};

task<void> count_on_strand(const mt_reactor &re, const mt_reactor::strand &s, shared_counter &c) {
  for (int i = 0; i < 200; ++i) {
    co_await io::schedule(re, s);
    if (c.inside) {
      c.overlapped = true;
    }
    c.inside = true;
    ++c.value;
    std::this_thread::yield();
    c.inside = false;
  }
}

} // namespace

TEST(IoCoroutineThreads, ScheduleOnAStrandSerializes) {
  mt_reactor r;
  ASSERT_TRUE(r.open());
  mt_reactor::strand s(r);
  shared_counter c;
  constexpr int tasks = 8;
  for (int i = 0; i < tasks; ++i) {
    ASSERT_TRUE(io::spawn(r, count_on_strand(r, s, c)));
  }
  auto pool_scope = reloco::scope([&](reloco::thread_scope &threads) noexcept {
    std::vector<reloco::scoped_join_handle<void>> pool; // a dropped handle joins: keep them to run together
    for (int i = 0; i < 4; ++i) {
      {
        auto h = threads.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
        ASSERT_TRUE(h.has_value());
        pool.push_back(std::move(*h));
      }
    }
  });
  ASSERT_TRUE(pool_scope.has_value());
  EXPECT_FALSE(c.overlapped);
  EXPECT_EQ(c.value, tasks * 200);
}

#endif

namespace {
reloco::local_task<int> sleep_then_value(const reactor &re, int v) {
  auto s = co_await io::sleep_for(re, duration::from_secs(10));
  co_await std::move(s);
  co_return v;
}

reloco::local_task<void> join_and_log(io::task_handle<reactor, int> &h, std::string &log) {
  auto v = co_await h.join();
  log += v ? std::to_string(v.value()) : std::string("err");
}
} // namespace

TEST_F(IoCoroutineTest, TaskHandleJoinsTheOutcome) {
  io::task_handle<reactor, int> h(r);
  std::string log;
  ASSERT_TRUE(h.spawn(sleep_then_value(r, 7)));
  EXPECT_TRUE(h.running());
  EXPECT_EQ(h.spawn(sleep_then_value(r, 8)).error(), error::busy);
  ASSERT_TRUE(io::spawn(r, join_and_log(h, log)));
  EXPECT_TRUE(r.run()); // the handle keeps run() going until the task ends
  EXPECT_FALSE(h.running());
  EXPECT_EQ(log, "7");
  ASSERT_TRUE(h.spawn(sleep_then_value(r, 9))); // reusable once finished
  EXPECT_TRUE(r.run());
  auto v = h.take();
  ASSERT_TRUE(v);
  EXPECT_EQ(v.value(), 9);
}

TEST_F(IoCoroutineTest, TaskHandleAbortEndsASuspendedTask) {
  io::task_handle<reactor, int> h(r);
  std::string log;
  ASSERT_TRUE(h.spawn(sleep_then_value(r, 7)));
  ASSERT_TRUE(io::spawn(r, join_and_log(h, log)));
  (void)r.poll();
  (void)r.poll();
  const auto start = now();
  h.abort();
  EXPECT_TRUE(r.run());
  EXPECT_EQ(log, "err");
  EXPECT_EQ(now(), start); // the sleep was cancelled, not waited out
  EXPECT_EQ(r.outstanding_work(), 0U);
}

TEST_F(IoCoroutineTest, TaskHandleDestroyedWhileRunningCancelsItsWaits) {
  {
    io::task_handle<reactor, int> h(r);
    ASSERT_TRUE(h.spawn(sleep_then_value(r, 7)));
    (void)r.poll();
    EXPECT_GT(r.outstanding_work(), 0U);
  }
  EXPECT_EQ(r.outstanding_work(), 0U);
}

TEST_F(IoCoroutineTest, TaskHandleAbortNowEndsItAtOnce) {
  io::task_handle<reactor, int> h(r);
  ASSERT_TRUE(h.spawn(sleep_then_value(r, 7)));
  (void)r.poll();
  h.abort_now();
  EXPECT_FALSE(h.running());
  EXPECT_EQ(h.take().error(), error::operation_canceled);
  ASSERT_TRUE(h.spawn(sleep_then_value(r, 8))); // free for the next task right away
  EXPECT_TRUE(r.run());
  EXPECT_EQ(h.take().value(), 8);
}

#endif // RELOCO_HAS_COROUTINES
