// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// blocking_pool.hpp, on the platform's default reactor. Built as C++17 and as C++20.

#include <gtest/gtest.h>

#include <reloco/io/blocking_pool.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/unique_ptr.hpp>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>

namespace {

using reloco::error;
using reloco::result;
namespace io = reloco::io;
using reactor = io::reactor;
using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;
using box = reloco::unique_ptr<int>;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }

/** Keeps a pool's thread busy until opened. */
class gate {
public:
  void wait() noexcept {
    entered_.store(true);
    while (!open_.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  void open() noexcept { open_.store(true); }
  void wait_until_entered() const noexcept {
    while (!entered_.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

private:
  std::atomic<bool> entered_{false};
  std::atomic<bool> open_{false};
};

class IoBlockingTest : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  reactor r;
  io::blocking_pool pool;
};

} // namespace

TEST_F(IoBlockingTest, RunsWorkElsewhereAndTheHandlerHere) {
  ASSERT_TRUE(pool.start(2));
  EXPECT_EQ(pool.thread_count(), 2U);
  io::blocking_op<reactor, int> op(r, pool);
  const auto here = std::this_thread::get_id();
  std::atomic<bool> elsewhere{false};
  int got = 0;
  op.start(
      [&elsewhere, here]() noexcept {
        elsewhere.store(std::this_thread::get_id() != here);
        return 42;
      },
      [&got, here](result<int> v) noexcept {
        EXPECT_EQ(std::this_thread::get_id(), here);
        got = v ? *v : -1;
      });
  EXPECT_TRUE(op.busy());
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(elsewhere.load());
  EXPECT_EQ(got, 42);
  EXPECT_FALSE(op.busy());
}

TEST_F(IoBlockingTest, ResultsAreNotNestedAndMayBeMoveOnly) {
  ASSERT_TRUE(pool.start(1));
  io::blocking_op<reactor, box> boxes(r, pool);
  io::blocking_op<reactor, void> nothing(r, pool);
  io::blocking_op<reactor, int> fails(r, pool);
  int got = 0;
  bool done = false;
  error e{};
  boxes.start([]() noexcept { return box::try_create(7); }, [&got](result<box> v) noexcept { got = v ? **v : -1; });
  nothing.start([]() noexcept {}, [&done](result<void> v) noexcept { done = v.has_value(); });
  fails.start([]() noexcept -> result<int> { return reloco::unexpected(error::timed_out); },
              [&e](result<int> v) noexcept { e = error_of(v); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, 7);
  EXPECT_TRUE(done);
  EXPECT_EQ(e, error::timed_out);
}

TEST_F(IoBlockingTest, AnOperationIsReusedFromItsHandler) {
  ASSERT_TRUE(pool.start(1));
  struct loop {
    io::blocking_op<reactor, int> op;
    int left{100};
    int sum{0};
    void go() noexcept {
      op.start([n = left]() noexcept { return n; },
               [this](result<int> v) noexcept {
                 sum += *v;
                 if (--left != 0) {
                   go();
                 }
               });
    }
  };
  loop l{{r, pool}};
  l.go();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(l.sum, 5050);
}

TEST_F(IoBlockingTest, CancelTakesBackOnlyWorkThatHasNotBegun) {
  ASSERT_TRUE(pool.start(1));
  gate g;
  std::atomic<bool> second_ran{false};
  io::blocking_op<reactor, int> first(r, pool);
  io::blocking_op<reactor, int> second(r, pool);
  io::blocking_op<reactor, int> third(r, pool);
  std::vector<error> got(3, error::busy);
  reactor::cancel_signal stop(r);
  first.start(
      [&g]() noexcept {
        g.wait();
        return 1;
      },
      [&got](result<int> v) noexcept { got[0] = error_of(v); });
  second.start(
      [&second_ran]() noexcept {
        second_ran.store(true);
        return 2;
      },
      [&got](result<int> v) noexcept { got[1] = error_of(v); });
  third.start([]() noexcept { return 3; }, [&got](result<int> v) noexcept { got[2] = error_of(v); }, stop);
  g.wait_until_entered();
  EXPECT_FALSE(first.cancel());
  EXPECT_TRUE(second.cancel());
  EXPECT_FALSE(second.cancel());
  (void)stop.emit();
  ASSERT_TRUE(r.poll()); // takes the third back while the first still holds the thread
  g.open();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, (std::vector<error>{error{}, error::operation_canceled, error::operation_canceled}));
  EXPECT_FALSE(second_ran.load());

  // Emitted before the start: the work never runs.
  second.start(
      [&second_ran]() noexcept {
        second_ran.store(true);
        return 2;
      },
      [&got](result<int> v) noexcept { got[1] = error_of(v); }, stop);
  got[1] = error::busy;
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got[1], error::operation_canceled);
  EXPECT_FALSE(second_ran.load());
}

TEST_F(IoBlockingTest, DestroyingAnOperationWaitsForItsWork) {
  ASSERT_TRUE(pool.start(1));
  for (int round = 0; round < 20; ++round) {
    gate g;
    std::atomic<bool> finished{false};
    bool handled = false;
    std::thread opener;
    {
      io::blocking_op<reactor, int> running(r, pool);
      io::blocking_op<reactor, int> queued(r, pool);
      running.start(
          [&]() noexcept {
            g.wait();
            finished.store(true);
            return 1;
          },
          [&handled](result<int>) noexcept { handled = true; });
      queued.start([]() noexcept { return 1; }, // taken back, or run if the thread got to it first
                   [&handled](result<int>) noexcept { handled = true; });
      g.wait_until_entered();
      opener = std::thread([&g] { g.open(); });
    }
    EXPECT_TRUE(finished.load());
    opener.join();
    ASSERT_TRUE(r.run());
    EXPECT_FALSE(handled);
  }
}

TEST_F(IoBlockingTest, StopFinishesWhatIsQueuedAndRefusesMore) {
  ASSERT_TRUE(pool.start(1));
  std::atomic<int> ran{0};
  std::vector<std::unique_ptr<io::blocking_op<reactor, void>>> ops;
  int handled = 0;
  for (int i = 0; i < 20; ++i) {
    ops.push_back(std::make_unique<io::blocking_op<reactor, void>>(r, pool));
    ops.back()->start([&ran]() noexcept { ran.fetch_add(1); },
                      [&handled](result<void> v) noexcept { handled += v ? 1 : 100; });
  }
  pool.stop();
  EXPECT_EQ(ran.load(), 20);
  EXPECT_EQ(pool.thread_count(), 0U);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(handled, 20);
  error got{};
  ops[0]->start([]() noexcept {}, [&got](result<void> v) noexcept { got = error_of(v); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, error::invalid_state);
}

TEST_F(IoBlockingTest, AThreadOfTheProgramCanServe) {
  std::thread own([this] { pool.serve(); });
  io::blocking_op<reactor, int> op(r, pool);
  int got = 0;
  op.start([]() noexcept { return 5; }, [&got](result<int> v) noexcept { got = *v; });
  EXPECT_TRUE(r.run());
  pool.stop();
  own.join();
  EXPECT_EQ(got, 5);
}

TEST(IoBlockingThreadsTest, SeveralThreadsRunTheReactor) {
  shared_reactor r;
  ASSERT_TRUE(r.open());
  io::blocking_pool pool;
  ASSERT_TRUE(pool.start(4));
  std::atomic<int> sum{0};
  struct loop {
    loop(const shared_reactor &reactor, const io::blocking_pool &pool, std::atomic<int> &to)
        : op(reactor, pool), sum(to) {}
    void go() noexcept {
      op.start([]() noexcept { return 1; },
               [this](result<int> v) noexcept {
                 sum.fetch_add(*v);
                 if (--left != 0) {
                   go();
                 }
               });
    }
    io::blocking_op<shared_reactor, int> op;
    std::atomic<int> &sum;
    int left{200};
  };
  std::vector<std::unique_ptr<loop>> loops;
  for (int i = 0; i < 16; ++i) {
    loops.push_back(std::make_unique<loop>(r, pool, sum));
    loops.back()->go();
  }
  std::vector<std::thread> threads;
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back([&r] { EXPECT_TRUE(r.run()); });
  }
  for (std::thread &t : threads) {
    t.join();
  }
  EXPECT_EQ(sum.load(), 16 * 200);
}

#if RELOCO_HAS_COROUTINES

namespace {

reloco::task<int> add_up(const reactor &r, const io::blocking_pool &pool) {
  const std::vector<int> v{1, 2, 3}; // the work may borrow from the coroutine
  auto sum = co_await io::run_blocking(r, pool, [&v]() noexcept { return v[0] + v[1] + v[2]; });
  auto b = co_await io::run_blocking(r, pool, []() noexcept { return box::try_create(4); });
  EXPECT_TRUE(b);
  co_return co_await std::move(sum) + (b ? **b : 0);
}

reloco::task<void> blocked(const reactor &r, const io::blocking_pool &pool, const reactor::cancel_signal &stop) {
  auto v = co_await io::run_blocking(r, pool, []() noexcept { return 1; }, stop);
  (void)co_await std::move(v);
}

} // namespace

TEST_F(IoBlockingTest, Coroutine) {
  ASSERT_TRUE(pool.start(1));
  int got = 0;
  ASSERT_TRUE(io::spawn(r, add_up(r, pool), [&got](result<int> v) noexcept { got = v ? *v : -1; }));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, 10);
}

TEST_F(IoBlockingTest, CoroutineCancelledBeforeItsWorkBegins) {
  reactor::cancel_signal stop(r); // the pool has no thread, so the work stays queued
  error got{};
  ASSERT_TRUE(io::spawn(r, blocked(r, pool, stop), [&got](result<void> v) noexcept { got = error_of(v); }));
  reactor::completion emit(r);
  emit.on_run([&stop]() noexcept { (void)stop.emit(); });
  (void)emit.post();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, error::operation_canceled);
}

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_DEFAULT_PLATFORM
