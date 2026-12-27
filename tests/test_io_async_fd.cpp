// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/lifetime.hpp"
#include <gtest/gtest.h>

#include <reloco/io/async_fd.hpp>
#include <reloco/io/epoll_platform.hpp>
#include <reloco/io/kqueue_platform.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/poll_platform.hpp>
#include <reloco/io/select_platform.hpp>
#include <reloco/io/uring_platform.hpp>
#include <reloco/scope.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#if RELOCO_HAS_COROUTINES && RELOCO_IO_HAS_POSIX

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::task;

namespace io = reloco::io;

void set_nonblocking(int fd) { ASSERT_EQ(::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK), 0); }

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

error error_of(const result<void> &v) noexcept { return v ? error{} : v.error(); }

template <typename Platform> class IoAsyncFdTest : public ::testing::Test {
protected:
  using reactor = io::basic_reactor<Platform>;

  void SetUp() override {
    RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
      ASSERT_TRUE(r.open());
      ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
      set_nonblocking(fds[0]);
      set_nonblocking(fds[1]);
    }
  }
  void TearDown() override {
    for (int &fd : fds) {
      if (fd >= 0) {
        ::close(fd);
      }
    }
  }
  void close_peer() {
    ::close(fds[1]);
    fds[1] = -1;
  }

  reactor r;
  RELOCO_UNSAFE("the C interface: pipe and socketpair fill exactly two descriptors") int fds[2] = { -1, -1 };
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

TYPED_TEST_SUITE(IoAsyncFdTest, platforms, platform_names);

// ---- coroutine bodies ----

template <typename R> task<std::size_t> read_some_into(const R &r, int fd, std::string &buf) {
  auto n = co_await io::async_read_some(r, fd, bytes_of(buf));
  co_return co_await std::move(n);
}

template <typename R> task<std::size_t> read_all_into(const R &r, int fd, std::string &buf) {
  auto n = co_await io::async_read(r, fd, bytes_of(buf));
  co_return co_await std::move(n);
}

template <typename R> task<void> write_in_pieces(const R &r, int fd, std::string text) {
  for (std::size_t i = 0; i < text.size(); i += 4) {
    const std::string piece = text.substr(i, 4);
    auto w = co_await io::async_write(r, fd, bytes_of(piece));
    co_await std::move(w);
    auto s = co_await io::sleep_for(r, duration::from_millis(2));
    co_await std::move(s);
  }
}

template <typename R> task<std::size_t> write_all(const R &r, int fd, const std::string &data) {
  auto w = co_await io::async_write(r, fd, bytes_of(data));
  co_return co_await std::move(w);
}

template <typename R> task<std::size_t> drain(const R &r, int fd, std::size_t expected) {
  std::string buf(65536, '\0');
  std::size_t total = 0;
  while (total < expected) {
    auto n = co_await io::async_read_some(r, fd, bytes_of(buf));
    const std::size_t got = co_await std::move(n);
    if (got == 0) {
      break;
    }
    total += got;
  }
  co_return total;
}

template <typename R>
task<std::size_t> read_until_stopped(const R &r, int fd, std::string &buf, typename R::cancel_signal &stop) {
  auto n = co_await io::async_read_some(r, fd, bytes_of(buf), stop);
  co_return co_await std::move(n);
}

template <typename R> task<std::size_t> read_with_timeout(const R &r, int fd, std::string &buf, duration d) {
  auto n = co_await io::with_timeout(
      r, d, [&r, fd, &buf](auto &sig) noexcept { return io::async_read_some(r, fd, bytes_of(buf), sig); });
  co_return co_await std::move(n);
}

template <typename R> task<reloco::owned_c_fd> accept_one(const R &r, int listener) {
  auto c = co_await io::async_accept(r, listener);
  co_return co_await std::move(c);
}

template <typename R> task<void> connect_to(const R &r, int fd, sockaddr_in addr) {
  auto c = co_await io::async_connect(r, fd, addr);
  co_await std::move(c);
}

int nonblocking_tcp_socket() {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd >= 0) {
    (void)::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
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
    addr.sin_port = 0;
    if (fd < 0 || ::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0 || ::listen(fd, 8) != 0) {
      return -1;
    }
    socklen_t len = sizeof(addr);
    (void)::getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &len);
    return fd;
  }
}

} // namespace

TYPED_TEST(IoAsyncFdTest, ReadSomeWaitsForData) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    std::string buf(16, '\0');
    result<std::size_t> got = reloco::unexpected(error::invalid_state);

    ASSERT_TRUE(io::spawn(this->r, read_some_into(this->r, this->fds[0], buf),
                          [&got](result<std::size_t> &&v) noexcept { got = std::move(v); }));

    (void)this->r.poll();
    (void)this->r.poll();
    EXPECT_FALSE(got.has_value()); // suspended: nothing to read
    ASSERT_EQ(::write(this->fds[1], "hello", 5), 5);
    EXPECT_TRUE(this->r.run());
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got.value(), 5U);
    EXPECT_EQ(buf.substr(0, 5), "hello");
  }
}

TYPED_TEST(IoAsyncFdTest, ReadAllGathersPieces) {
  std::string buf(12, '\0');
  std::size_t got = 0;

  ASSERT_TRUE(io::spawn(this->r, read_all_into(this->r, this->fds[0], buf),
                        [&got](result<std::size_t> &&v) noexcept { got = v ? v.value() : 999; }));
  ASSERT_TRUE(io::spawn(this->r, write_in_pieces(this->r, this->fds[1], "abcdefghijkl")));

  EXPECT_TRUE(this->r.run());
  EXPECT_EQ(got, 12U);
  EXPECT_EQ(buf, "abcdefghijkl");
}

TYPED_TEST(IoAsyncFdTest, ReadAllStopsShortAtEndOfFile) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    ASSERT_EQ(::write(this->fds[1], "12345", 5), 5);
    this->close_peer();
    std::string buf(10, '\0');
    std::size_t got = 0;

    ASSERT_TRUE(io::spawn(this->r, read_all_into(this->r, this->fds[0], buf),
                          [&got](result<std::size_t> &&v) noexcept { got = v ? v.value() : 999; }));

    EXPECT_TRUE(this->r.run());
    EXPECT_EQ(got, 5U);
  }
}

TYPED_TEST(IoAsyncFdTest, WriteAllLargerThanTheSocketBuffer) {
  const std::string data(4U << 20U, 'x'); // far more than a socket buffer holds
  std::size_t written = 0;
  std::size_t received = 0;

  ASSERT_TRUE(io::spawn(this->r, write_all(this->r, this->fds[1], data),
                        [&written](result<std::size_t> &&v) noexcept { written = v ? v.value() : 0; }));
  ASSERT_TRUE(io::spawn(this->r, drain(this->r, this->fds[0], data.size()),
                        [&received](result<std::size_t> &&v) noexcept { received = v ? v.value() : 0; }));

  EXPECT_TRUE(this->r.run());
  EXPECT_EQ(written, data.size());
  EXPECT_EQ(received, data.size());
}

TYPED_TEST(IoAsyncFdTest, WriteToAClosedPeerIsBrokenPipe) {
  this->close_peer();
  const std::string data(1U << 20U, 'y');
  error got = error::invalid_state;

  ASSERT_TRUE(io::spawn(this->r, write_all(this->r, this->fds[0], data),
                        [&got](result<std::size_t> &&v) noexcept { got = v ? error{} : v.error(); }));

  EXPECT_TRUE(this->r.run()); // MSG_NOSIGNAL: no SIGPIPE
  EXPECT_EQ(got, error::broken_pipe);
}

TYPED_TEST(IoAsyncFdTest, CancelEndsAPendingReadAndLosesNothing) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    typename TestFixture::reactor::cancel_signal stop(this->r);
    std::string buf(16, '\0');
    error got = error::invalid_state;

    ASSERT_TRUE(io::spawn(this->r, read_until_stopped(this->r, this->fds[0], buf, stop),
                          [&got](result<std::size_t> &&v) noexcept { got = v ? error{} : v.error(); }));

    (void)this->r.poll();
    stop.emit();
    EXPECT_TRUE(this->r.run());
    EXPECT_EQ(got, error::operation_canceled);
    // The descriptor is untouched: data written now is read by the next operation.
    ASSERT_EQ(::write(this->fds[1], "after", 5), 5);
    std::size_t n = 0;

    ASSERT_TRUE(io::spawn(this->r, read_some_into(this->r, this->fds[0], buf),
                          [&n](result<std::size_t> &&v) noexcept { n = v ? v.value() : 0; }));

    EXPECT_TRUE(this->r.run());
    EXPECT_EQ(n, 5U);
    EXPECT_EQ(buf.substr(0, 5), "after");
  }
}

TYPED_TEST(IoAsyncFdTest, WithTimeoutEndsAReadThatNeverCompletes) {
  std::string buf(16, '\0');
  error got = error::invalid_state;

  ASSERT_TRUE(io::spawn(this->r, read_with_timeout(this->r, this->fds[0], buf, duration::from_millis(20)),
                        [&got](result<std::size_t> &&v) noexcept { got = v ? error{} : v.error(); }));

  EXPECT_TRUE(this->r.run());
  EXPECT_EQ(got, error::timed_out);
}

TYPED_TEST(IoAsyncFdTest, WithTimeoutLetsAFastReadThrough) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    ASSERT_EQ(::write(this->fds[1], "quick", 5), 5);
    std::string buf(16, '\0');
    std::size_t n = 0;

    ASSERT_TRUE(io::spawn(this->r, read_with_timeout(this->r, this->fds[0], buf, duration::from_secs(10)),
                          [&n](result<std::size_t> &&v) noexcept { n = v ? v.value() : 0; }));

    EXPECT_TRUE(this->r.run()); // returns at once: the timer went with the awaiter
    EXPECT_EQ(n, 5U);
  }
}

TYPED_TEST(IoAsyncFdTest, AcceptAndConnect) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    sockaddr_in addr{};
    const int listener = listening_socket(addr);
    ASSERT_GE(listener, 0);
    const int client = nonblocking_tcp_socket();
    ASSERT_GE(client, 0);
    std::optional<reloco::owned_c_fd> accepted;
    error connected = error::invalid_state;
    ASSERT_TRUE(io::spawn(this->r, accept_one(this->r, listener), [&accepted](result<reloco::owned_c_fd> &&v) noexcept {
      if (v) {
        accepted.emplace(std::move(*v));
      }
    }));
    ASSERT_TRUE(io::spawn(this->r, connect_to(this->r, client, addr),
                          [&connected](result<void> &&v) noexcept { connected = error_of(v); }));
    EXPECT_TRUE(this->r.run());
    EXPECT_EQ(connected, error{});
    ASSERT_TRUE(accepted.has_value());
    const int fd = accepted->borrow().as_raw();
    EXPECT_NE(::fcntl(fd, F_GETFL) & O_NONBLOCK, 0);
    EXPECT_NE(::fcntl(fd, F_GETFD) & FD_CLOEXEC, 0);
    // The two ends talk.
    ASSERT_EQ(::write(client, "ping", 4), 4);
    std::string buf(8, '\0');
    std::size_t n = 0;
    ASSERT_TRUE(io::spawn(this->r, read_some_into(this->r, fd, buf),
                          [&n](result<std::size_t> &&v) noexcept { n = v ? v.value() : 0; }));
    EXPECT_TRUE(this->r.run());
    EXPECT_EQ(buf.substr(0, n), "ping");
    ::close(client);
    ::close(listener);
  }
}

TYPED_TEST(IoAsyncFdTest, ConnectToAClosedPortIsRefused) {
  sockaddr_in addr{};
  const int listener = listening_socket(addr);
  ASSERT_GE(listener, 0);
  ::close(listener); // the port is free again: nobody listens
  const int client = nonblocking_tcp_socket();
  error got = error::invalid_state;
  ASSERT_TRUE(
      io::spawn(this->r, connect_to(this->r, client, addr), [&got](result<void> &&v) noexcept { got = error_of(v); }));
  EXPECT_TRUE(this->r.run());
  EXPECT_EQ(got, error::connection_refused);
  ::close(client);
}

#if defined(RELOCO_IO_PLATFORM)

#include <atomic>
#include <memory>
#include <thread>

namespace {

using mt_reactor = io::basic_reactor<RELOCO_IO_PLATFORM, io::multi_threaded>;

struct pair_fds {
  RELOCO_UNSAFE("the C interface: socketpair fills exactly two descriptors") int fds[2] = { -1, -1 };
  pair_fds() {
    RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
      if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0) {
        (void)::fcntl(fds[0], F_SETFL, ::fcntl(fds[0], F_GETFL) | O_NONBLOCK);
        (void)::fcntl(fds[1], F_SETFL, ::fcntl(fds[1], F_GETFL) | O_NONBLOCK);
      }
    }
  }
  pair_fds(const pair_fds &) = delete;
  pair_fds &operator=(const pair_fds &) = delete;
  ~pair_fds() {
    for (int fd : fds) {
      if (fd >= 0) {
        ::close(fd);
      }
    }
  }
};

task<std::size_t> read_exactly(const mt_reactor &re, int fd, std::size_t size) {
  std::string buf(size, '\0');
  auto n = co_await io::async_read(re, fd, bytes_of(buf));
  co_return co_await std::move(n);
}

task<std::size_t> write_buffer(const mt_reactor &re, int fd, const std::string &data) {
  auto n = co_await io::async_write(re, fd, bytes_of(data));
  co_return co_await std::move(n);
}

// Reads with `stop` until cancelled, then reads the rest without it: every byte must still arrive.
task<std::size_t> read_across_a_cancel(const mt_reactor &re, int fd, std::size_t expected,
                                       const mt_reactor::cancel_signal &stop, std::atomic<bool> &was_cancelled) {
  std::string buf(4096, '\0');
  std::size_t total = 0;
  while (total < expected) {
    auto n = was_cancelled.load() ? co_await io::async_read_some(re, fd, bytes_of(buf))
                                  : co_await io::async_read_some(re, fd, bytes_of(buf), stop);
    if (!n && n.error() == error::operation_canceled) {
      was_cancelled.store(true);
      continue;
    }
    const std::size_t got = co_await std::move(n);
    if (got == 0) {
      break;
    }
    total += got;
  }
  co_return total;
}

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

} // namespace

TEST(IoAsyncFdThreads, ManyStreamsOnAThreadPool) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up; values are checked present before they are "
                "dereferenced") {
    mt_reactor r;
    ASSERT_TRUE(r.open());
    constexpr int streams = 16;
    const std::string data(256U << 10U, 'z');
    std::vector<std::unique_ptr<pair_fds>> pairs;
    std::atomic<std::size_t> received{0};
    std::atomic<std::size_t> written{0};
    for (int i = 0; i < streams; ++i) {
      pairs.push_back(std::make_unique<pair_fds>());
      ASSERT_TRUE(io::spawn(r, read_exactly(r, pairs.back()->fds[0], data.size()),
                            [&received](result<std::size_t> &&v) noexcept { received += v ? v.value() : 0; }));
      ASSERT_TRUE(io::spawn(r, write_buffer(r, pairs.back()->fds[1], data),
                            [&written](result<std::size_t> &&v) noexcept { written += v ? v.value() : 0; }));
    }
    run_pool(r, 4);
    EXPECT_EQ(written.load(), streams * data.size());
    EXPECT_EQ(received.load(), streams * data.size());
  }
}

TEST(IoAsyncFdThreads, CancellingReadsLosesNoData) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up; values are checked present before they are "
                "dereferenced") {
    mt_reactor r;
    ASSERT_TRUE(r.open());
    constexpr std::size_t streams = 8;
    const std::string data(512U << 10U, 'q');
    mt_reactor::cancel_signal stop(r);
    std::vector<std::unique_ptr<pair_fds>> pairs;
    std::atomic<std::size_t> received{0};
    std::array<std::atomic<bool>, streams> cancelled{};
    for (std::size_t i = 0; i < streams; ++i) {
      pairs.push_back(std::make_unique<pair_fds>());
      ASSERT_TRUE(io::spawn(r, read_across_a_cancel(r, pairs.back()->fds[0], data.size(), stop, cancelled[i]),
                            [&received](result<std::size_t> &&v) noexcept { received += v ? v.value() : 0; }));
      ASSERT_TRUE(io::spawn(r, write_buffer(r, pairs.back()->fds[1], data)));
    }
    auto canceller_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
      auto canceller = s.spawn([&stop]() noexcept {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        stop.emit(); // lands in the middle of the transfers
      });
      ASSERT_TRUE(canceller.has_value());
      run_pool(r, 4);
    });
    ASSERT_TRUE(canceller_scope.has_value());
    EXPECT_EQ(received.load(), streams * data.size());
    int hit = 0;
    for (const auto &c : cancelled) {
      hit += c.load() ? 1 : 0;
    }
    RecordProperty("streams_cancelled_mid_transfer", hit); // informative: timing decides how many
  }
}

#endif // RELOCO_IO_PLATFORM

#endif // RELOCO_HAS_COROUTINES && RELOCO_IO_HAS_POSIX

// ---- wait_signal: the coroutine form of signal_set::async_wait ----

#include <reloco/io/signals.hpp>

#include <csignal>

#if RELOCO_HAS_COROUTINES && RELOCO_IO_HAS_POSIX && defined(RELOCO_IO_PLATFORM)

namespace {

using sig_reactor = reloco::io::basic_reactor<RELOCO_IO_PLATFORM>;

reloco::task<int> next_signal(reloco::io::signal_set<sig_reactor> &sigs) {
  auto s = co_await reloco::io::wait_signal(sigs);
  co_return co_await std::move(s);
}

reloco::task<void> signal_or_stop(reloco::io::signal_set<sig_reactor> &sigs, sig_reactor::cancel_signal &stop,
                                  reloco::error &got) {
  auto s = co_await reloco::io::wait_signal(sigs, stop);
  got = s ? reloco::error{} : s.error();
}

} // namespace

TEST(IoSignalsCoroutine, WaitSignal) {
  sig_reactor r;
  ASSERT_TRUE(r.open());
  reloco::io::signal_set<sig_reactor> sigs(r);
  ASSERT_TRUE(sigs.add(SIGUSR1));
  int got = 0;
  ASSERT_TRUE(
      reloco::io::spawn(r, next_signal(sigs), [&got](reloco::result<int> &&v) noexcept { got = v ? v.value() : -1; }));
  (void)r.poll();
  ASSERT_EQ(::raise(SIGUSR1), 0);
  EXPECT_TRUE(r.run());
  EXPECT_EQ(got, SIGUSR1);
}

TEST(IoSignalsCoroutine, WaitSignalCancelled) {
  sig_reactor r;
  ASSERT_TRUE(r.open());
  reloco::io::signal_set<sig_reactor> sigs(r);
  ASSERT_TRUE(sigs.add(SIGUSR1));
  sig_reactor::cancel_signal stop(r);
  reloco::error got = reloco::error{};
  ASSERT_TRUE(reloco::io::spawn(r, signal_or_stop(sigs, stop, got)));
  (void)r.poll();
  stop.emit();
  EXPECT_TRUE(r.run());
  EXPECT_EQ(got, reloco::error::operation_canceled);
}

#endif
