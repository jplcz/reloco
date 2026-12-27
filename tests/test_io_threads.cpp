// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include "reloco/lifetime.hpp"
#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/io/epoll_platform.hpp>
#include <reloco/io/kqueue_platform.hpp>
#include <reloco/io/poll_platform.hpp>
#include <reloco/io/select_platform.hpp>
#include <reloco/io/uring_platform.hpp>
#include <reloco/scope.hpp>
#include <reloco/shared_ptr.hpp>

#if RELOCO_IO_HAS_POSIX

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

namespace {

using reloco::duration;
using reloco::io::io_events;
using reloco::io::multi_threaded;
using reloco::io::trigger;

constexpr int thread_count = 4;

/** Flags overlapping callbacks: enter() returns false if someone else is inside. */
struct overlap_detector {
  std::atomic<int> inside{0};
  std::atomic<int> overlaps{0};
  void enter() {
    if (inside.fetch_add(1) != 0) {
      overlaps.fetch_add(1);
    }
  }
  void leave() { inside.fetch_sub(1); }
};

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
    ::close(rd);
    ::close(wr);
  }
  test_pipe(const test_pipe &) = delete;
  test_pipe &operator=(const test_pipe &) = delete;
  void put() const {
    RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
      const char c = 'x';
      EXPECT_EQ(::write(wr, &c, 1), 1);
    }
  }
};

template <typename Platform> class IoThreadsTest : public ::testing::Test {
protected:
  using reactor = reloco::io::basic_reactor<Platform, multi_threaded>;

  void SetUp() override {
#if RELOCO_IO_HAS_URING
    // Containers often forbid io_uring; the other platforms must open.
    if (!opened_ && std::is_same_v<Platform, reloco::io::uring_platform>) {
      GTEST_SKIP() << "io_uring is not available here";
    }
#endif
    ASSERT_TRUE(opened_);
  }
  void TearDown() override { stop_threads(); }

  /** Starts `thread_count` threads in run(), kept alive by a work guard until stop_threads(). */
  void start_threads() {
    const reloco::shared_ptr<reactor> shared = shared_;
    guard.emplace(r);
    for (int i = 0; i < thread_count; ++i) {
      // Each thread shares ownership of the reactor (Rust's Arc): it borrows nothing from the fixture.
      threads.emplace_back([shared]() noexcept {
        auto n = deref(shared).run();
        EXPECT_TRUE(n.has_value());
      });
    }
  }
  void stop_threads() {
    if (threads.empty()) {
      return;
    }
    r.stop();
    for (auto &t : threads) {
      t.join();
    }
    threads.clear();
    guard.reset();
    r.restart();
  }

  /** Waits up to 10 s for `pred`. */
  template <typename Pred> static bool eventually(Pred pred) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!pred()) {
      if (std::chrono::steady_clock::now() > until) {
        return false;
      }
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
  }

  static reloco::shared_ptr<reactor> make_reactor() {
    auto made = reloco::try_allocate_shared<reactor>(reloco::default_allocator());
    RELOCO_ASSERT(made.has_value(), "io threads test: out of memory");
    return std::move(*made);
  }
  static const reactor &deref(const reloco::shared_ptr<reactor> &p RELOCO_LIFETIMEBOUND) noexcept { return *p; }

  // Opened before it is shared: open() needs the reactor alone.
  static bool open(reloco::shared_ptr<reactor> &p) noexcept {
    auto alone = p.try_get_mut();
    return alone && alone.value().open().has_value();
  }

  reloco::shared_ptr<reactor> shared_ = make_reactor();
  bool opened_ = open(shared_);
  const reactor &r = deref(shared_);
  std::optional<typename reactor::work_guard> guard;
  std::vector<std::thread> threads;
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

TYPED_TEST_SUITE(IoThreadsTest, platforms, platform_names);

TYPED_TEST(IoThreadsTest, PostsFromManyThreadsAllRunOnce) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up; values are checked present before they are "
                "dereferenced") {
    using reactor_type = typename TestFixture::reactor;
    this->start_threads();
    constexpr int completions = 16;
    constexpr int rounds = 500;
    std::atomic<int> runs{0};
    std::vector<std::unique_ptr<typename reactor_type::completion>> cs;
    for (int i = 0; i < completions; ++i) {
      cs.push_back(std::make_unique<typename reactor_type::completion>(this->r));
      cs.back()->on_run([&runs]() noexcept { runs.fetch_add(1); });
    }
    std::atomic<int> posted{0};
    auto posters_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
      std::vector<reloco::scoped_join_handle<void>> posters; // a dropped handle joins: keep them to run together
      for (int p = 0; p < 4; ++p) {
        {
          auto h = s.spawn([&cs, &posted, p]() noexcept {
            for (int k = 0; k < rounds; ++k) {
              for (int i = p; i < completions; i += 4) {

                if (cs[static_cast<std::size_t>(i)]->post()) {
                  posted.fetch_add(1);
                }
              }
            }
          });
          ASSERT_TRUE(h.has_value());
          posters.push_back(std::move(*h));
        }
      }
    });
    ASSERT_TRUE(posters_scope.has_value());
    // Coalescing: each successful post runs exactly once.
    EXPECT_TRUE(this->eventually([&runs, &posted] { return runs.load() == posted.load(); }));
    EXPECT_EQ(runs.load(), posted.load());
    this->stop_threads();
  }
}

TYPED_TEST(IoThreadsTest, OneObjectNeverRunsConcurrently) {
  using reactor_type = typename TestFixture::reactor;
  this->start_threads();
  const test_cell<overlap_detector> d{};
  std::atomic<int> runs{0};
  typename reactor_type::completion c(this->r);
  c.on_run([&d, &runs]() noexcept {
    d->enter();
    std::this_thread::yield();
    d->leave();
    runs.fetch_add(1);
  });
  auto posters_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> posters; // a dropped handle joins: keep them to run together
    for (int p = 0; p < 4; ++p) {
      {
        auto h = s.spawn([&c]() noexcept {
          for (int k = 0; k < 2000; ++k) {
            (void)c.post(); // also while it runs: queued again behind itself
          }
        });
        ASSERT_TRUE(h.has_value());
        posters.push_back(std::move(*h));
      }
    }
  });
  ASSERT_TRUE(posters_scope.has_value());
  // A level-triggered watch on a readable pipe is reported over and over, by whichever thread is free.
  test_pipe p;
  p.put();
  const test_cell<overlap_detector> wd{};
  std::atomic<int> watch_runs{0};
  typename reactor_type::watch w;
  w.on_ready([&wd, &watch_runs](io_events) noexcept {
    wd->enter();
    std::this_thread::yield();
    wd->leave();
    watch_runs.fetch_add(1);
  });
  ASSERT_TRUE(w.arm(this->r, p.rd, io_events::readable()));
  EXPECT_TRUE(this->eventually([&watch_runs] { return watch_runs.load() > 200; }));
  (void)w.cancel();
  this->stop_threads();
  EXPECT_GT(runs.load(), 0);
  EXPECT_EQ(d->overlaps.load(), 0);
  EXPECT_EQ(wd->overlaps.load(), 0);
}

TYPED_TEST(IoThreadsTest, StrandSerializesItsObjects) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up; values are checked present before they are "
                "dereferenced") {
    using reactor_type = typename TestFixture::reactor;
    this->start_threads();
    typename reactor_type::strand s(this->r);
    const test_cell<overlap_detector> d{};
    std::atomic<int> runs{0};
    constexpr int n = 8;
    std::vector<std::unique_ptr<typename reactor_type::completion>> cs;
    for (int i = 0; i < n; ++i) {
      cs.push_back(std::make_unique<typename reactor_type::completion>(this->r, s));
      cs.back()->on_run([&d, &runs]() noexcept {
        d->enter();
        std::this_thread::yield();
        d->leave();
        runs.fetch_add(1);
      });
    }
    // A timer on the strand too.
    std::atomic<int> ticks{0};
    typename reactor_type::timer t;
    t.set_strand(s);
    t.on_expiry([&d, &ticks]() noexcept {
      d->enter();
      d->leave();
      ticks.fetch_add(1);
    });
    t.start_periodic(this->r, duration::from_micros(200));
    std::atomic<int> posted{0};
    auto posters_scope = reloco::scope([&](reloco::thread_scope &scope) noexcept {
      std::vector<reloco::scoped_join_handle<void>> posters; // a dropped handle joins: keep them to run together
      for (int p = 0; p < 4; ++p) {
        {
          auto h = scope.spawn([&cs, &posted]() noexcept {
            for (int k = 0; k < 1000; ++k) {
              for (auto &c : cs) {
                if (c->post()) {
                  posted.fetch_add(1);
                }
              }
            }
          });
          ASSERT_TRUE(h.has_value());
          posters.push_back(std::move(*h));
        }
      }
    });
    ASSERT_TRUE(posters_scope.has_value());
    EXPECT_TRUE(this->eventually([&runs, &posted] { return runs.load() == posted.load(); }));
    (void)t.cancel();
    this->stop_threads();
    EXPECT_GE(runs.load(), n);
    EXPECT_EQ(runs.load(), posted.load());
    EXPECT_EQ(d->overlaps.load(), 0);
  }
}

TYPED_TEST(IoThreadsTest, DestroyWaitsForACallbackRunningElsewhere) {
  RELOCO_UNSAFE("test code: values are checked present before they are dereferenced") {
    using reactor_type = typename TestFixture::reactor;
    this->start_threads();
    std::atomic<bool> started{false};
    std::atomic<bool> finished{false};
    auto c = std::make_unique<typename reactor_type::completion>(this->r);
    c->on_run([&started, &finished]() noexcept {
      started.store(true);
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      finished.store(true);
    });
    c->post();
    ASSERT_TRUE(this->eventually([&started] { return started.load(); }));
    c.reset(); // blocks until the callback returned
    EXPECT_TRUE(finished.load());
    this->stop_threads();
  }
}

TYPED_TEST(IoThreadsTest, CallbacksMayDestroyTheirOwnObject) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    using reactor_type = typename TestFixture::reactor;
    this->start_threads();
    constexpr int n = 200;
    std::atomic<int> destroyed{0};
    std::vector<typename reactor_type::completion *> cs;
    for (int i = 0; i < n; ++i) {
      auto *c = new typename reactor_type::completion(this->r); // NOLINT: deleted by its own callback
      c->on_run([&destroyed](const typename reactor_type::completion &self) noexcept {
        auto &count = destroyed; // the captures live in self: copy what is needed before deleting it
        delete &self;            // NOLINT: the test made it with new, and nothing touches it afterwards
        count.fetch_add(1);
      });
      cs.push_back(c);
    }
    for (auto *c : cs) {
      c->post();
    }
    EXPECT_TRUE(this->eventually([&destroyed] { return destroyed.load() == n; }));
    this->stop_threads();
  }
}

TYPED_TEST(IoThreadsTest, CancelAndDestroyWatchesWhileThreadsWait) {
  RELOCO_UNSAFE("test code: values are checked present before they are dereferenced") {
    using reactor_type = typename TestFixture::reactor;
    this->start_threads();
    test_pipe p;
    p.put(); // always readable: every armed watch is reported in every wait
    std::atomic<int> runs{0};
    for (int i = 0; i < 300; ++i) {
      auto w = std::make_unique<typename reactor_type::watch>();
      w->on_ready([&runs](io_events) noexcept { runs.fetch_add(1); });
      // A fresh watch every time: epoll and kqueue take one watch per descriptor, and the previous one is gone.
      ASSERT_TRUE(w->arm(this->r, p.rd, io_events::readable()));
      if (i % 3 == 0) {
        std::this_thread::yield();
      }
      w.reset(); // cancel + wait for a running callback; a wait in progress must not deliver to it afterwards
    }
    this->stop_threads();
    SUCCEED() << runs.load() << " callbacks";
  }
}

TYPED_TEST(IoThreadsTest, WatchArmedFromAnotherThreadIsSeen) {
  using reactor_type = typename TestFixture::reactor;
  this->start_threads(); // the threads are already asleep in the platform's wait
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  test_pipe p;
  std::atomic<int> runs{0};
  typename reactor_type::watch w;
  w.on_ready([&runs](io_events) noexcept { runs.fetch_add(1); });
  ASSERT_TRUE(w.arm(this->r, p.rd, io_events::readable(), trigger::oneshot));
  p.put();
  EXPECT_TRUE(this->eventually([&runs] { return runs.load() == 1; }));
  (void)w.cancel();
  this->stop_threads();
}

TYPED_TEST(IoThreadsTest, TimerStartedFromAnotherThreadWakesTheWaiter) {
  using reactor_type = typename TestFixture::reactor;
  this->start_threads();
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  std::atomic<bool> fired{false};
  typename reactor_type::timer t;
  t.on_expiry([&fired]() noexcept { fired.store(true); });
  const auto start = std::chrono::steady_clock::now();
  t.start_after(this->r, duration::from_millis(20));
  EXPECT_TRUE(this->eventually([&fired] { return fired.load(); }));
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(2));
  this->stop_threads();
}

TYPED_TEST(IoThreadsTest, AllThreadsReturnWhenOutOfWork) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up; values are checked present before they are "
                "dereferenced") {
    using reactor_type = typename TestFixture::reactor;
    std::atomic<int> runs{0};
    std::vector<std::unique_ptr<typename reactor_type::completion>> cs;
    for (int i = 0; i < 32; ++i) {
      cs.push_back(std::make_unique<typename reactor_type::completion>(this->r));
      cs.back()->on_run([&runs]() noexcept {
        std::this_thread::sleep_for(std::chrono::microseconds(100));
        runs.fetch_add(1);
      });
      cs.back()->post();
    }
    std::atomic<std::size_t> total{0};
    auto ts_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
      std::vector<reloco::scoped_join_handle<void>> ts; // a dropped handle joins: keep them to run together
      for (int i = 0; i < thread_count; ++i) {
        {
          auto h = s.spawn([&r = this->r, &total]() noexcept {
            auto n = r.run(); // no guard: returns once everything ran
            ASSERT_TRUE(n.has_value());
            total.fetch_add(*n);
          });
          ASSERT_TRUE(h.has_value());
          ts.push_back(std::move(*h));
        }
      }
    });
    ASSERT_TRUE(ts_scope.has_value());
    EXPECT_EQ(runs.load(), 32);
    EXPECT_EQ(total.load(), 32U);
  }
}

TYPED_TEST(IoThreadsTest, StopWakesEveryThread) {
  this->start_threads();
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  this->stop_threads(); // joins: hangs if a thread missed the stop
  SUCCEED();
}

#endif // RELOCO_IO_HAS_POSIX

#if RELOCO_IO_HAS_POSIX
TYPED_TEST(IoThreadsTest, CancelSignalFromAnotherThread) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up; values are checked present before they are "
                "dereferenced") {
    using reactor_type = typename TestFixture::reactor;
    this->start_threads();
    constexpr int n = 64;
    typename reactor_type::cancel_signal sig(this->r);
    std::atomic<int> runs{0};
    std::vector<std::unique_ptr<typename reactor_type::cancel_slot>> slots;
    for (int i = 0; i < n; ++i) {
      slots.push_back(std::make_unique<typename reactor_type::cancel_slot>());
      slots.back()->on_cancel([&runs]() noexcept { runs.fetch_add(1); });
      slots.back()->connect(sig);
    }
    with_threads([&sig](scoped_threads &emitter) { emitter.spawn([&sig]() noexcept { EXPECT_TRUE(sig.emit()); }); });
    EXPECT_TRUE(this->eventually([&runs] { return runs.load() == n; }));
    // Destroying slots while others may still be running is safe.
    slots.clear();
    this->stop_threads();
    EXPECT_EQ(runs.load(), n);
  }
}

// A waiter cancelled, asked, or destroyed while another thread sets its event.
TYPED_TEST(IoThreadsTest, EventWaiterCancelledWhileTheEventIsSet) {
  using reactor_type = typename TestFixture::reactor;
  this->start_threads();
  std::atomic<bool> stop{false};
  std::atomic<int> runs{0};
  {
    typename reactor_type::event ev(this->r);
    auto scope = reloco::scope([&](reloco::thread_scope &threads) noexcept {
      auto setter = threads.spawn([&ev, &stop]() noexcept {
        while (!stop.load()) {
          ev.set();
          ev.reset();
        }
      });
      ASSERT_TRUE(setter.has_value());
      for (int i = 0; i < 5000; ++i) {
        typename reactor_type::event_waiter w(this->r);
        w.on_set([&runs]() noexcept { runs.fetch_add(1); });
        w.wait(ev);
        (void)w.waiting();
        if (i % 2 == 0) {
          (void)w.cancel();
          EXPECT_FALSE(w.waiting());
        } // else destroyed while it may be waiting
      }
      stop.store(true);
    });
    ASSERT_TRUE(scope.has_value());
  }
  this->stop_threads();
  EXPECT_LE(runs.load(), 5000);
}

// What owns a strand and the objects on it closes the strand before it destroys them, as their callbacks use each
// other.
TYPED_TEST(IoThreadsTest, ClosedStrandRunsNothingMore) {
  using reactor_type = typename TestFixture::reactor;
  std::atomic<int> after{0};
  std::atomic<int> runs{0};
  this->start_threads();
  for (int i = 0; i < 300; ++i) {
    std::atomic<bool> closed{false};
    const typename reactor_type::strand strand(this->r);
    typename reactor_type::completion a(this->r, strand);
    typename reactor_type::completion b(this->r, strand);
    const auto step = [&closed, &after, &runs](const typename reactor_type::completion &next) noexcept {
      runs.fetch_add(1);
      std::this_thread::yield();
      (void)next.post();
      after.fetch_add(closed.load() ? 1 : 0);
    };
    RELOCO_UNSAFE("the strand is closed before either is destroyed, so neither runs after that") {
      a.on_run([&other = test_pin(b), step]() noexcept { step(other); });
      b.on_run([&other = test_pin(a), step]() noexcept { step(other); });
    }
    (void)a.post();
    const int before = runs.load();
    EXPECT_TRUE(this->eventually([&] { return runs.load() > before + 2; }));
    strand.close();
    closed.store(true);
  }
  this->stop_threads();
  EXPECT_EQ(after.load(), 0);
}

// Arming and cancelling may have to wait for the thread in the platform's wait, without the reactor's lock.
TYPED_TEST(IoThreadsTest, RearmWhileAnotherThreadCancels) {
  using reactor_type = typename TestFixture::reactor;
  this->start_threads();
  const test_pipe p;
  for (int i = 0; i < 1000; ++i) {
    typename reactor_type::watch w;
    w.on_ready([](io_events) noexcept {});
    ASSERT_TRUE(w.arm(this->r, p.rd, reloco::io::interest::readable(), trigger::oneshot));
    auto scope = reloco::scope([&w](reloco::thread_scope &threads) noexcept {
      auto one = threads.spawn([&w]() noexcept { (void)w.cancel(); });
      auto two = threads.spawn([&w]() noexcept { (void)w.cancel(); });
      ASSERT_TRUE(one.has_value() && two.has_value());
      (void)w.rearm(reloco::io::interest::readable()); // works, or finds it cancelled
    });
    ASSERT_TRUE(scope.has_value());
    EXPECT_FALSE(w.attached());
  }
}
#endif
