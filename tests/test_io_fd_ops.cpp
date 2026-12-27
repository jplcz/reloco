// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The callback (C++17) forms of the descriptor operations.

#include "test_cell.hpp"

#include "reloco/cell.hpp"
#include "reloco/lifetime.hpp"
#include <gtest/gtest.h>

#include <reloco/io/epoll_platform.hpp>
#include <reloco/io/fd_ops.hpp>
#include <reloco/io/kqueue_platform.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/poll_platform.hpp>
#include <reloco/io/select_platform.hpp>
#include <reloco/io/uring_platform.hpp>
#include <reloco/scope.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#if RELOCO_IO_HAS_POSIX

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

using reloco::error;
using reloco::result;
using reloco::span;

namespace io = reloco::io;

span<std::byte> bytes_of(std::string &s RELOCO_LIFETIMEBOUND) noexcept {
  RELOCO_UNSAFE("test code: casts recover the type the test stored") {
    return span<std::byte>(reinterpret_cast<std::byte *>(s.data()), s.size());
  }
}
span<const std::byte> bytes_of(const std::string &s RELOCO_LIFETIMEBOUND) noexcept {
  RELOCO_UNSAFE("test code: casts recover the type the test stored") {
    return span<const std::byte>(reinterpret_cast<const std::byte *>(s.data()), s.size());
  }
}

void make_nonblocking(int fd) { (void)::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK); }

struct socket_pair {
  RELOCO_UNSAFE("the C interface: socketpair fills exactly two descriptors") int fds[2] = { -1, -1 };
  socket_pair() {
    RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
      if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0) {
        make_nonblocking(fds[0]);
        make_nonblocking(fds[1]);
      }
    }
  }
  socket_pair(const socket_pair &) = delete;
  socket_pair &operator=(const socket_pair &) = delete;
  ~socket_pair() {
    close_end(0);
    close_end(1);
  }
  void close_end(int i) {
    int &fd = i == 0 ? fds[0] : fds[1];
    if (fd >= 0) {
      ::close(fd);
      fd = -1;
    }
  }
  [[nodiscard]] int a() const noexcept { return fds[0]; }
  [[nodiscard]] int b() const noexcept { return fds[1]; }
};

int nonblocking_tcp_socket() {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd >= 0) {
    make_nonblocking(fd);
  }
  return fd;
}

int listening_socket(sockaddr_in &addr) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call; casts recover the type the "
                "test stored") {
    const int fd = nonblocking_tcp_socket();
    addr = sockaddr_in{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (fd < 0 || ::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0 || ::listen(fd, 8) != 0) {
      return -1;
    }
    socklen_t len = sizeof(addr);
    (void)::getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &len);
    return fd;
  }
}

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }

template <typename Platform> class IoFdOpsTest : public ::testing::Test {
protected:
  using reactor = io::basic_reactor<Platform>;
  void SetUp() override {
    const bool ok = r.open().has_value();
#if RELOCO_IO_HAS_URING
    // Containers often forbid io_uring; the other platforms must open.
    if (!ok && std::is_same_v<Platform, io::uring_platform>) {
      GTEST_SKIP() << "io_uring is not available here";
    }
#endif
    ASSERT_TRUE(ok);
  }
  reactor r;
  socket_pair sp;
};

using platforms = ::testing::Types<
#if RELOCO_IO_HAS_URING
    io::uring_platform,
#endif
#if RELOCO_IO_HAS_EPOLL
    io::epoll_platform,
#endif
#if RELOCO_IO_HAS_KQUEUE
    io::kqueue_platform,
#endif
    io::poll_platform, io::select_platform>;

class platform_names {
public:
  template <typename T> static std::string GetName(int) {
#if RELOCO_IO_HAS_URING
    if (std::is_same_v<T, io::uring_platform>) {
      return "uring";
    }
#endif
    if (std::is_same_v<T, io::poll_platform>) {
      return "poll";
    }
    if (std::is_same_v<T, io::select_platform>) {
      return "select";
    }
#if RELOCO_IO_HAS_KQUEUE
    if (std::is_same_v<T, io::kqueue_platform>) {
      return "kqueue";
    }
#endif
    return "epoll";
  }
};

TYPED_TEST_SUITE(IoFdOpsTest, platforms, platform_names);

} // namespace

TYPED_TEST(IoFdOpsTest, ReadSomeCompletesOnReadiness) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call; values are checked present "
                "before they are dereferenced") {
    using reactor_type = typename TestFixture::reactor;
    const test_cell<std::optional<result<std::size_t>>> got{};
    std::string buf(16, '\0');
    io::read_some_operation<reactor_type> rd(this->r);
    io::async_read_some(rd, this->sp.a(), bytes_of(buf),
                        [&got](result<std::size_t> n) noexcept { got->emplace(std::move(n)); });
    EXPECT_TRUE(rd.busy());
    (void)this->r.poll();
    EXPECT_FALSE(got->has_value()); // nothing to read yet
    ASSERT_EQ(::write(this->sp.b(), "hello", 5), 5);
    EXPECT_TRUE(this->r.run());
    ASSERT_TRUE(got->has_value());
    ASSERT_TRUE((*got)->has_value());
    EXPECT_EQ((*got)->value(), 5U);
    EXPECT_EQ(buf.substr(0, 5), "hello");
    EXPECT_FALSE(rd.busy());
  }
}

TYPED_TEST(IoFdOpsTest, AnImmediateResultIsPostedNeverInline) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    using reactor_type = typename TestFixture::reactor;
    ASSERT_EQ(::write(this->sp.b(), "now", 3), 3);
    std::string buf(16, '\0');
    const test_cell<bool> ran{false};
    io::read_some_operation<reactor_type> rd(this->r);
    io::async_read_some(rd, this->sp.a(), bytes_of(buf), [&ran](result<std::size_t>) noexcept { *ran = true; });
    EXPECT_FALSE(*ran); // the data was there, but the handler waits for the reactor
    EXPECT_EQ(this->r.poll().value_or(0), 1U);
    EXPECT_TRUE(*ran);
  }
}

TYPED_TEST(IoFdOpsTest, HandlersThatRestartDoNotRecurse) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    using reactor_type = typename TestFixture::reactor;
    // Plenty of data: every read completes at once, and each handler starts the next read.
    const std::string data(1000, 'd');
    ASSERT_EQ(::write(this->sp.b(), data.data(), data.size()), static_cast<ssize_t>(data.size()));
    this->sp.close_end(1);
    struct reader {
      reader(const reactor_type &reactor RELOCO_LIFETIMEBOUND, int from) : fd(from), rd(reactor) {}
      int fd;
      test_cell<std::string> one{std::size_t{1}, '\0'};
      reloco::cell<int> depth{0};
      reloco::cell<int> max_depth{0};
      reloco::cell<std::size_t> total{0};
      test_cell<io::read_some_operation<reactor_type>> rd;
      void next() const noexcept {
        io::async_read_some(*rd, fd, bytes_of(*one), [this](result<std::size_t> n) noexcept {
          depth.set(depth.get() + 1);
          max_depth.set(depth.get() > max_depth.get() ? depth.get() : max_depth.get());
          if (n && n.value() > 0) {
            total.set(total.get() + n.value());
            next();
          }
          depth.set(depth.get() - 1);
        });
      }
    };
    const reader rdr(this->r, this->sp.a());
    rdr.next();
    EXPECT_TRUE(this->r.run());
    EXPECT_EQ(rdr.total.get(), data.size());
    EXPECT_EQ(rdr.max_depth.get(), 1); // each handler returned before the next one ran
  }
}

TYPED_TEST(IoFdOpsTest, ReadAllAndWriteAllMoveEverything) {
  using reactor_type = typename TestFixture::reactor;
  const std::string data(2U << 20U, 'w'); // more than the socket buffer holds
  std::string in(data.size(), '\0');
  const test_cell<std::size_t> written{0};
  const test_cell<std::size_t> read{0};
  io::write_operation<reactor_type> wr(this->r);
  io::read_operation<reactor_type> rd(this->r);
  io::async_write(wr, this->sp.b(), bytes_of(data),
                  [&written](result<std::size_t> n) noexcept { *written = n.value_or(0); });
  io::async_read(rd, this->sp.a(), bytes_of(in), [&read](result<std::size_t> n) noexcept { *read = n.value_or(0); });
  EXPECT_TRUE(this->r.run());
  EXPECT_EQ(*written, data.size());
  EXPECT_EQ(*read, data.size());
  EXPECT_TRUE(in == data);
}

TYPED_TEST(IoFdOpsTest, ReadAllStopsShortAtEndOfFile) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    using reactor_type = typename TestFixture::reactor;
    ASSERT_EQ(::write(this->sp.b(), "12345", 5), 5);
    this->sp.close_end(1);
    std::string in(10, '\0');
    const test_cell<std::size_t> read{0};
    io::read_operation<reactor_type> rd(this->r);
    io::async_read(rd, this->sp.a(), bytes_of(in), [&read](result<std::size_t> n) noexcept { *read = n.value_or(99); });
    EXPECT_TRUE(this->r.run());
    EXPECT_EQ(*read, 5U);
  }
}

TYPED_TEST(IoFdOpsTest, CancelEndsAPendingReadAndTheNextOneWorks) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    using reactor_type = typename TestFixture::reactor;
    const test_cell<error> got{error::invalid_state};
    const test_cell<std::size_t> n{0};
    const test_cell<std::string> buf(std::size_t{16}, '\0');
    io::read_some_operation<reactor_type> rd(this->r);
    io::async_read_some(rd, this->sp.a(), bytes_of(*buf),
                        [&got](result<std::size_t> v) noexcept { *got = error_of(v); });
    (void)this->r.poll();
    rd.cancel();
    EXPECT_TRUE(this->r.run());
    EXPECT_EQ(*got, error::operation_canceled);
    rd.cancel(); // nothing runs: does nothing
    ASSERT_EQ(::write(this->sp.b(), "after", 5), 5);
    io::async_read_some(rd, this->sp.a(), bytes_of(*buf), [&n](result<std::size_t> v) noexcept { *n = v.value_or(0); });
    EXPECT_TRUE(this->r.run());
    EXPECT_EQ(*n, 5U);
    EXPECT_EQ(buf->substr(0, 5), "after");
  }
}

TYPED_TEST(IoFdOpsTest, CancelSignalEndsAPendingRead) {
  using reactor_type = typename TestFixture::reactor;
  typename reactor_type::cancel_signal stop(this->r);
  const test_cell<error> got{error::invalid_state};
  io::read_some_operation<reactor_type> rd(this->r);
  const test_cell<std::string> buf(std::size_t{16}, '\0');
  io::async_read_some(
      rd, this->sp.a(), bytes_of(*buf), [&got](result<std::size_t> n) noexcept { *got = error_of(n); }, stop);
  (void)this->r.poll();
  stop.emit();
  EXPECT_TRUE(this->r.run());
  EXPECT_EQ(*got, error::operation_canceled);
  // Already emitted: the next start ends at once (still from the reactor).
  *got = error::invalid_state;
  io::async_read_some(
      rd, this->sp.a(), bytes_of(*buf), [&got](result<std::size_t> n) noexcept { *got = error_of(n); }, stop);
  EXPECT_EQ(*got, error::invalid_state);
  EXPECT_TRUE(this->r.run());
  EXPECT_EQ(*got, error::operation_canceled);
}

TYPED_TEST(IoFdOpsTest, DestroyingAPendingOperationDropsItsHandler) {
  using reactor_type = typename TestFixture::reactor;
  bool ran = false;
  std::string buf(16, '\0');
  {
    io::read_some_operation<reactor_type> rd(this->r);
    io::async_read_some(rd, this->sp.a(), bytes_of(buf), [&ran](result<std::size_t>) noexcept { ran = true; });
    (void)this->r.poll();
  }
  EXPECT_TRUE(this->r.run()); // nothing is left armed
  EXPECT_FALSE(ran);
}

TYPED_TEST(IoFdOpsTest, WriteToAClosedPeerIsBrokenPipe) {
  using reactor_type = typename TestFixture::reactor;
  this->sp.close_end(1);
  const std::string data(1U << 20U, 'y');
  const test_cell<error> got{error::invalid_state};
  io::write_operation<reactor_type> wr(this->r);
  io::async_write(wr, this->sp.a(), bytes_of(data), [&got](result<std::size_t> n) noexcept { *got = error_of(n); });
  EXPECT_TRUE(this->r.run());
  EXPECT_EQ(*got, error::broken_pipe);
}

TYPED_TEST(IoFdOpsTest, AcceptAndConnect) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    using reactor_type = typename TestFixture::reactor;
    sockaddr_in addr{};
    const int listener = listening_socket(addr);
    ASSERT_GE(listener, 0);
    const int client = nonblocking_tcp_socket();
    ASSERT_GE(client, 0);
    const test_cell<std::optional<reloco::owned_c_fd>> accepted{};
    const test_cell<error> connected{error::invalid_state};
    io::accept_operation<reactor_type> acc(this->r);
    io::connect_operation<reactor_type> con(this->r);
    io::async_accept(acc, listener, [&accepted](result<reloco::owned_c_fd> c) noexcept {
      if (c) {
        accepted->emplace(std::move(*c));
      }
    });
    io::async_connect(con, client, addr, [&connected](result<void> c) noexcept { *connected = error_of(c); });
    EXPECT_TRUE(this->r.run());
    EXPECT_EQ(*connected, error{});
    ASSERT_TRUE(accepted->has_value());
    const int fd = (*accepted)->borrow().as_raw();
    EXPECT_NE(::fcntl(fd, F_GETFL) & O_NONBLOCK, 0);
    EXPECT_NE(::fcntl(fd, F_GETFD) & FD_CLOEXEC, 0);
    ::close(client);
    ::close(listener);
  }
}

TYPED_TEST(IoFdOpsTest, ConnectToAClosedPortIsRefused) {
  using reactor_type = typename TestFixture::reactor;
  sockaddr_in addr{};
  const int listener = listening_socket(addr);
  ASSERT_GE(listener, 0);
  ::close(listener);
  const int client = nonblocking_tcp_socket();
  const test_cell<error> got{error::invalid_state};
  io::connect_operation<reactor_type> con(this->r);
  io::async_connect(con, client, addr, [&got](result<void> c) noexcept { *got = error_of(c); });
  EXPECT_TRUE(this->r.run());
  EXPECT_EQ(*got, error::connection_refused);
  ::close(client);
}

#if defined(RELOCO_IO_PLATFORM)

namespace {

using mt_reactor = io::basic_reactor<RELOCO_IO_PLATFORM, io::multi_threaded>;

void run_pool(const mt_reactor &r, int threads) {
  auto pool_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> pool; // a dropped handle joins: keep them to run together
    for (int i = 0; i < threads; ++i) {
      {
        auto h = s.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
        ASSERT_TRUE(h.has_value());
        pool.push_back(std::move(*h));
      }
    }
  });
  ASSERT_TRUE(pool_scope.has_value());
}

// Reads a stream to its end with one read_some_operation, restarting from each handler. After `stop` is emitted it
// keeps reading without the signal: a cancelled read must have lost nothing.
struct stream_reader {
  stream_reader(const mt_reactor &reactor RELOCO_LIFETIMEBOUND, int descriptor,
                const mt_reactor::cancel_signal &signal RELOCO_LIFETIMEBOUND, std::size_t threshold) noexcept
      : rd(reactor), fd(descriptor), stop(signal), emit_after(threshold) {}
  void next() const noexcept {
    auto handler = [this](result<std::size_t> n) noexcept {
      if (!n && n.error() == error::operation_canceled) {
        *cancelled = true;
        next();
        return;
      }
      if (n && n.value() > 0) {
        *total += n.value();
        if (*total >= emit_after) {
          (void)stop.emit(); // the first reader a quarter through stops everyone, mid-transfer
        }
        next();
      }
    };
    if (*cancelled) {
      io::async_read_some(*rd, fd, bytes_of(*buf), handler);
    } else {
      io::async_read_some(*rd, fd, bytes_of(*buf), handler, stop);
    }
  }
  test_chain_cell<io::read_some_operation<mt_reactor>> rd;
  int fd;
  const mt_reactor::cancel_signal &stop;
  std::size_t emit_after;
  test_chain_cell<std::string> buf{std::string(4096, '\0')};
  test_chain_cell<std::size_t> total{std::size_t{0}};
  test_chain_cell<bool> cancelled{false};
};

} // namespace

TEST(IoFdOpsThreads, ManyStreamsAndACancelLoseNoData) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up; values are checked present before they are "
                "dereferenced") {
    mt_reactor r;
    ASSERT_TRUE(r.open());
    mt_reactor::cancel_signal stop(r);
    constexpr std::size_t streams = 8;
    const std::string data(512U << 10U, 'm');
    const test_cell<std::vector<std::unique_ptr<socket_pair>>> pairs{};
    std::vector<std::unique_ptr<stream_reader>> readers;
    std::atomic<std::size_t> written{0};
    std::vector<std::unique_ptr<io::write_operation<mt_reactor>>> writers;
    for (std::size_t i = 0; i < streams; ++i) {
      pairs->push_back(std::make_unique<socket_pair>());
      readers.push_back(std::make_unique<stream_reader>(r, pairs->back()->a(), stop, data.size() / 4));
      writers.push_back(std::make_unique<io::write_operation<mt_reactor>>(r));
      socket_pair &p = *pairs->back();
      io::async_write(*writers.back(), p.b(), bytes_of(data), [&written, &p](result<std::size_t> n) noexcept {
        written += n.value_or(0);
        ::shutdown(p.b(), SHUT_WR); // end of file for the reader
      });
      readers.back()->next();
    }
    run_pool(r, 4);
    EXPECT_EQ(written.load(), streams * data.size());
    std::size_t received = 0;
    int cancelled = 0;
    for (const auto &rd : readers) {
      received += *rd->total;
      cancelled += *rd->cancelled ? 1 : 0;
    }
    EXPECT_EQ(received, streams * data.size());
    EXPECT_TRUE(stop.emitted());
    EXPECT_GT(cancelled, 0); // at least the emitting reader's next read
    RecordProperty("streams_cancelled_mid_transfer", cancelled);
  }
}

// The handler may run, and destroy the operation, on another thread before start() returns.
TEST(IoFdOpsThreads, HandlerDestroysTheOperationWhileItStarts) {
  mt_reactor r;
  ASSERT_TRUE(r.open());
  std::atomic<int> ended{0};
  const socket_pair p;
  constexpr int rounds = 2000;
  auto started = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::optional<mt_reactor::work_guard> work(std::in_place, r);
    std::vector<reloco::scoped_join_handle<void>> pool;
    for (int i = 0; i < 3; ++i) {
      auto h = s.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
      ASSERT_TRUE(h.has_value());
      pool.push_back(std::move(*h));
    }
    for (int i = 0; i < rounds; ++i) {
      std::string buf(1, '\0');
      const test_doomed op(std::make_unique<io::read_some_operation<mt_reactor>>(r));
      auto writer = s.spawn([&p]() noexcept {
        RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
          EXPECT_EQ(::write(p.b(), "x", 1), 1);
        }
      });
      ASSERT_TRUE(writer.has_value());
      io::async_read_some(*op, p.a(), bytes_of(buf), [op, &ended](result<std::size_t> n) noexcept {
        EXPECT_EQ(n.value_or(0), 1U);
        std::atomic<int> &count = ended; // the captures go with the operation
        op.destroy();
        count.fetch_add(1);
      });
      while (ended.load() != i + 1) {
        std::this_thread::yield();
      }
    }
    work.reset();
  });
  ASSERT_TRUE(started.has_value());
  EXPECT_EQ(ended.load(), rounds);
}

#endif // RELOCO_IO_PLATFORM

#endif // RELOCO_IO_HAS_POSIX

#if RELOCO_IO_HAS_POSIX
TYPED_TEST(IoFdOpsTest, TimeoutSignalEndsAReadThatNeverCompletes) {
  using reactor_type = typename TestFixture::reactor;
  const test_cell<error> got{error{}};
  std::string buf(16, '\0');
  const test_cell<bool> timed_out{false};
  typename reactor_type::timeout_signal timeout(this->r);
  io::read_some_operation<reactor_type> rd(this->r);
  timeout.start_after(reloco::duration::from_millis(20));
  io::async_read_some(
      rd, this->sp.a(), bytes_of(buf),
      [&got, &timed_out, &timeout](result<std::size_t> n) noexcept {
        *got = error_of(n);
        *timed_out = timeout.expired();
        timeout.stop();
      },
      timeout.signal());
  EXPECT_TRUE(this->r.run());
  EXPECT_EQ(*got, error::operation_canceled);
  EXPECT_TRUE(*timed_out);
}
#endif
