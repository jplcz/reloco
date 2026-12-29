// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/io/epoll_platform.hpp>
#include <reloco/io/kqueue_platform.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/poll_platform.hpp>
#include <reloco/io/select_platform.hpp>
#include <reloco/io/uring_platform.hpp>
#include <reloco/scope.hpp>

#if RELOCO_IO_HAS_POSIX

#include <atomic>
#include <cstddef>
#include <memory>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

using reloco::duration;
using reloco::io::io_events;
using reloco::io::trigger;

const io_events readable = io_events::readable();
const io_events writable = io_events::writable();

std::size_t ran(reloco::result<std::size_t> r) {
  EXPECT_TRUE(r.has_value()) << (r.has_value() ? 0 : static_cast<int>(r.error()));
  return r.has_value() ? r.value() : 0U;
}

/** A non-blocking pipe that closes itself. */
struct test_pipe {
  int rd{-1};
  int wr{-1};
  test_pipe() {
    RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
      int fds[2] = {-1, -1}; // NOLINT
      // pipe writes exactly two ints, the size of fds
      EXPECT_EQ(::pipe(fds), 0);
      rd = fds[0];
      wr = fds[1];

      (void)::fcntl(rd, F_SETFL, ::fcntl(rd, F_GETFL) | O_NONBLOCK);
      (void)::fcntl(wr, F_SETFL, ::fcntl(wr, F_GETFL) | O_NONBLOCK);
    }
  }
  ~test_pipe() {
    close_read();
    close_write();
  }
  test_pipe(const test_pipe &) = delete;
  test_pipe &operator=(const test_pipe &) = delete;
  void put(char c = 'x') const {
    RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
      EXPECT_EQ(::write(wr, &c, 1), 1);
    }
  }
  /** Reads everything; returns how many bytes. */
  std::size_t drain() const {
    RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
      std::size_t n = 0;
      char c = 0;
      while (::read(rd, &c, 1) == 1) {
        ++n;
      }
      return n;
    }
  }
  void close_read() {
    if (rd >= 0) {
      ::close(rd);
      rd = -1;
    }
  }
  void close_write() {
    if (wr >= 0) {
      ::close(wr);
      wr = -1;
    }
  }
};

template <typename Platform> class IoPlatformTest : public ::testing::Test {
protected:
  using reactor = reloco::io::basic_reactor<Platform>;
  void SetUp() override {
    const bool ok = reactor_.open().has_value();
#if RELOCO_IO_HAS_URING
    // Containers often forbid io_uring; the other platforms must open.
    if (!ok && std::is_same_v<Platform, reloco::io::uring_platform>) {
      GTEST_SKIP() << "io_uring is not available here";
    }
#endif
    ASSERT_TRUE(ok);
  }
  static constexpr bool has_edge = !std::is_same_v<Platform, reloco::io::poll_platform>
#if RELOCO_IO_HAS_SELECT
                                   && !std::is_same_v<Platform, reloco::io::select_platform>
#endif
      ;
  reactor reactor_;
};

using platforms = ::testing::Types<
#if RELOCO_IO_HAS_URING
    reloco::io::uring_platform,
#endif
#if RELOCO_IO_HAS_EPOLL
    reloco::io::epoll_platform,
#endif
#if RELOCO_IO_HAS_KQUEUE
    reloco::io::kqueue_platform,
#endif
#if RELOCO_IO_HAS_SELECT
    reloco::io::select_platform,
#endif
    reloco::io::poll_platform>;

class platform_names {
public:
  template <typename T> static std::string GetName(int) {
#if RELOCO_IO_HAS_URING
    if (std::is_same_v<T, reloco::io::uring_platform>) {
      return "uring";
    }
#endif
#if RELOCO_IO_HAS_EPOLL
    if (std::is_same_v<T, reloco::io::epoll_platform>) {
      return "epoll";
    }
#endif
#if RELOCO_IO_HAS_KQUEUE
    if (std::is_same_v<T, reloco::io::kqueue_platform>) {
      return "kqueue";
    }
#endif
#if RELOCO_IO_HAS_SELECT
    if (std::is_same_v<T, reloco::io::select_platform>) {
      return "select";
    }
#endif
    return "poll";
  }
};

} // namespace

TYPED_TEST_SUITE(IoPlatformTest, platforms, platform_names);

TYPED_TEST(IoPlatformTest, ReadableLevelTriggered) {
  auto &r = this->reactor_;
  test_pipe p;
  const test_cell<int> runs{0};
  const test_cell<io_events> seen{};
  typename TestFixture::reactor::watch w;
  w.on_ready([&runs, &seen](io_events ev) noexcept {
    ++*runs;
    *seen = ev;
  });
  ASSERT_TRUE(w.arm(r, p.rd, readable));
  EXPECT_EQ(ran(r.poll()), 0U);
  p.put();
  EXPECT_EQ(ran(r.poll()), 1U);
  EXPECT_TRUE(seen->is_readable());
  EXPECT_EQ(ran(r.poll()), 1U); // not read yet: reported again, once per pass
  EXPECT_EQ(p.drain(), 1U);
  EXPECT_EQ(ran(r.poll()), 0U);
  EXPECT_EQ(*runs, 2);
  EXPECT_TRUE(w.cancel());
}

TYPED_TEST(IoPlatformTest, ReadinessArrivesWhilePolling) {
  // A poller keeps the loop from sleeping; the platform still collects readiness (in wait, for epoll and kqueue)
  // once every round.
  using reactor_type = typename TestFixture::reactor;
  auto &r = this->reactor_;
  test_pipe p;
  struct state {
    const test_pipe &p;
    bool got = false;
    int rounds = 0;
  };
  const test_cell<state> st{p};
  typename reactor_type::watch w;
  w.on_ready([&st](io_events) noexcept {
    st->got = true;
    (void)st->p.drain();
  });
  ASSERT_TRUE(w.arm(r, p.rd, readable));
  typename reactor_type::poller poller;
  poller.on_poll([&st, &w](const typename reactor_type::poller &self) noexcept {
    if (++st->rounds == 3) {
      st->p.put();
    }
    if (st->got || st->rounds > 1000) {
      (void)self.stop();
      (void)w.cancel();
    }
  });
  poller.start(r);
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(st->got);
  EXPECT_LT(st->rounds, 10);
}

TYPED_TEST(IoPlatformTest, WritableAndInterestChange) {
  auto &r = this->reactor_;
  test_pipe p;
  const test_cell<io_events> seen{};
  typename TestFixture::reactor::watch w;
  w.on_ready([&seen](io_events ev) noexcept { *seen = ev; });
  ASSERT_TRUE(w.arm(r, p.wr, writable));
  EXPECT_EQ(ran(r.poll()), 1U);
  EXPECT_TRUE(seen->is_writable());
  ASSERT_TRUE(w.rearm(io_events::none())); // ask for nothing: quiet
  EXPECT_EQ(ran(r.poll()), 0U);
  (void)w.cancel();
}

TYPED_TEST(IoPlatformTest, HangupWhenWriterCloses) {
  auto &r = this->reactor_;
  test_pipe p;
  const test_cell<io_events> seen{};
  typename TestFixture::reactor::watch w;
  w.on_ready([&seen](io_events ev) noexcept { *seen = ev; });
  ASSERT_TRUE(w.arm(r, p.rd, readable));
  p.close_write();
  EXPECT_EQ(ran(r.poll()), 1U);
  // select only says "readable" (the read returns 0); the others also say hangup.
  EXPECT_TRUE(seen->is_readable() || seen->is_hangup());
  (void)w.cancel();
}

TYPED_TEST(IoPlatformTest, OneshotUntilRearmed) {
  auto &r = this->reactor_;
  test_pipe p;
  const test_cell<int> runs{0};
  typename TestFixture::reactor::watch w;
  w.on_ready([&runs](io_events) noexcept { ++*runs; });
  ASSERT_TRUE(w.arm(r, p.rd, readable, trigger::oneshot));
  p.put();
  EXPECT_EQ(ran(r.poll()), 1U);
  EXPECT_EQ(ran(r.poll()), 0U); // still readable, but disarmed
  EXPECT_EQ(r.outstanding_work(), 0U);
  ASSERT_TRUE(w.rearm(readable));
  EXPECT_EQ(ran(r.poll()), 1U); // still readable: reported after rearm
  EXPECT_EQ(*runs, 2);
  (void)w.cancel();
}

TYPED_TEST(IoPlatformTest, EdgeTriggered) {
  auto &r = this->reactor_;
  test_pipe p;
  const test_cell<int> runs{0};
  typename TestFixture::reactor::watch w;
  w.on_ready([&runs](io_events) noexcept { ++*runs; });
  if constexpr (!TestFixture::has_edge) {
    EXPECT_EQ(w.arm(r, p.rd, readable, trigger::edge).error(), reloco::error::unsupported_operation);
    EXPECT_FALSE(w.attached());
  } else {
    ASSERT_TRUE(w.arm(r, p.rd, readable, trigger::edge));
    p.put();
    EXPECT_EQ(ran(r.poll()), 1U);
    EXPECT_EQ(ran(r.poll()), 0U); // still readable, no new edge
    p.put();
    EXPECT_EQ(ran(r.poll()), 1U);
    EXPECT_EQ(*runs, 2);
    (void)w.cancel();
  }
}

TYPED_TEST(IoPlatformTest, CancelledWatchIsNotReported) {
  auto &r = this->reactor_;
  test_pipe a, b;
  const test_cell<int> runs_a{0};
  const test_cell<int> runs_b{0};
  typename TestFixture::reactor::watch wa, wb;
  wa.on_ready([&runs_a](io_events) noexcept { ++*runs_a; });
  // b's callback cancels a, whose readiness was collected in the same wait.
  wb.on_ready([&runs_b, &wa](io_events) noexcept {
    ++*runs_b;
    (void)wa.cancel();
  });
  ASSERT_TRUE(wb.arm(r, b.rd, readable));
  ASSERT_TRUE(wa.arm(r, a.rd, readable));
  b.put();
  a.put();
  (void)r.poll();
  EXPECT_EQ(*runs_b, 1);
  // Order within one wait is the kernel's: a may have run first. Either way, never after its cancel.
  EXPECT_LE(*runs_a, 1);
  const int before = *runs_a;
  EXPECT_EQ(ran(r.poll()), 1U); // only b, still readable
  EXPECT_EQ(*runs_a, before);
  (void)wb.cancel();
}

TYPED_TEST(IoPlatformTest, TimersUseTheRealClock) {
  auto &r = this->reactor_;
  const test_cell<int> runs{0};
  typename TestFixture::reactor::timer t;
  t.on_expiry([&runs]() noexcept { ++*runs; });
  const auto start = reloco::instant::now();
  t.start_after(r, duration::from_millis(20));
  EXPECT_EQ(ran(r.run()), 1U);
  EXPECT_GE(reloco::instant::now() - start, duration::from_millis(20));
  EXPECT_EQ(*runs, 1);
  // run_for returns at its deadline with nothing to do but a guard.
  typename TestFixture::reactor::work_guard guard(r);
  const auto before = reloco::instant::now();
  EXPECT_EQ(ran(r.run_for(duration::from_millis(15))), 0U);
  EXPECT_GE(reloco::instant::now() - before, duration::from_millis(15));
}

TYPED_TEST(IoPlatformTest, RunForEndsAlsoIfThereIsAlwaysMoreToDo) {
  using reactor = typename TestFixture::reactor;
  auto &r = this->reactor_;
  const test_cell<int> posted(0);
  const test_cell<int> expired(0);
  const test_cell<typename reactor::completion> again(r);
  const test_cell<typename reactor::timer> timer{};
  again->on_run([&]() noexcept {
    ++*posted;
    (void)again->post();
  });
  timer->on_expiry([&]() noexcept {
    ++*expired;
    timer->start_after(r, duration{});
  });
  ASSERT_TRUE(again->post());
  timer->start_after(r, duration{});
  const auto before = r.now();
  ASSERT_TRUE(r.run_for(duration::from_millis(5)));
  EXPECT_GE(r.now(), before + duration::from_millis(5));
  EXPECT_GT(*posted, 1);
  EXPECT_GT(*expired, 1);
  // What is ready runs even if there is no time left.
  *posted = 0;
  *expired = 0;
  ASSERT_TRUE(r.run_for(duration{}));
  EXPECT_GE(*posted, 1);
  EXPECT_LE(*posted, 3);
  EXPECT_GE(*expired, 1);
  (void)again->cancel();
  (void)timer->cancel();
  ASSERT_TRUE(r.run());
}

TYPED_TEST(IoPlatformTest, PostFromAnotherThreadWakesRun) {
  auto &r = this->reactor_;
  constexpr int rounds = 2000;
  std::atomic<int> runs{0};
  typename TestFixture::reactor::completion c(r);
  c.on_run([&runs]() noexcept { runs.fetch_add(1, std::memory_order_release); });
  const test_cell<bool> timed_out{false};
  typename TestFixture::reactor::timer stop_timer; // stops the test from hanging if a wakeup is lost
  stop_timer.on_expiry([&timed_out, &r]() noexcept {
    *timed_out = true;
    r.stop();
  });
  stop_timer.start_after(r, duration::from_secs(20));
  // Other threads only post: the reactor is single-threaded, and its completions' posters are its Sync part.
  typename TestFixture::reactor::completion stop_c(r);
  stop_c.on_run([&r]() noexcept { r.stop(); });
  const auto post_run = c.poster();
  const auto post_stop = stop_c.poster();
  auto poster_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto poster = s.spawn([&post_run, &post_stop, &runs]() noexcept {
      for (int i = 0; i < rounds; ++i) {
        // One post at a time, each only after the previous one ran: the reactor is usually asleep in the kernel.
        while (!post_run.post()) {
          std::this_thread::yield();
        }
        while (runs.load(std::memory_order_acquire) <= i) {
          std::this_thread::yield();
        }
      }
      (void)post_stop.post();
    });
    ASSERT_TRUE(poster.has_value());
    (void)r.run();
  });
  ASSERT_TRUE(poster_scope.has_value());
  EXPECT_FALSE(*timed_out);
  EXPECT_EQ(runs.load(), rounds);
  (void)stop_timer.cancel();
}

TYPED_TEST(IoPlatformTest, StopFromAnotherThread) {
  auto &r = this->reactor_;
  typename TestFixture::reactor::work_guard guard(r);
  const auto stop = r.stopper(); // the part of the reactor another thread may use
  auto stopper_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto stopper = s.spawn([&stop]() noexcept {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      stop.stop();
    });
    ASSERT_TRUE(stopper.has_value());
    EXPECT_EQ(ran(r.run()), 0U); // blocks until stopped
  });
  ASSERT_TRUE(stopper_scope.has_value());
  EXPECT_TRUE(r.stopped());
}

TYPED_TEST(IoPlatformTest, Errors) {
  auto &r = this->reactor_;
  typename TestFixture::reactor::watch w;
  w.on_ready([](io_events) noexcept {});
  EXPECT_EQ(w.arm(r, -1, readable).error(), reloco::error::bad_file_descriptor);
  EXPECT_FALSE(w.attached());
  EXPECT_EQ(r.outstanding_work(), 0U);
}

#if RELOCO_IO_HAS_EPOLL
TEST(IoEpollPlatform, OneWatchPerDescriptor) {
  reloco::io::basic_reactor<reloco::io::epoll_platform> r;
  ASSERT_TRUE(r.open());
  test_pipe p;
  decltype(r)::watch a, b;
  a.on_ready([](io_events) noexcept {});
  b.on_ready([](io_events) noexcept {});
  ASSERT_TRUE(a.arm(r, p.rd, readable));
  EXPECT_EQ(b.arm(r, p.rd, readable).error(), reloco::error::already_exists);
  EXPECT_FALSE(b.attached());
  // The failed arm left a alone.
  p.put();
  EXPECT_EQ(ran(r.poll()), 1U);
  (void)a.cancel();
}
#endif

#if RELOCO_IO_HAS_POSIX
// A read and a write that wait for one descriptor at the same time.
TYPED_TEST(IoPlatformTest, BothDirections) {
  RELOCO_UNSAFE("test code: descriptors and buffers are live and sized for the calls") {
    auto &r = this->reactor_;
    reloco::array<int, 2> ends{};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, ends.data()), 0);
    const int here = ends[0];
    const int there = ends[1];
    for (const int fd : {here, there}) {
      ASSERT_EQ(::fcntl(fd, F_SETFL, O_NONBLOCK), 0);
    }
    std::vector<char> bytes(1U << 16U, 'x');
    while (::write(here, bytes.data(), bytes.size()) > 0) {
    }
    {
      const test_cell<int> reads{0};
      const test_cell<int> writes{0};
      typename TestFixture::reactor::watch in, out;
      in.on_ready([&reads](io_events) noexcept { ++*reads; });
      out.on_ready([&writes](io_events) noexcept { ++*writes; });
      ASSERT_TRUE(in.arm(r, here, readable, trigger::oneshot));
      ASSERT_TRUE(out.arm(r, here, writable, trigger::oneshot));
      ASSERT_TRUE(r.poll());
      EXPECT_EQ(*reads + *writes, 0);
      ASSERT_EQ(::write(there, "x", 1), 1);
      ASSERT_TRUE(r.run_one());
      EXPECT_EQ(*reads, 1);
      EXPECT_EQ(*writes, 0);
      while (::read(there, bytes.data(), bytes.size()) > 0) {
      }
      ASSERT_TRUE(r.run_one());
      EXPECT_EQ(*writes, 1);
      // The other way around, by rearming.
      (void)out.cancel();
      ASSERT_TRUE(in.rearm(writable, trigger::oneshot));
      ASSERT_TRUE(r.run_one());
      EXPECT_EQ(*reads, 2);
    }
    (void)::close(here);
    (void)::close(there);
  }
}

// A oneshot watch that has fired may stay while its descriptor is closed and the number is used again.
TYPED_TEST(IoPlatformTest, ReusedDescriptor) {
  RELOCO_UNSAFE("test code: descriptors and buffers are live and sized for the calls") {
    auto &r = this->reactor_;
    const test_cell<int> runs{0};
    auto old = std::make_unique<typename TestFixture::reactor::watch>();
    auto again = std::make_unique<typename TestFixture::reactor::watch>();
    typename TestFixture::reactor::watch fresh;
    for (auto *w : {old.get(), again.get(), &fresh}) {
      w->on_ready([&runs](io_events) noexcept { ++*runs; });
    }
    int number = -1;
    {
      test_pipe p;
      number = p.rd;
      p.put();
      ASSERT_TRUE(old->arm(r, p.rd, readable, trigger::oneshot));
      ASSERT_TRUE(r.run_one());
    }
    {
      test_pipe p;
      ASSERT_EQ(p.rd, number);
      ASSERT_TRUE(again->arm(r, p.rd, readable, trigger::oneshot));
      p.put();
      ASSERT_TRUE(r.run_one());
    }
    test_pipe p;
    ASSERT_EQ(p.rd, number);
    ASSERT_TRUE(again->rearm(readable, trigger::oneshot)); // means the new pipe
    p.put();
    ASSERT_TRUE(r.run_one());
    EXPECT_EQ(*runs, 3);
    (void)again->cancel();
    ASSERT_TRUE(fresh.arm(r, p.rd, readable, trigger::level));
    old.reset(); // takes away nothing of fresh
    again.reset();
    EXPECT_EQ(ran(r.poll()), 1U);
    (void)fresh.cancel();
  }
}
#endif

TEST(IoPollPlatform, CapacityAndSharedDescriptors) {
  const test_cell<int> runs{0};
  reloco::io::basic_reactor<reloco::io::basic_poll_platform<2>> r;
  ASSERT_TRUE(r.open());
  test_pipe p;
  decltype(r)::watch a, b, c;
  a.on_ready([&runs](io_events) noexcept { ++*runs; });
  b.on_ready([&runs](io_events) noexcept { ++*runs; });
  c.on_ready([&runs](io_events) noexcept { ++*runs; });
  ASSERT_TRUE(a.arm(r, p.rd, readable));
  ASSERT_TRUE(b.arm(r, p.rd, readable)); // the same descriptor twice is fine here
  EXPECT_EQ(c.arm(r, p.rd, readable).error(), reloco::error::capacity_exceeded);
  p.put();
  EXPECT_EQ(ran(r.poll()), 2U);
  // Removing the first moves the second into its slot.
  (void)a.cancel();
  EXPECT_EQ(ran(r.poll()), 1U);
  ASSERT_TRUE(c.arm(r, p.rd, readable));
  EXPECT_EQ(ran(r.poll()), 2U);
  EXPECT_EQ(*runs, 5);
  (void)b.cancel();
  (void)c.cancel();
}

#if RELOCO_IO_HAS_SELECT
TEST(IoSelectPlatform, DescriptorsAboveSetSize) {
  reloco::io::basic_reactor<reloco::io::select_platform> r;
  ASSERT_TRUE(r.open());
  decltype(r)::watch w;
  w.on_ready([](io_events) noexcept {});
  EXPECT_EQ(w.arm(r, FD_SETSIZE, readable).error(), reloco::error::invalid_argument);
}
#endif

#if RELOCO_IO_HAS_DEFAULT_PLATFORM
TEST(IoDefaultPlatform, ReactorAlias) {
  reloco::io::reactor r;
  ASSERT_TRUE(r.open());
  // Declared before the object whose callback captures it: the callback must not outlive it.
  const test_cell<int> runs{0};
  reloco::io::reactor::completion c(r);
  c.on_run([&runs]() noexcept { ++*runs; });
  c.post();
  EXPECT_EQ(ran(r.run()), 1U);
  EXPECT_EQ(*runs, 1);
}
#endif

#endif // RELOCO_IO_HAS_POSIX
