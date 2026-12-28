// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/lifetime.hpp"
#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/cell.hpp>
#include <reloco/coroutine.hpp>
#include <reloco/executor.hpp>
#include <reloco/poll_task.hpp>
#include <reloco/timer_queue.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#if RELOCO_HAS_COROUTINES

namespace {

using reloco::error;
using reloco::result;
using reloco::task;
using reloco::unexpected;

// Manually completed event: awaiting it suspends until `fire()`.
// Shared by the task that waits on it and the code that fires it: it changes through cells (Rust's `&self`).
struct manual_event {
  reloco::cell<std::coroutine_handle<>> waiter{std::coroutine_handle<>{}};
  reloco::cell<bool> fired{false};

  bool await_ready() const noexcept { return fired.get(); }
  void await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept { waiter.set(h); }
  void await_resume() const noexcept {}
  void fire() const {
    fired.set(true);
    if (auto w = waiter.replace(std::coroutine_handle<>{}))
      w.resume();
  }
};

struct destructor_probe {
  int *counter;
  explicit destructor_probe(int *c RELOCO_LIFETIMEBOUND) noexcept : counter(c) {}
  destructor_probe(const destructor_probe &) = delete;
  ~destructor_probe() {
    RELOCO_UNSAFE("test code: pointers point at live objects the test made") { ++*counter; }
  }
};

/** Keeps the address of the frame that awaits it, and leaves it suspended. */
struct tell_frame {
  const reloco::cell<std::uintptr_t> &to;
  bool await_ready() const noexcept { return false; }
  void await_suspend(std::coroutine_handle<> h) const noexcept {
    RELOCO_UNSAFE("only a number is made of the address") { to.set(reinterpret_cast<std::uintptr_t>(h.address())); }
  }
  void await_resume() const noexcept {}
};
template <std::size_t Size> task<void> with_room(const reloco::cell<std::uintptr_t> &to) {
  const reloco::array<char, Size> room{};
  co_await tell_frame{to};
  co_await (room[0] == 0 ? result<void>() : result<void>(unexpected(error::invalid_state)));
}

task<int> answer() { co_return 42; }
task<void> nothing() { co_return; }

result<int> parse(int v) {
  if (v < 0)
    return reloco::unexpected(error::invalid_argument);
  return v * 2;
}

task<int> double_it(int v) {
  int r = co_await parse(v);
  co_return r + 1;
}

task<int> chain(int v) {
  auto inner = co_await double_it(v);
  int x = co_await std::move(inner);
  co_return x * 10;
}

task<int> sum(int a, int b) { co_return a + b; }

task<int> direct_error() { co_return reloco::unexpected(error::busy); }

task<void> void_fail() {
  co_await reloco::unexpected(error::io_error);
  co_return;
}

task<int> wait_then(const manual_event &ev, int v) {
  co_await ev;
  co_return v;
}

// Coroutines are free functions, not lambdas: a temporary capturing lambda
// would be destroyed while its coroutine frame still refers to it.
task<int> wait_then_plus_one(const manual_event &ev) {
  auto inner = co_await wait_then(ev, 7);
  int v = co_await std::move(inner);
  co_return v + 1;
}

task<void> suspend_with_probe(const manual_event *e, int *c) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made, which outlive the coroutine") {
    destructor_probe p(c);
    co_await *e;
  }
}

task<int> set_flag_then_one(int *flag) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made, which outlive the coroutine") {
    *flag = 1;
    co_return 1;
  }
}

task<int> cleanup_on_error(int *counter) {
  destructor_probe p(counter);
  int r = co_await parse(-1);
  co_return r;
}

struct object {
  int base = 100;
  task<int> add(int v) { co_return base + v; }
};

class CoroutineTest : public ::testing::Test {};

// Compilers use instructions that need the alignment of operator new; MSVC's max_align_t has less.
TEST_F(CoroutineTest, FramesAreAligned) {
  const reloco::cell<std::uintptr_t> at{0};
  std::vector<task<void>> alive; // so that every frame is somewhere else
  auto check = [&](task<void> t) {
    at.set(0);
    t.resume();
    EXPECT_NE(at.get(), 0U);
    EXPECT_EQ(at.get() % __STDCPP_DEFAULT_NEW_ALIGNMENT__, 0U);
    alive.push_back(std::move(t));
  };
  for (int i = 0; i < 32; ++i) {
    check(with_room<8>(at));
    check(with_room<24>(at));
    check(with_room<104>(at));
    check(with_room<1000>(at));
  }
}

TEST_F(CoroutineTest, LazyUntilResumed) {
  int ran = 0;
  auto t = set_flag_then_one(&ran);
  EXPECT_EQ(ran, 0);
  EXPECT_FALSE(t.done());
  t.resume();
  EXPECT_EQ(ran, 1);
  EXPECT_TRUE(t.done());
  auto r = t.take();
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(r.value(), 1);
}

TEST_F(CoroutineTest, ReturnsValueAndVoid) {
  auto t = answer();
  t.resume();
  auto r = t.take();
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(r.value(), 42);

  auto v = nothing();
  v.resume();
  EXPECT_TRUE(v.take().has_value());
}

TEST_F(CoroutineTest, TakeBeforeDoneIsInvalidState) {
  auto t = answer();
  auto r = t.take();
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error(), error::invalid_state);
}

TEST_F(CoroutineTest, AwaitedResultPropagatesErrorToParent) {
  auto ok = chain(4);
  ok.resume();
  auto r = ok.take();
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(r.value(), 90);

  auto bad = chain(-1);
  bad.resume();
  ASSERT_TRUE(bad.done());
  auto e = bad.take();
  ASSERT_FALSE(e.has_value());
  EXPECT_EQ(e.error(), error::invalid_argument);
}

TEST_F(CoroutineTest, CoReturnUnexpected) {
  auto t = direct_error();
  t.resume();
  auto r = t.take();
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error(), error::busy);
}

TEST_F(CoroutineTest, AwaitUnexpectedInVoidTask) {
  auto t = void_fail();
  t.resume();
  auto r = t.take();
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error(), error::io_error);
}

TEST_F(CoroutineTest, ErrorPathDestroysLocals) {
  int destroyed = 0;
  {
    auto t = cleanup_on_error(&destroyed);
    t.resume();
    EXPECT_TRUE(t.done());
    EXPECT_EQ(destroyed, 0); // frame still alive until the task is dropped
    auto r = t.take();
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error(), error::invalid_argument);
  }
  EXPECT_EQ(destroyed, 1);
}

TEST_F(CoroutineTest, SuspendsOnExternalAwaitableAndResumes) {
  manual_event ev;
  auto outer = wait_then_plus_one(ev);
  outer.resume();
  EXPECT_FALSE(outer.done());
  ev.fire();
  ASSERT_TRUE(outer.done());
  auto r = outer.take();
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(r.value(), 8);
}

TEST_F(CoroutineTest, DroppingSuspendedTaskDestroysFrame) {
  manual_event ev;
  int destroyed = 0;
  {
    auto t = suspend_with_probe(&ev, &destroyed);
    t.resume();
    EXPECT_FALSE(t.done());
  }
  EXPECT_EQ(destroyed, 1);
}

TEST_F(CoroutineTest, CompletesWithValue) {
  auto t = sum(2, 3);
  t.resume();
  auto r = t.take();
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(r.value(), 5);
}

TEST_F(CoroutineTest, MemberCoroutineWorks) {
  object obj;
  auto t = obj.add(5);
  t.resume();
  EXPECT_EQ(t.take().value_or(0), 105);
}

TEST_F(CoroutineTest, FrameComesFromDefaultAllocator) {
  auto t = answer();
  t.resume();
  EXPECT_EQ(t.take().value_or(0), 42);
}

TEST_F(CoroutineTest, MoveTransfersOwnership) {
  auto a = answer();
  auto b = std::move(a);
  b.resume();
  EXPECT_EQ(b.take().value_or(0), 42);
}

// Leaf awaiter that keeps the waker of the poll that suspended it.
struct wake_awaiter {
  reloco::waker *saved;
  bool ready;

  bool await_ready() const noexcept { return ready; }
  template <typename P> void await_suspend(std::coroutine_handle<P> h) noexcept {
    RELOCO_UNSAFE("test code: pointers point at live objects the test made") { *saved = reloco::current_waker(h); }
  }
  void await_resume() const noexcept {}
};

task<int> wait_on(wake_awaiter aw) {
  co_await aw;
  co_return 5;
}

TEST_F(CoroutineTest, PollTaskPendingThenReadyUsingWaker) {
  RELOCO_UNSAFE("test code: casts recover the type the test stored; pointer fields are set to live objects the test "
                "made; pointers point at live objects the test made") {
    int woken = 0;
    reloco::waker outer([](void *d) noexcept { ++*static_cast<int *>(d); }, &woken);
    reloco::context cx(outer);
    reloco::waker saved;
    reloco::poll_task<int> pt(wait_on(wake_awaiter{&saved, false}));

    EXPECT_TRUE(pt.poll(cx).is_pending());
    EXPECT_TRUE(saved.will_wake(outer));
    saved.wake();
    EXPECT_EQ(woken, 1);
  }
}

TEST_F(CoroutineTest, PollTaskReadyImmediately) {
  reloco::waker w;
  reloco::context cx(w);
  reloco::poll_task<int> pt(answer());
  auto p = pt.poll(cx);
  ASSERT_TRUE(p.is_ready());
  EXPECT_EQ(p.value().value(), 42);
}

// ---- static_executor / timer_queue ----

// Suspends until woken from outside; the waker is saved so the test can fire it.
struct park_awaiter {
  reloco::waker *saved;
  bool await_ready() const noexcept { return false; }
  template <typename P> void await_suspend(std::coroutine_handle<P> h) noexcept {
    RELOCO_UNSAFE("test code: pointers point at live objects the test made") { *saved = reloco::current_waker(h); }
  }
  void await_resume() const noexcept {}
};

task<void> park_then_count(reloco::waker *saved, int *steps) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made, which outlive the coroutine") {
    ++*steps;
    co_await park_awaiter{saved};
    ++*steps;
  }
}

TEST_F(CoroutineTest, ExecutorRunsTaskAndResumesAfterWake) {
  reloco::waker saved;
  int steps = 0;
  reloco::static_executor<4> ex; // declared last, dropped first: its tasks borrow the locals above
  ASSERT_TRUE(ex.try_spawn(park_then_count(&saved, &steps)).has_value());
  EXPECT_EQ(ex.active(), 1u);

  EXPECT_EQ(ex.run_until_idle(), 1u);
  EXPECT_EQ(steps, 1);
  EXPECT_EQ(ex.run_until_idle(), 0u); // nothing woke it

  saved.wake();
  EXPECT_EQ(ex.run_until_idle(), 1u);
  EXPECT_EQ(steps, 2);
  EXPECT_EQ(ex.active(), 0u);
}

TEST_F(CoroutineTest, ExecutorRejectsSpawnWhenFull) {
  int steps = 0;
  reloco::static_executor<1> ex; // declared last, dropped first: its tasks borrow the locals above
  RELOCO_UNSAFE("steps outlives the executor's run, which completes every spawned task before the test returns") {
    auto first = ex.try_spawn([](int *n) -> task<void> {
      ++*n;
      co_return;
    }(&steps));
    ASSERT_TRUE(first.has_value());
    auto second = ex.try_spawn([](int *n) -> task<void> {
      ++*n;
      co_return;
    }(&steps));
    ASSERT_FALSE(second.has_value());
    EXPECT_EQ(second.error(), error::capacity_exceeded);
    ex.run_until_idle();
    EXPECT_EQ(steps, 1);
    EXPECT_TRUE(ex.try_spawn([]() -> task<void> { co_return; }()).has_value());
  } // slot reused after completion
}

TEST_F(CoroutineTest, TimerQueueWakesDueSleepersOnly) {
  RELOCO_UNSAFE("test code: casts recover the type the test stored; pointers point at live objects the test made") {
    reloco::timer_queue<2> timers;
    int woken = 0;
    const reloco::waker w([](void *d) noexcept { ++*static_cast<int *>(d); }, &woken);
    ASSERT_TRUE(timers.try_register(10, w).has_value());
    ASSERT_TRUE(timers.try_register(20, w).has_value());
    EXPECT_EQ(timers.try_register(30, w).error(), error::capacity_exceeded);
    EXPECT_EQ(*timers.next_deadline(), 10u);

    EXPECT_EQ(timers.advance_to(9), 0u);
    EXPECT_EQ(timers.advance_to(10), 1u);
    EXPECT_EQ(woken, 1);
    EXPECT_EQ(*timers.next_deadline(), 20u);
    EXPECT_EQ(timers.advance_to(5), 0u); // the clock never goes backwards
    EXPECT_EQ(timers.now(), 10u);
    EXPECT_EQ(timers.advance_to(25), 1u);
    EXPECT_FALSE(timers.next_deadline().has_value());
  }
}

task<void> sleeper(const reloco::timer_queue<4> *timers, std::uint64_t deadline, int *done) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made, which outlive the coroutine") {
    auto r = co_await reloco::sleep_until(*timers, deadline);
    if (r.has_value()) {
      ++*done;
    }
  }
}

TEST_F(CoroutineTest, SleepUntilResumesWhenClockReachesDeadline) {
  reloco::timer_queue<4> timers;
  int done = 0;
  reloco::static_executor<4> ex; // declared last, dropped first: its tasks borrow the locals above
  ASSERT_TRUE(ex.try_spawn(sleeper(&timers, 100, &done)).has_value());
  ex.run_until_idle();
  EXPECT_EQ(done, 0);
  EXPECT_EQ(timers.size(), 1u);

  timers.advance_to(99);
  ex.run_until_idle();
  EXPECT_EQ(done, 0);
  timers.advance_to(100);
  ex.run_until_idle();
  EXPECT_EQ(done, 1);
  EXPECT_EQ(ex.active(), 0u);
}

task<int> sleep_then_answer(const reloco::timer_queue<4> *timers) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made, which outlive the coroutine") {
    (void)co_await reloco::sleep_until(*timers, 5);
    co_return 42;
  }
}

TEST_F(CoroutineTest, BlockOnDrivesTimersThroughIdleCallback) {
  reloco::timer_queue<4> timers;
  int idles = 0;
  reloco::static_executor<4> ex; // declared last, dropped first: its tasks borrow the locals above
  auto r = ex.block_on(sleep_then_answer(&timers), [&] {
    ++idles;
    timers.advance_to(timers.now() + 2); // the "hardware timer" ticks while the executor is idle
  });
  ASSERT_TRUE(r.has_value()) << static_cast<int>(r.error());
  EXPECT_EQ(*r, 42);
  EXPECT_GE(idles, 3);
}

} // namespace

#else

TEST(CoroutineTest, Unavailable) { GTEST_SKIP() << "coroutines require C++20"; }

#endif
