// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// What only uring_platform has: whole operations (op.hpp). Its readiness is tested with the other platforms'.

#include "test_cell.hpp"

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/io/op.hpp>
#include <reloco/io/uring_platform.hpp>
#include <reloco/lifetime.hpp>

// Without this, a header that is not found would quietly compile every test below out.
#if defined(__linux__) && RELOCO_HAS_INCLUDE("linux/io_uring.h")
#include <linux/io_uring.h>
#if defined(IORING_POLL_ADD_MULTI) && !RELOCO_IO_HAS_URING
#error "uring_platform.hpp did not find linux/io_uring.h"
#endif
#endif

#if RELOCO_IO_HAS_URING && RELOCO_HAS_COROUTINES

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::task;
namespace io = reloco::io;
using request = io::uring_request;
using reactor = io::basic_reactor<io::uring_platform>;
using shared_reactor = io::basic_reactor<io::uring_platform, io::multi_threaded>;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }

reloco::span<std::byte> bytes_of(std::string &s RELOCO_LIFETIMEBOUND) {
  RELOCO_UNSAFE("a string's characters are its size() bytes") {
    return {reinterpret_cast<std::byte *>(s.data()), s.size()};
  }
}
reloco::span<const std::byte> bytes_of(const std::string &s RELOCO_LIFETIMEBOUND) {
  RELOCO_UNSAFE("a string's characters are its size() bytes") {
    return {reinterpret_cast<const std::byte *>(s.data()), s.size()};
  }
}

struct fd_pair {
  int a{-1};
  int b{-1};
  fd_pair() {
    RELOCO_UNSAFE("socketpair writes exactly two ints") {
      int fds[2] = {-1, -1}; // NOLINT
      EXPECT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
      a = fds[0];
      b = fds[1];
    }
  }
  ~fd_pair() {
    close_b();
    ::close(a);
  }
  fd_pair(const fd_pair &) = delete;
  fd_pair &operator=(const fd_pair &) = delete;
  void close_b() {
    if (b >= 0) {
      ::close(b);
      b = -1;
    }
  }
  void put(std::string_view text) const {
    RELOCO_UNSAFE("text holds the bytes given") {
      EXPECT_EQ(::send(b, text.data(), text.size(), MSG_NOSIGNAL), static_cast<ssize_t>(text.size()));
    }
  }
};

struct temp_file {
  std::FILE *f{std::tmpfile()};
  temp_file() { EXPECT_NE(f, nullptr); }
  ~temp_file() {
    RELOCO_UNSAFE("f is the file tmpfile opened") { (void)std::fclose(f); }
  }
  temp_file(const temp_file &) = delete;
  temp_file &operator=(const temp_file &) = delete;
  [[nodiscard]] int fd() const {
    RELOCO_UNSAFE("f is open") { return ::fileno(f); }
  }
};

class IoUringTest : public ::testing::Test {
protected:
  void SetUp() override {
    if (!r.open()) {
      GTEST_SKIP() << "io_uring is not available here";
    }
  }
  reactor r;
};

task<void> copy_through_file(const reactor &r, int fd, std::string &back) {
  const std::string text = "hello, ring";
  auto w = co_await io::submit(r, request::write(fd, bytes_of(text), 100));
  EXPECT_EQ(co_await std::move(w), text.size());
  auto s = co_await io::submit(r, request::sync_all(fd));
  co_await std::move(s);
  auto n = co_await io::submit(r, request::read(fd, bytes_of(back), 100));
  back.resize(co_await std::move(n));
  std::string more(8, ' ');
  auto end = co_await io::submit(r, request::read(fd, bytes_of(more), 4096));
  EXPECT_EQ(co_await std::move(end), 0U);
}

} // namespace

TEST_F(IoUringTest, RegularFile) {
  const temp_file f;
  std::string back(64, ' ');
  error got = error::busy;
  ASSERT_TRUE(io::spawn(r, copy_through_file(r, f.fd(), back), [&got](result<void> v) noexcept { got = error_of(v); }));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, error{});
  EXPECT_EQ(back, "hello, ring");
}

TEST_F(IoUringTest, OpRunsItsHandlerFromTheReactorAndCanBeReused) {
  const fd_pair p;
  std::string buf(16, ' ');
  const test_cell<std::vector<std::size_t>> got{};
  const test_cell<io::io_op<reactor>> op(r);
  const auto start = [&]() noexcept {
    op->start(request::recv(p.a, bytes_of(buf)),
              [&got](result<std::size_t> n) noexcept { got->push_back(n ? n.value() : 999U); });
  };
  p.put("abc");
  start();
  EXPECT_TRUE(op->busy());
  EXPECT_TRUE(got->empty());
  ASSERT_TRUE(r.run());
  EXPECT_FALSE(op->busy());
  p.put("defgh");
  start();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*got, (std::vector<std::size_t>{3, 5}));
  EXPECT_EQ(buf.substr(0, 5), "defgh");
}

TEST_F(IoUringTest, ErrorsArriveAsOutcomes) {
  const test_cell<std::string> buf(std::size_t{4}, ' ');
  const test_cell<error> got{};
  io::io_op<reactor> op(r);
  op.start(request::read(-1, bytes_of(*buf)), [&got](result<std::size_t> n) noexcept { *got = error_of(n); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*got, error::bad_file_descriptor);
  fd_pair p;
  p.close_b();
  op.start(request::send(p.a, bytes_of(*buf)), [&got](result<std::size_t> n) noexcept { *got = error_of(n); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*got, error::broken_pipe); // and no SIGPIPE
}

TEST_F(IoUringTest, CancelTakesTheBufferBack) {
  const fd_pair p;
  const reactor::cancel_signal stop(r);
  const test_cell<int> runs{0};
  const test_cell<error> got{};
  {
    const test_cell<std::string> buf(std::size_t{16}, '.');
    io::io_op<reactor> op(r);
    const auto on_end = [&](result<std::size_t> n) noexcept {
      ++*runs;
      *got = error_of(n);
    };
    op.start(request::recv(p.a, bytes_of(*buf)), on_end);
    (void)r.poll();
    op.cancel();
    EXPECT_EQ(*runs, 0); // always from the reactor
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*runs, 1);
    EXPECT_EQ(*got, error::operation_canceled);
    op.start(request::recv(p.a, bytes_of(*buf)), on_end, stop);
    (void)r.poll();
    stop.emit();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*runs, 2);
    EXPECT_EQ(*got, error::operation_canceled);
    op.start(request::recv(p.a, bytes_of(*buf)), on_end);
    (void)r.poll();
  } // destroyed in the kernel: no handler
  p.put("late"); // must not land in the dead buffer (ASan would not see the kernel write: check it is still queued)
  (void)r.poll();
  EXPECT_EQ(*runs, 2);
  std::string buf(8, ' ');
  const test_cell<std::size_t> n{0};
  io::io_op<reactor> op(r);
  op.start(request::recv(p.a, bytes_of(buf)), [&n](result<std::size_t> v) noexcept { *n = v ? v.value() : 0; });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*n, 4U);
}

TEST_F(IoUringTest, CancelAfterTheDataArrivedKeepsIt) {
  const fd_pair p;
  const test_cell<std::string> buf(std::size_t{8}, ' ');
  const test_cell<std::size_t> n{0};
  io::io_op<reactor> op(r);
  op.start(request::recv(p.a, bytes_of(*buf)), [&n](result<std::size_t> v) noexcept { *n = v ? v.value() : 99; });
  p.put("xyz");
  (void)r.poll_one(); // submits; it may complete at once
  op.cancel();
  ASSERT_TRUE(r.run());
  if (*n == 99) { // cancelled before the kernel looked: the data is still in the socket
    op.start(request::recv(p.a, bytes_of(*buf)), [&n](result<std::size_t> v) noexcept { *n = v ? v.value() : 99; });
    ASSERT_TRUE(r.run());
  }
  EXPECT_EQ(*n, 3U);
  EXPECT_EQ(buf->substr(0, 3), "xyz");
}

TEST_F(IoUringTest, MoreRequestsThanTheQueueHolds) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const temp_file f;
    constexpr std::size_t count = 3 * RELOCO_IO_URING_ENTRIES;
    const std::string text = "0123456789";
    std::size_t total = 0;
    std::vector<std::unique_ptr<io::io_op<reactor>>> ops;
    for (std::size_t i = 0; i < count; ++i) {
      ops.push_back(std::make_unique<io::io_op<reactor>>(r));
      ops.back()->start(request::write(f.fd(), bytes_of(text), i * text.size()),
                        [&total](result<std::size_t> n) noexcept { total += n ? n.value() : 0; });
    }
    ASSERT_TRUE(r.run());
    EXPECT_EQ(total, count * text.size());
  }
}

namespace {

task<void> serve_one(const reactor &r, int listener, std::string &got) {
  auto c = co_await io::submit(r, request::accept(listener));
  const int fd = static_cast<int>(co_await std::move(c));
  EXPECT_NE(::fcntl(fd, F_GETFL) & O_NONBLOCK, 0);
  auto n = co_await io::submit(r, request::recv(fd, bytes_of(got)));
  ::close(fd);
  got.resize(co_await std::move(n));
}

int listen_on_loopback(sockaddr_in &at) {
  RELOCO_UNSAFE("at is a live address of the size given") {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    at = {};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(at);
    EXPECT_EQ(::bind(fd, reinterpret_cast<const sockaddr *>(&at), sizeof(at)), 0);
    EXPECT_EQ(::listen(fd, 4), 0);
    EXPECT_EQ(::getsockname(fd, reinterpret_cast<sockaddr *>(&at), &len), 0);
    return fd;
  }
}

} // namespace

TEST_F(IoUringTest, AcceptAndReceive) {
  sockaddr_in at{};
  const int listener = listen_on_loopback(at);
  std::string got(32, ' ');
  ASSERT_TRUE(io::spawn(r, serve_one(r, listener, got)));
  (void)r.poll();
  RELOCO_UNSAFE("at is a live address of the size given, and the text has 4 bytes") {
    const int c = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    ASSERT_EQ(::connect(c, reinterpret_cast<const sockaddr *>(&at), sizeof(at)), 0);
    ASSERT_EQ(::send(c, "ping", 4, 0), 4);
    ASSERT_TRUE(r.run());
    ::close(c);
  }
  ::close(listener);
  EXPECT_EQ(got, "ping");
}

TEST_F(IoUringTest, DestroyedTaskTakesItsRequestBack) {
  const fd_pair p;
  {
    io::task_handle<reactor, std::size_t> h(r);
    struct body {
      static task<std::size_t> run(const reactor &re, int fd) {
        std::array<std::byte, 64> buf{};
        auto n = co_await io::submit(re, request::recv(fd, reloco::span<std::byte>(buf.data(), buf.size())));
        co_return co_await std::move(n);
      }
    };
    ASSERT_TRUE(h.spawn(body::run(r, p.a)));
    (void)r.poll();
    (void)r.poll();
    EXPECT_TRUE(h.running());
  }
  p.put("still there");
  std::string buf(32, ' ');
  RELOCO_UNSAFE("buf has room for its size") { EXPECT_EQ(::recv(p.a, buf.data(), buf.size(), MSG_DONTWAIT), 11); }
}

// The kernel cancels what a thread submitted when it exits. The reactor starts it again.
TEST(IoUringThreads, WatchesOutliveTheThreadThatSubmittedThem) {
  RELOCO_UNSAFE("test code: everything outlives the threads, which are joined below") {
    shared_reactor r;
    if (!r.open()) {
      GTEST_SKIP() << "io_uring is not available here";
    }
    const fd_pair data;
    const fd_pair level;
    const fd_pair edge;
    std::string buf(16, ' ');
    std::atomic<int> received{0};
    std::atomic<int> levels{0};
    std::atomic<int> edges{0};
    io::io_op<shared_reactor> op(r);
    op.start(request::recv(data.a, bytes_of(buf)),
             [&received](result<std::size_t> n) noexcept { received = n ? static_cast<int>(n.value()) : -1; });
    shared_reactor::watch wl;
    shared_reactor::watch we;
    wl.on_ready([&levels](const shared_reactor::watch &w, io::io_events ev) noexcept {
      levels += ev.any_of(io::io_events::error()) ? 100 : 1;
      (void)w.cancel();
    });
    we.on_ready([&edges](const shared_reactor::watch &w, io::io_events ev) noexcept {
      edges += ev.any_of(io::io_events::error()) ? 100 : 1;
      (void)w.cancel();
    });
    ASSERT_TRUE(wl.arm(r, level.a, io::interest::readable()));
    ASSERT_TRUE(we.arm(r, edge.a, io::interest::readable(), io::trigger::edge));
    for (int i = 0; i < 3; ++i) { // submits everything, the wakeup watch too, and exits
      with_threads(
          [&r](scoped_threads &one) { one.spawn([&r]() noexcept { (void)r.run_for(duration::from_millis(5)); }); });
    }
    EXPECT_EQ(received + levels + edges, 0);
    data.put("four");
    level.put("x");
    edge.put("x");
    ASSERT_TRUE(r.run_for(duration::from_secs(10)));
    EXPECT_EQ(received, 4);
    EXPECT_EQ(levels, 1);
    EXPECT_EQ(edges, 1);
    // The wakeup still works: a post from another thread ends a long wait.
    shared_reactor::work_guard guard(r);
    shared_reactor::completion c(r);
    c.on_run([&r]() noexcept { r.stop(); });
    with_threads([&](scoped_threads &poster) {
      poster.spawn([&c]() noexcept {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        c.post();
      });
      const auto t0 = r.now();
      ASSERT_TRUE(r.run_for(duration::from_secs(10)));
      EXPECT_LT((r.now() - t0).as_millis(), 5000U);
    });
  }
}

TEST(IoUringThreads, StartAndCancelFromManyThreads) {
  RELOCO_UNSAFE("test code: everything outlives the threads, which are joined below") {
    shared_reactor r;
    if (!r.open()) {
      GTEST_SKIP() << "io_uring is not available here";
    }
    std::optional<shared_reactor::work_guard> guard(std::in_place, r);
    constexpr int rounds = 300;
    std::atomic<int> ended{0};
    with_threads([&](scoped_threads &runners) {
      for (int i = 0; i < 3; ++i) {
        runners.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
      }
      with_threads([&](scoped_threads &users) {
        for (int u = 0; u < 3; ++u) {
          users.spawn([&r, &ended, u]() noexcept {
            const fd_pair p;
            std::string buf(16, ' ');
            for (int i = 0; i < rounds; ++i) {
              std::atomic<bool> done{false};
              io::io_op<shared_reactor> op(r);
              op.start(request::recv(p.a, bytes_of(buf)), [&done, &ended](result<std::size_t> n) noexcept {
                EXPECT_TRUE(n || n.error() == error::operation_canceled);
                ended.fetch_add(1);
                done = true;
              });
              if ((i + u) % 2 == 0) {
                p.put("x");
              }
              if ((i + u) % 3 != 0 || (i + u) % 2 != 0) {
                op.cancel();
              }
              while (!done) {
                std::this_thread::yield();
              }
            }
          });
        }
      });
      guard.reset();
      r.stop();
    });
    EXPECT_EQ(ended, 3 * rounds);
  }
}

#endif // RELOCO_IO_HAS_URING && RELOCO_HAS_COROUTINES
