// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/cell.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/poll_platform.hpp>
#include <reloco/io/signals.hpp>
#include <reloco/scope.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <optional>
#include <thread>
#include <vector>

#if RELOCO_IO_HAS_POSIX && defined(RELOCO_IO_PLATFORM)

#include <signal.h>
#include <unistd.h>

namespace {

using reloco::error;
using reloco::result;

namespace io = reloco::io;

using reactor = io::basic_reactor<RELOCO_IO_PLATFORM>;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }

// A previous action to check restore() against.
std::atomic<int> previous_handler_runs{0};
void previous_handler(int) noexcept { previous_handler_runs.fetch_add(1); }

class IoSignalsTest : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  reactor r;
};

} // namespace

TEST_F(IoSignalsTest, AsyncWaitGetsTheSignal) {
  RELOCO_UNSAFE("test code: values are checked present before they are dereferenced") {
    // Declared before the object whose callback captures it: the callback must not outlive it.
    const test_cell<std::optional<result<int>>> got{};
    io::signal_set<reactor> sigs(r);
    ASSERT_TRUE(sigs.add(SIGUSR1));
    sigs.async_wait([&got](result<int> signo) noexcept { got->emplace(signo); });
    (void)r.poll();
    EXPECT_FALSE(got->has_value());
    ASSERT_EQ(::raise(SIGUSR1), 0);
    EXPECT_TRUE(r.run()); // the wait was the only work
    ASSERT_TRUE(got->has_value());
    ASSERT_TRUE((*got)->has_value());
    EXPECT_EQ((*got)->value(), SIGUSR1);
  }
}

TEST_F(IoSignalsTest, SignalsWhileNobodyWaitsAreKept) {
  // Declared before the object whose callback captures it: the callback must not outlive it.
  const test_cell<std::vector<int>> seen{};
  reloco::cell<bool> inline_call(true); // shared with the callback the set keeps (Rust's Cell)
  io::signal_set<reactor> sigs(r);
  ASSERT_TRUE(sigs.add(SIGUSR1));
  ASSERT_TRUE(sigs.add(SIGUSR2));
  ASSERT_EQ(::raise(SIGUSR1), 0);
  ASSERT_EQ(::raise(SIGUSR2), 0);
  ASSERT_EQ(::raise(SIGUSR1), 0); // raise() delivers before it returns: three occurrences
  for (int i = 0; i < 3; ++i) {
    inline_call.set(true);
    sigs.async_wait([&seen, &inline_call](result<int> signo) noexcept {
      EXPECT_FALSE(inline_call.get()); // never inside async_wait, even with signals pending
      seen->push_back(signo.value_or(-1));
    });
    inline_call.set(false);
    EXPECT_TRUE(r.run());
  }
  ASSERT_EQ(seen->size(), 3U);
  EXPECT_EQ(std::count(seen->begin(), seen->end(), SIGUSR1), 2);
  EXPECT_EQ(std::count(seen->begin(), seen->end(), SIGUSR2), 1);
}

TEST_F(IoSignalsTest, EverySetGetsEveryOccurrence) {
  const test_cell<int> got_a{0};
  const test_cell<int> got_b{0};
  io::signal_set<reactor> a(r);
  io::signal_set<reactor> b(r);
  ASSERT_TRUE(a.add(SIGUSR1));
  ASSERT_TRUE(b.add(SIGUSR1));
  a.async_wait([&got_a](result<int> s) noexcept { *got_a = s.value_or(-1); });
  b.async_wait([&got_b](result<int> s) noexcept { *got_b = s.value_or(-1); });
  ASSERT_EQ(::raise(SIGUSR1), 0);
  EXPECT_TRUE(r.run());
  EXPECT_EQ(*got_a, SIGUSR1);
  EXPECT_EQ(*got_b, SIGUSR1);
}

TEST_F(IoSignalsTest, TheLastRemoveRestoresThePreviousAction) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call; pointer fields are set to "
                "live objects the test made") {
    struct ::sigaction sa{};
    sa.sa_handler = &previous_handler;
    (void)sigemptyset(&sa.sa_mask); // unqualified: a macro on macOS
    struct ::sigaction saved{};
    ASSERT_EQ(::sigaction(SIGUSR2, &sa, &saved), 0);
    previous_handler_runs = 0;
    {
      io::signal_set<reactor> a(r);
      io::signal_set<reactor> b(r);
      ASSERT_TRUE(a.add(SIGUSR2));
      ASSERT_TRUE(b.add(SIGUSR2));
      ASSERT_TRUE(a.remove(SIGUSR2));
      ASSERT_EQ(::raise(SIGUSR2), 0);
      EXPECT_EQ(previous_handler_runs.load(), 0); // b still has it
      EXPECT_EQ(error_of(a.remove(SIGUSR2)), error::not_found);
    } // b's destructor removes the last one
    ASSERT_EQ(::raise(SIGUSR2), 0);
    EXPECT_EQ(previous_handler_runs.load(), 1);
    ASSERT_EQ(::sigaction(SIGUSR2, &saved, nullptr), 0);
  }
}

TEST_F(IoSignalsTest, RemovingASignalDropsItsPendingOccurrences) {
  // Declared before the object whose callback captures it: the callback must not outlive it.
  const test_cell<int> got{0};
  io::signal_set<reactor> sigs(r);
  ASSERT_TRUE(sigs.add(SIGUSR1));
  ASSERT_TRUE(sigs.add(SIGUSR2));
  ASSERT_EQ(::raise(SIGUSR1), 0);
  ASSERT_TRUE(sigs.remove(SIGUSR1));
  ASSERT_EQ(::raise(SIGUSR2), 0);
  sigs.async_wait([&got](result<int> s) noexcept { *got = s.value_or(-1); });
  EXPECT_TRUE(r.run());
  EXPECT_EQ(*got, SIGUSR2);
}

TEST_F(IoSignalsTest, BadSignalsAreRefused) {
  io::signal_set<reactor> sigs(r);
  EXPECT_EQ(error_of(sigs.add(SIGKILL)), error::invalid_argument);
  EXPECT_EQ(error_of(sigs.add(SIGSTOP)), error::invalid_argument);
  EXPECT_EQ(error_of(sigs.add(0)), error::invalid_argument);
  EXPECT_EQ(error_of(sigs.add(64)), error::invalid_argument);
  EXPECT_TRUE(sigs.add(SIGUSR1));
  EXPECT_TRUE(sigs.add(SIGUSR1)); // twice: fine
}

TEST_F(IoSignalsTest, WaitingWithNoSignalsFailsFromTheReactor) {
  // Declared before the object whose callback captures it: the callback must not outlive it.
  const test_cell<error> got{error{}};
  const test_cell<bool> ran{false};
  io::signal_set<reactor> sigs(r);
  sigs.async_wait([&got, &ran](result<int> s) noexcept {
    *got = error_of(s);
    *ran = true;
  });
  EXPECT_FALSE(*ran);
  EXPECT_TRUE(r.run());
  EXPECT_EQ(*got, error::invalid_state);
}

TEST_F(IoSignalsTest, CancelEndsAPendingWait) {
  // Declared before the object whose callback captures it: the callback must not outlive it.
  const test_cell<error> got{error{}};
  // Declared before the set that keeps a wait linked to it: the signal must outlive the set.
  reactor::cancel_signal stop(r);
  io::signal_set<reactor> sigs(r);
  ASSERT_TRUE(sigs.add(SIGUSR1));
  sigs.async_wait([&got](result<int> s) noexcept { *got = error_of(s); });
  (void)r.poll();
  sigs.cancel();
  EXPECT_TRUE(r.run());
  EXPECT_EQ(*got, error::operation_canceled);
  // A cancel_signal works too.
  sigs.async_wait([&got](result<int> s) noexcept { *got = error_of(s); }, stop);
  stop.emit();
  EXPECT_TRUE(r.run());
  EXPECT_EQ(*got, error::operation_canceled);
}

TEST_F(IoSignalsTest, StopTheReactorOnASignal) {
  // The usual use: run until SIGTERM, with other work keeping run() busy.
  io::signal_set<reactor> sigs(r);
  ASSERT_TRUE(sigs.add(SIGTERM));
  reactor::work_guard keep_running(r);
  sigs.async_wait([this](result<int> s) noexcept {
    if (s) {
      r.stop();
    }
  });
  std::thread killer([] {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    (void)::kill(::getpid(), SIGTERM); // to the process: any thread may take it
  });
  EXPECT_TRUE(r.run());
  killer.join();
  EXPECT_TRUE(r.stopped());
}

TEST_F(IoSignalsTest, WorksOnOtherPlatformsToo) {
  io::basic_reactor<io::poll_platform> pr;
  ASSERT_TRUE(pr.open());
  const test_cell<int> got{0};
  io::signal_set<io::basic_reactor<io::poll_platform>> sigs(pr);
  ASSERT_TRUE(sigs.add(SIGUSR1));
  sigs.async_wait([&got](result<int> s) noexcept { *got = s.value_or(-1); });
  ASSERT_EQ(::raise(SIGUSR1), 0);
  EXPECT_TRUE(pr.run());
  EXPECT_EQ(*got, SIGUSR1);
}

TEST(IoSignalsThreads, SignalsFromAnotherThreadOnAPool) {
  using mt = io::basic_reactor<RELOCO_IO_PLATFORM, io::multi_threaded>;
  mt r;
  ASSERT_TRUE(r.open());
  const test_chain_cell<io::signal_set<mt>> sigs(r);
  ASSERT_TRUE(sigs->add(SIGUSR1));
  constexpr int rounds = 50;
  std::atomic<int> got{0};
  struct waiter {
    const test_chain_cell<io::signal_set<mt>> &sigs;
    std::atomic<int> &got;
    void next() const noexcept {
      sigs->async_wait([this](result<int> s) noexcept {
        if (s && got.fetch_add(1) + 1 < rounds) {
          next();
        }
      });
    }
  } w{sigs, got};
  w.next();
  auto pool_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> pool; // a dropped handle joins: keep them to run together
    for (int i = 0; i < 3; ++i) {
      {
        auto h = s.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
        ASSERT_TRUE(h.has_value());
        pool.push_back(std::move(*h));
      }
    }
    // One signal at a time: the kernel merges a standard signal sent again while still pending.
    for (int i = 0; i < rounds; ++i) {
      const int before = got.load();
      (void)::kill(::getpid(), SIGUSR1);
      while (got.load() == before) {
        std::this_thread::yield();
      }
    }
  });
  ASSERT_TRUE(pool_scope.has_value());
  EXPECT_EQ(got.load(), rounds);
}

#endif // RELOCO_IO_HAS_POSIX && RELOCO_IO_PLATFORM
