// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// server.hpp, on the platform's default reactor. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include "reactor_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/io/coroutine.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/server.hpp>

#if RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#if RELOCO_IO_HAS_POSIX
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace {

using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::span;
namespace io = reloco::io;
namespace net = reloco::net;
using reactor = io::reactor;
using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;

net::tcp_listener listener() {
  auto l = io::tcp_listen(net::socket_address(net::ipv4_address::loopback(), 0));
  EXPECT_TRUE(l);
  return std::move(*l);
}
net::socket_address where(const net::tcp_listener &l) {
  auto a = l.local_address();
  EXPECT_TRUE(a);
  return *a;
}
net::tcp_stream client(const net::tcp_listener &l) {
  auto s = net::tcp_stream::connect(where(l));
  EXPECT_TRUE(s);
  return std::move(*s);
}

struct held {
  net::tcp_connection connection;
  io::semaphore_permit<reactor> place;
};

class IoServerTest : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  void run_for(int ms) const {
    ASSERT_TRUE(r.run_until(r.now() + duration::from_millis(static_cast<std::uint64_t>(ms))));
  }
  reactor r;
};

TEST_F(IoServerTest, KeepsToItsLimit) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto l = listener();
    const io::semaphore<reactor> places(r, 2);
    const test_cell<std::vector<held>> open{};
    const test_cell<int> ends{0};
    io::accept_loop<reactor> loop(r);
    loop.start(
        l, places,
        [&open](net::tcp_connection c, io::semaphore_permit<reactor> p) noexcept {
          open->push_back(held{std::move(c), std::move(p)});
        },
        [&ends](result<void> e) noexcept {
          EXPECT_TRUE(e);
          ++*ends;
        });
    const auto a = client(l);
    const auto b = client(l);
    const auto c = client(l);
    run_for(50);
    EXPECT_EQ(open->size(), 2U);
    open->erase(open->begin());
    run_for(50);
    EXPECT_EQ(open->size(), 2U);
    EXPECT_TRUE(loop.busy());
    loop.stop(); // while it waits for a place
    loop.stop();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*ends, 1);
    EXPECT_FALSE(loop.busy());
    open->clear();
    EXPECT_EQ(places.available(), 2U);

    // Again, and stopped while it waits for a connection.
    loop.start(
        l, places, [](net::tcp_connection, io::semaphore_permit<reactor>) noexcept { ADD_FAILURE(); },
        [&ends](result<void>) noexcept { ++*ends; });
    run_for(10);
    loop.stop();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*ends, 2);
    EXPECT_EQ(places.available(), 2U);

    { // destroyed while it runs
      io::accept_loop<reactor> dropped(r);
      dropped.start(
          l, places, [](net::tcp_connection, io::semaphore_permit<reactor>) noexcept { ADD_FAILURE(); },
          [](result<void>) noexcept { ADD_FAILURE(); });
      run_for(10);
    }
    ASSERT_TRUE(r.run());
    EXPECT_EQ(places.available(), 2U);
  }
}

#if RELOCO_IO_HAS_POSIX

/** While it lives, the process can open no more descriptors. */
class no_descriptors {
public:
  no_descriptors() {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      EXPECT_EQ(::getrlimit(RLIMIT_NOFILE, &old_), 0);
      const int next = ::open("/dev/null", O_RDONLY | O_CLOEXEC); // the lowest free number
      EXPECT_GE(next, 0);
      ::close(next);
      rlimit now = old_;
      now.rlim_cur = static_cast<rlim_t>(next);
      EXPECT_EQ(::setrlimit(RLIMIT_NOFILE, &now), 0);
    }
  }
  ~no_descriptors() {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      EXPECT_EQ(::setrlimit(RLIMIT_NOFILE, &old_), 0);
    }
  }
  no_descriptors(const no_descriptors &) = delete;
  no_descriptors &operator=(const no_descriptors &) = delete;

private:
  rlimit old_{};
};

TEST_F(IoServerTest, WaitsForDescriptors) {
  const auto l = listener();
  const io::semaphore<reactor> places(r, 2);
  const test_cell<int> accepted{0};
  const test_cell<bool> ended{false};
  io::accept_loop<reactor> loop(r);
  loop.start(
      l, places, [&accepted](net::tcp_connection, io::semaphore_permit<reactor>) noexcept { ++*accepted; },
      [&ended](result<void> e) noexcept { *ended = e.has_value(); });
  const auto c = client(l);
  {
    const no_descriptors none;
    run_for(40);
    EXPECT_EQ(*accepted, 0);
    EXPECT_TRUE(loop.busy());
  }
#if defined(__APPLE__) // it closes a connection that it has no descriptor for, instead of keeping it in the queue
  const auto again = client(l);
#endif
  run_for(200);
  EXPECT_EQ(*accepted, 1);

  const auto d = client(l);
  {
    const no_descriptors none;
    run_for(40);
    loop.stop(); // during the pause
    ASSERT_TRUE(r.run());
  }
  EXPECT_TRUE(*ended);
  EXPECT_EQ(*accepted, 1);
}

#endif // RELOCO_IO_HAS_POSIX

// Stopped from another thread than those that run the reactor, over and over.
TEST(IoServerThreadsTest, StopsOnManyThreads) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    for (int round = 0; round < 20; ++round) {
      const auto l = listener(); // on Windows, a socket works with one reactor only
      shared_reactor r;
      ASSERT_TRUE(r.open());
      const io::semaphore<shared_reactor> places(r, 3);
      std::atomic<int> accepted{0};
      std::atomic<int> ends{0};
      const test_doomed loop(std::make_unique<io::accept_loop<shared_reactor>>(r));
      loop->start(
          l, places, [&accepted](net::tcp_connection, io::semaphore_permit<shared_reactor>) noexcept { ++accepted; },
          [&ends, loop](result<void> e) noexcept {
            EXPECT_TRUE(e);
            std::atomic<int> &count = ends; // the captures go with the loop
            loop.destroy();
            ++count;
          });
      const auto &running = *loop;
      with_threads([&](scoped_threads &threads) {
        for (int i = 0; i < 3; ++i) {
          threads.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
        }
        std::vector<net::tcp_stream> clients;
        for (int i = 0; i < 10; ++i) {
          clients.push_back(client(l));
        }
        while (accepted.load() < 10) {
          std::this_thread::yield();
        }
        running.stop();
      });
      EXPECT_EQ(ends.load(), 1);
      EXPECT_EQ(accepted.load(), 10);
      EXPECT_EQ(places.available(), 3U);
    }
  }
}

#if RELOCO_HAS_COROUTINES

struct counts {
  std::atomic<int> now{0};
  std::atomic<int> most{0};
  std::atomic<int> total{0};
  std::atomic<int> cut{0};
};

/** Answers each byte until the peer closes, or until the server ends. */
template <typename Reactor>
reloco::task<void> echo(const Reactor &r, net::tcp_connection peer, io::server_signals<Reactor> end, counts &c) {
  const int now = ++c.now;
  int most = c.most.load();
  while (most < now && !c.most.compare_exchange_weak(most, now)) {
  }
  ++c.total;
  reloco::array<std::byte, 1> b{};
  for (;;) {
    auto n = co_await io::async_read(r, peer.stream, b, end.stop());
    if (!n) {
      ++c.cut;
      break;
    }
    if (*n == 0 || !co_await io::async_write(r, peer.stream, b, end.stop())) {
      break;
    }
  }
  --c.now;
  co_await result<void>(reloco::unexpected(error::broken_pipe)); // the server does not mind
}

void talk(net::socket_address to) {
  auto s = net::tcp_stream::connect(to);
  ASSERT_TRUE(s);
  reloco::array<std::byte, 1> b{std::byte{7}};
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(s->write_all(b));
    ASSERT_TRUE(s->read_exact(b));
  }
}

template <typename Reactor> void serve_many(int runners) {
  Reactor r;
  ASSERT_TRUE(r.open());
  const auto l = listener();
  typename Reactor::cancel_signal shutdown(r);
  counts c;
  io::server_options options;
  options.max_connections = 4;
  std::atomic<bool> ended{false};
  ASSERT_TRUE(io::spawn(r,
                        io::serve(
                            r, l, options,
                            [&r, &c](net::tcp_connection peer, io::server_signals<Reactor> end) -> reloco::task<void> {
                              auto e = co_await echo<Reactor>(r, std::move(peer), end, c);
                              co_await std::move(e);
                            },
                            shutdown),
                        [&ended](result<void> e) noexcept { ended = e.has_value(); }));
  std::atomic<bool> talked{false};
  const emit_when<Reactor> stop(r, talked, shutdown);
  if constexpr (!io::handlers_cross_threads<Reactor>) {
    stop.start();
  }
  with_threads([&](scoped_threads &closer) {
    closer.spawn([&]() noexcept {
      with_threads([&](scoped_threads &clients) {
        for (int i = 0; i < 24; ++i) {
          clients.spawn([to = where(l)]() noexcept { talk(to); });
        }
      });
      if constexpr (io::handlers_cross_threads<Reactor>) {
        shutdown.emit();
      }
      talked.store(true);
    });
    run_on(r, runners);
  });
  EXPECT_TRUE(ended.load());
  EXPECT_EQ(c.total.load(), 24);
  EXPECT_LE(c.most.load(), 4);
  EXPECT_EQ(c.cut.load(), 0);
}
TEST(IoServerThreadsTest, Serve) { serve_many<shared_reactor>(4); }

TEST_F(IoServerTest, ShutdownWaitsForConnectionsThenCutsThem) {
  const auto l = listener();
  for (const bool polite : {true, false}) {
    reactor::cancel_signal shutdown(r);
    counts c;
    io::server_options options;
    options.grace = duration::from_millis(polite ? 5000 : 60);
    bool ended = false;
    ASSERT_TRUE(
        io::spawn(r,
                  io::serve(
                      r, l, options,
                      [this, &c](net::tcp_connection peer, io::server_signals<reactor> end) -> reloco::task<void> {
                        auto e = co_await echo<reactor>(r, std::move(peer), end, c);
                        co_await std::move(e);
                      },
                      shutdown),
                  [&ended](result<void> e) noexcept { ended = e.has_value(); }));
    std::optional<net::tcp_stream> s(client(l));
    run_for(30);
    EXPECT_EQ(c.now.load(), 1);
    shutdown.emit();
    run_for(20);
    EXPECT_FALSE(ended); // the connection is still open, and has time left
    if (polite) {
      s.reset();
    }
    const auto began = std::chrono::steady_clock::now();
    ASSERT_TRUE(r.run());
    EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::seconds(2));
    EXPECT_TRUE(ended);
    EXPECT_EQ(c.cut.load(), polite ? 0 : 1);
  }
}

#endif // RELOCO_HAS_COROUTINES

} // namespace

#endif // RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM
