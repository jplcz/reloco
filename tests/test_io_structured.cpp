// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// async_sync.hpp and task_group.hpp.

#include "test_cell.hpp"

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/io/async_sync.hpp>
#include <reloco/io/manual_platform.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/task_group.hpp>
#include <reloco/lifetime.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#if RELOCO_HAS_COROUTINES

namespace {

using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::task;
namespace io = reloco::io;
using reactor = io::basic_reactor<io::manual_platform>;
using permit = io::semaphore_permit<reactor>;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }

class IoStructuredTest : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  void run() const { ASSERT_TRUE(r.run()); }
  reactor r;
};

task<void> hold(const reactor &r, const io::semaphore<reactor> &s, std::size_t n, char c, std::string &log) {
  auto got = co_await io::acquire(s, n);
  EXPECT_TRUE(got);
  log += c;
  (void)co_await io::sleep_for(r, duration::from_millis(10));
}

task<void> try_hold(const io::semaphore<reactor> &s, std::size_t n, const reactor::cancel_signal &stop, error &got) {
  auto p = co_await io::acquire(s, n, stop);
  got = error_of(p);
}

task<void> add_slowly(const reactor &r, const io::async_mutex<reactor, int> &m, int &inside, int &worst) {
  auto g = co_await io::lock(m);
  auto held = co_await std::move(g);
  worst = std::max(worst, ++inside);
  const int before = *held;
  (void)co_await io::sleep_for(r, duration::from_millis(1));
  *held = before + 1;
  --inside;
}

task<int> value_after(const reactor &r, int ms, int v, const reactor::cancel_signal &stop) {
  auto s = co_await io::sleep_for(r, duration::from_millis(static_cast<std::uint64_t>(ms)), stop);
  co_await std::move(s);
  co_return v;
}
task<int> fail_after(const reactor &r, int ms, error e) {
  (void)co_await io::sleep_for(r, duration::from_millis(static_cast<std::uint64_t>(ms)));
  co_return reloco::unexpected(e);
}
task<void> pause(const reactor &r, int ms) {
  (void)co_await io::sleep_for(r, duration::from_millis(static_cast<std::uint64_t>(ms)));
}

} // namespace

// ---- semaphore ----

TEST_F(IoStructuredTest, SemaphoreTryAcquire) {
  const io::semaphore<reactor> s(r, 3);
  {
    auto a = s.try_acquire(2);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->count(), 2U);
    EXPECT_FALSE(s.try_acquire(2).has_value());
    EXPECT_TRUE(s.try_acquire().has_value()); // given back at once
    EXPECT_EQ(s.available(), 1U);
  }
  EXPECT_EQ(s.available(), 3U);
  auto b = s.try_acquire();
  b->forget();
  b.reset();
  EXPECT_EQ(s.available(), 2U);
}

TEST_F(IoStructuredTest, WaitersAreServedInOrderFromTheReactor) {
  const io::semaphore<reactor> s(r, 0);
  const test_cell<std::string> log{};
  io::semaphore_waiter<reactor> a(r);
  io::semaphore_waiter<reactor> b(r);
  a.on_acquired([&log](permit p) noexcept { *log += p.count() == 2 ? 'a' : '?'; });
  b.on_acquired([&log](permit) noexcept { *log += 'b'; });
  a.wait(s, 2);
  b.wait(s, 1);
  s.add_permits(1); // enough for b, but a is first
  EXPECT_FALSE(s.try_acquire().has_value());
  (void)r.poll();
  EXPECT_EQ(*log, "");
  s.add_permits(1);
  EXPECT_EQ(*log, ""); // never inside add_permits
  run();
  EXPECT_EQ(*log, "ab");
  EXPECT_EQ(s.available(), 2U);
}

TEST_F(IoStructuredTest, CancellingAWaiterLosesNoPermit) {
  const io::semaphore<reactor> s(r, 0);
  const test_cell<int> runs{0};
  io::semaphore_waiter<reactor> big(r);
  io::semaphore_waiter<reactor> small(r);
  big.on_acquired([&runs](permit) noexcept { *runs += 100; });
  small.on_acquired([&runs](permit) noexcept { ++*runs; });
  big.wait(s, 5);
  small.wait(s, 1);
  s.add_permits(1);
  EXPECT_TRUE(big.cancel()); // lets the small one through
  EXPECT_FALSE(big.cancel());
  run();
  EXPECT_EQ(*runs, 1);
  EXPECT_EQ(s.available(), 1U);
  small.wait(s, 1); // granted and posted, not yet run
  EXPECT_EQ(s.available(), 0U);
  EXPECT_TRUE(small.cancel());
  EXPECT_EQ(s.available(), 1U);
  {
    io::semaphore_waiter<reactor> dying(r);
    dying.on_acquired([&runs](permit) noexcept { *runs += 100; });
    dying.wait(s, 1);
  }
  EXPECT_EQ(s.available(), 1U);
  run();
  EXPECT_EQ(*runs, 1);
}

TEST_F(IoStructuredTest, HandlerMayDestroyItsWaiter) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const io::semaphore<reactor> s(r, 1);
    const test_cell w(std::make_unique<io::semaphore_waiter<reactor>>(r));
    (*w)->on_acquired([&w](permit) noexcept { w->reset(); });
    (*w)->wait(s);
    run();
    EXPECT_EQ(*w, nullptr);
    EXPECT_EQ(s.available(), 1U);
  }
}

TEST_F(IoStructuredTest, AcquireLimitsTasks) {
  const io::semaphore<reactor> s(r, 2);
  std::string log;
  ASSERT_TRUE(io::spawn(r, hold(r, s, 2, 'a', log)));
  ASSERT_TRUE(io::spawn(r, hold(r, s, 1, 'b', log)));
  ASSERT_TRUE(io::spawn(r, hold(r, s, 2, 'c', log)));
  const auto t0 = r.now();
  run();
  EXPECT_EQ(log, "abc");
  EXPECT_GE((r.now() - t0).as_millis(), 30U);
  EXPECT_EQ(s.available(), 2U);
}

TEST_F(IoStructuredTest, AcquireIsCancelled) {
  const io::semaphore<reactor> s(r, 0);
  const reactor::cancel_signal stop(r);
  error got{};
  ASSERT_TRUE(io::spawn(r, try_hold(s, 1, stop, got)));
  (void)r.poll();
  stop.emit();
  s.add_permits(1); // granted in the same round: cancelled or granted, but never lost
  run();
  EXPECT_TRUE(got == error{} || got == error::operation_canceled);
  EXPECT_EQ(s.available(), 1U);
  got = error{};
  ASSERT_TRUE(io::spawn(r, try_hold(s, 2, stop, got))); // already emitted
  run();
  EXPECT_EQ(got, error::operation_canceled);
  EXPECT_EQ(s.available(), 1U);
}

// ---- mutex ----

TEST_F(IoStructuredTest, MutexIsHeldAcrossWaits) {
  io::async_mutex<reactor, int> m(r, 0);
  int inside = 0;
  int worst = 0;
  for (int i = 0; i < 5; ++i) {
    ASSERT_TRUE(io::spawn(r, add_slowly(r, m, inside, worst)));
  }
  run();
  EXPECT_EQ(m.get_mut(), 5);
  EXPECT_EQ(worst, 1);
}

TEST_F(IoStructuredTest, MutexWaiterAndTryLock) {
  const test_cell<io::async_mutex<reactor, std::string>> m(r, "x");
  io::async_mutex_waiter<reactor, std::string> w(r);
  w.on_locked([](io::async_mutex_guard<reactor, std::string> g) noexcept { *g += "y"; });
  {
    auto g = m->try_lock();
    ASSERT_TRUE(g.has_value());
    EXPECT_FALSE(m->try_lock().has_value());
    w.wait(*m);
    (void)r.poll();
    EXPECT_EQ(**g, "x");
  }
  run();
  EXPECT_EQ(m->get_mut(), "xy");
  EXPECT_TRUE(m->try_lock().has_value());
}

task<void> lock_in_time(const reactor &r, const io::async_mutex<reactor, int> &m, error &got) {
  auto g = co_await io::with_timeout(r, duration::from_millis(5),
                                     [&m](const auto &sig) noexcept { return io::lock(m, sig); });
  got = error_of(g);
}

TEST_F(IoStructuredTest, LockTimesOut) {
  const io::async_mutex<reactor, int> m(r);
  error got{};
  auto g = m.try_lock();
  ASSERT_TRUE(io::spawn(r, lock_in_time(r, m, got)));
  run();
  EXPECT_EQ(got, error::timed_out);
  g.reset();
  ASSERT_TRUE(io::spawn(r, lock_in_time(r, m, got)));
  run();
  EXPECT_EQ(got, error{});
}

// ---- task_group ----

namespace {

// NOLINTNEXTLINE(misc-no-recursion): each one is a task of its own, and there are 4
task<void> count_down(const reactor &r, const io::task_group<reactor> &g, int n, int &ran) {
  ++ran;
  (void)co_await io::sleep_for(r, duration::from_millis(1));
  if (n > 0) {
    EXPECT_TRUE(g.spawn(count_down(r, g, n - 1, ran)));
  }
}

task<void> group_of(const reactor &r, int &ran, bool &joined) {
  io::task_group<reactor> g(r);
  auto empty = co_await g.join(); // nothing to wait for
  EXPECT_TRUE(empty);
  EXPECT_TRUE(g.spawn(count_down(r, g, 3, ran)));
  EXPECT_TRUE(g.spawn(count_down(r, g, 1, ran)));
  auto j = co_await g.join();
  joined = j.has_value();
}

task<void> failing_group(const reactor &r, error &got, std::uint64_t &ms) {
  const auto t0 = r.now();
  io::task_group<reactor> g(r);
  EXPECT_TRUE(g.spawn(value_after(r, 60'000, 1, g.stop_signal())));
  EXPECT_TRUE(g.spawn(fail_after(r, 5, error::broken_pipe)));
  EXPECT_TRUE(g.spawn(fail_after(r, 7, error::not_found))); // later: not the one reported
  got = error_of(co_await g.join());
  ms = (r.now() - t0).as_millis();
}

task<void> stopped_group(const reactor &r, error &got) {
  io::task_group<reactor> g(r);
  EXPECT_TRUE(g.spawn(value_after(r, 60'000, 1, g.stop_signal())));
  (void)co_await io::sleep_for(r, duration::from_millis(1));
  g.stop();
  got = error_of(co_await g.join());
}

task<void> outer_group(const reactor &r, const reactor::cancel_signal &outer, error &got) {
  io::task_group<reactor> g(r, outer);
  EXPECT_TRUE(g.spawn(value_after(r, 60'000, 1, g.stop_signal())));
  got = error_of(co_await g.join());
}

} // namespace

TEST_F(IoStructuredTest, GroupWaitsForEveryTask) {
  int ran = 0;
  bool joined = false;
  ASSERT_TRUE(io::spawn(r, group_of(r, ran, joined)));
  run();
  EXPECT_EQ(ran, 6);
  EXPECT_TRUE(joined);
}

TEST_F(IoStructuredTest, FirstErrorStopsTheGroup) {
  error got{};
  std::uint64_t ms = 0;
  ASSERT_TRUE(io::spawn(r, failing_group(r, got, ms)));
  run();
  EXPECT_EQ(got, error::broken_pipe);
  EXPECT_LT(ms, 1000U);
}

TEST_F(IoStructuredTest, StoppingIsNotAFailureButOuterCancellationIs) {
  error got = error::busy;
  ASSERT_TRUE(io::spawn(r, stopped_group(r, got)));
  run();
  EXPECT_EQ(got, error{});
  const reactor::cancel_signal outer(r);
  ASSERT_TRUE(io::spawn(r, outer_group(r, outer, got)));
  (void)r.poll();
  outer.emit();
  run();
  EXPECT_EQ(got, error::operation_canceled);
}

// ---- try_when_all ----

namespace {

task<void> try_both(const reactor &r, bool fail, error &got, int &sum) {
  const reactor::cancel_signal stop(r);
  auto all =
      fail ? co_await io::try_when_all(stop, value_after(r, 3, 40, stop), fail_after(r, 1, error::not_found),
                                       pause(r, 2))
           : co_await io::try_when_all(stop, value_after(r, 3, 40, stop), value_after(r, 1, 2, stop), pause(r, 2));
  got = error_of(all);
  if (all) {
    auto &[a, b, c] = *all;
    static_assert(std::is_same_v<std::remove_reference_t<decltype(c)>, std::monostate>);
    sum = a + b;
  }
}

} // namespace

TEST_F(IoStructuredTest, TryWhenAllYieldsValuesOrTheFirstError) {
  error got = error::busy;
  int sum = 0;
  ASSERT_TRUE(io::spawn(r, try_both(r, false, got, sum)));
  run();
  EXPECT_EQ(got, error{});
  EXPECT_EQ(sum, 42);
  ASSERT_TRUE(io::spawn(r, try_both(r, true, got, sum)));
  run();
  EXPECT_EQ(got, error::not_found);
}

// ---- several threads ----

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

namespace {

using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;

struct shared_state {
  explicit shared_state(const shared_reactor &r RELOCO_LIFETIMEBOUND) noexcept : slots(r, 3), sum(r, 0) {}
  io::semaphore<shared_reactor> slots;
  io::async_mutex<shared_reactor, long> sum;
  std::atomic<int> inside{0};
  std::atomic<bool> too_many{false};
  std::atomic<int> cancelled{0};
};

task<void> contend(const shared_reactor &r, shared_state &st, int rounds) {
  for (int i = 0; i < rounds; ++i) {
    {
      auto p = co_await io::acquire(st.slots);
      auto slot = co_await std::move(p);
      if (st.inside.fetch_add(1) >= 3) {
        st.too_many = true;
      }
      co_await io::schedule(r);
      st.inside.fetch_sub(1);
    }
    // Gives up at about the time it would be served.
    auto g = co_await io::with_timeout(r, duration::from_micros(20),
                                       [&st](const auto &sig) noexcept { return io::lock(st.sum, sig); });
    if (g) {
      auto held = std::move(*g);
      const long v = *held;
      co_await io::schedule(r);
      *held = v + 1;
    } else {
      st.cancelled.fetch_add(1);
    }
  }
}

task<void> contend_all(const shared_reactor &r, shared_state &st, int tasks, int rounds, bool &ok) {
  for (int again = 0; again < 20; ++again) {
    io::task_group<shared_reactor> g(r);
    for (int i = 0; i < tasks; ++i) {
      EXPECT_TRUE(g.spawn(contend(r, st, rounds)));
    }
    auto j = co_await g.join();
    ok = j.has_value();
  }
}

} // namespace

TEST(IoStructuredThreads, GroupSemaphoreAndMutex) {
  RELOCO_UNSAFE("test code: the reactor and the state outlive the threads, which are joined below") {
    shared_reactor r;
    ASSERT_TRUE(r.open());
    shared_state st(r);
    bool ok = false;
    ASSERT_TRUE(io::spawn(r, contend_all(r, st, 16, 20, ok)));
    with_threads([&](scoped_threads &threads) {
      for (int i = 0; i < 4; ++i) {
        threads.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
      }
    });
    EXPECT_TRUE(ok);
    EXPECT_FALSE(st.too_many);
    EXPECT_EQ(st.slots.available(), 3U);
    EXPECT_TRUE(st.sum.try_lock().has_value());
    EXPECT_EQ(st.sum.get_mut() + st.cancelled.load(), 20L * 16 * 20);
  }
}

#endif // RELOCO_IO_HAS_DEFAULT_PLATFORM

#endif // RELOCO_HAS_COROUTINES
