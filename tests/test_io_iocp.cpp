// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// iocp_platform and op.hpp on it.

#include <gtest/gtest.h>

#include <reloco/io/handle_wait.hpp>
#include <reloco/io/iocp_platform.hpp>
#include <reloco/io/op.hpp>

#if RELOCO_IO_HAS_IOCP && RELOCO_HAS_COROUTINES

#include <atomic>
#include <chrono>
#include <cstdio>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <io.h>

namespace {

using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::task;
namespace io = reloco::io;
using request = io::iocp_request;
using reactor = io::basic_reactor<io::iocp_platform>;
using shared_reactor = io::basic_reactor<io::iocp_platform, io::multi_threaded>;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }

reloco::span<std::byte> bytes_of(std::string &s) {
  RELOCO_UNSAFE("a string's characters are its size() bytes") {
    return {reinterpret_cast<std::byte *>(s.data()), s.size()};
  }
}
reloco::span<const std::byte> bytes_of(const std::string &s) {
  RELOCO_UNSAFE("a string's characters are its size() bytes") {
    return {reinterpret_cast<const std::byte *>(s.data()), s.size()};
  }
}

struct winsock {
  winsock() {
    WSADATA data{};
    RELOCO_UNSAFE("data is a live local the call fills") { EXPECT_EQ(::WSAStartup(MAKEWORD(2, 2), &data), 0); }
  }
  ~winsock() { (void)::WSACleanup(); }
  winsock(const winsock &) = delete;
  winsock &operator=(const winsock &) = delete;
};

SOCKET listen_on_loopback(sockaddr_in &at) {
  RELOCO_UNSAFE("at is a live address of the size given") {
    const SOCKET s = ::socket(AF_INET, SOCK_STREAM, 0);
    EXPECT_NE(s, INVALID_SOCKET);
    at = {};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof(at);
    EXPECT_EQ(::bind(s, reinterpret_cast<const sockaddr *>(&at), sizeof(at)), 0);
    EXPECT_EQ(::listen(s, 4), 0);
    EXPECT_EQ(::getsockname(s, reinterpret_cast<sockaddr *>(&at), &len), 0);
    return s;
  }
}

/** Two connected sockets, made without the reactor. */
struct socket_pair {
  SOCKET a{INVALID_SOCKET};
  SOCKET b{INVALID_SOCKET};
  socket_pair() {
    sockaddr_in at{};
    const SOCKET l = listen_on_loopback(at);
    RELOCO_UNSAFE("at is a live address of the size given") {
      b = ::socket(AF_INET, SOCK_STREAM, 0);
      EXPECT_EQ(::connect(b, reinterpret_cast<const sockaddr *>(&at), sizeof(at)), 0);
      a = ::accept(l, nullptr, nullptr);
    }
    EXPECT_NE(a, INVALID_SOCKET);
    ::closesocket(l);
  }
  ~socket_pair() {
    ::closesocket(a);
    ::closesocket(b);
  }
  socket_pair(const socket_pair &) = delete;
  socket_pair &operator=(const socket_pair &) = delete;
  void put(const std::string &text) const {
    RELOCO_UNSAFE("text holds the bytes given") {
      EXPECT_EQ(::send(b, text.data(), static_cast<int>(text.size()), 0), static_cast<int>(text.size()));
    }
  }
};

class IoIocpTest : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  winsock ws;
  reactor r;
};

} // namespace

TEST_F(IoIocpTest, TimersAndPosts) {
  std::string log;
  reactor::timer t;
  t.on_expiry([&log]() noexcept { log += 't'; });
  reactor::completion c(r);
  c.on_run([&log]() noexcept { log += 'c'; });
  const auto t0 = r.now();
  t.start_after(r, duration::from_millis(30));
  c.post();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(log, "ct");
  EXPECT_GE((r.now() - t0).as_millis(), 29U);
}

namespace {

task<void> copy_through_file(const reactor &r, HANDLE h, std::string &back) {
  const std::string text = "hello, port";
  auto w = co_await io::submit(r, request::write(h, bytes_of(text), 100));
  EXPECT_EQ(co_await std::move(w), text.size());
  auto n = co_await io::submit(r, request::read(h, bytes_of(back), 100));
  back.resize(co_await std::move(n));
  std::string more(8, ' ');
  auto end = co_await io::submit(r, request::read(h, bytes_of(more), 4096));
  EXPECT_EQ(co_await std::move(end), 0U);
}

task<void> serve_one(const reactor &r, SOCKET listener, std::string &got) {
  auto c = co_await io::submit(r, request::accept(listener));
  const auto s = static_cast<SOCKET>(co_await std::move(c));
  auto n = co_await io::submit(r, request::recv(s, bytes_of(got)));
  got.resize(co_await std::move(n));
  std::string more(4, ' ');
  auto end = co_await io::submit(r, request::recv(s, bytes_of(more))); // the peer shut its side down
  EXPECT_EQ(co_await std::move(end), 0U);
  ::closesocket(s);
}

task<void> call_one(const reactor &r, sockaddr_in at) {
  const SOCKET s = ::socket(AF_INET, SOCK_STREAM, 0);
  auto c = co_await io::submit(r, request::connect(s, at));
  co_await std::move(c);
  const std::string text = "ping";
  auto n = co_await io::submit(r, request::send(s, bytes_of(text)));
  EXPECT_EQ(co_await std::move(n), 4U);
  EXPECT_EQ(::shutdown(s, SD_SEND), 0); // needs SO_UPDATE_CONNECT_CONTEXT
  ::closesocket(s);
}

} // namespace

TEST_F(IoIocpTest, File) {
  RELOCO_UNSAFE("the paths are arrays of the sizes given, and h is closed once, after the last request") {
    char dir[MAX_PATH] = {};
    char path[MAX_PATH] = {};
    ASSERT_NE(::GetTempPathA(MAX_PATH, dir), 0U);
    ASSERT_NE(::GetTempFileNameA(dir, "rlc", 0, path), 0U);
    const HANDLE h = ::CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_FLAG_OVERLAPPED | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    ASSERT_NE(h, INVALID_HANDLE_VALUE);
    std::string back(64, ' ');
    error got = error::busy;
    ASSERT_TRUE(io::spawn(r, copy_through_file(r, h, back), [&got](result<void> v) noexcept { got = error_of(v); }));
    ASSERT_TRUE(r.run());
    ::CloseHandle(h);
    EXPECT_EQ(got, error{});
    EXPECT_EQ(back, "hello, port");
  }
}

TEST_F(IoIocpTest, AcceptConnectSendReceive) {
  sockaddr_in at{};
  const SOCKET listener = listen_on_loopback(at);
  std::string got(32, ' ');
  int ok = 0;
  const auto count = [&ok](result<void> v) noexcept { ok += v ? 1 : 0; };
  ASSERT_TRUE(io::spawn(r, serve_one(r, listener, got), count));
  ASSERT_TRUE(io::spawn(r, call_one(r, at), count));
  ASSERT_TRUE(r.run());
  ::closesocket(listener);
  EXPECT_EQ(ok, 2);
  EXPECT_EQ(got, "ping");
}

TEST_F(IoIocpTest, TransmitsAsMuchAsAsked) {
  const socket_pair p;
  std::FILE *const f = std::tmpfile();
  ASSERT_NE(f, nullptr);
  EXPECT_GE(std::fputs("abc", f), 0);
  EXPECT_EQ(std::fflush(f), 0);
  const HANDLE h = reinterpret_cast<HANDLE>(::_get_osfhandle(::_fileno(f)));
  for (const std::size_t count : {std::size_t{0}, std::size_t{2}}) { // TransmitFile takes 0 for the whole file
    io::io_op<reactor> op(r);
    std::size_t n = 99;
    op.start(request::transmit(p.a, h, 0, count), [&n](result<std::size_t> v) noexcept { n = v.value_or(98); });
    EXPECT_TRUE(r.run());
    EXPECT_EQ(n, count);
  }
  std::string got(8, '\0');
  RELOCO_UNSAFE("recv writes at most got.size() bytes into got") {
    EXPECT_EQ(::recv(p.b, got.data(), static_cast<int>(got.size()), 0), 2);
  }
  EXPECT_EQ(got.substr(0, 2), "ab");
  std::fclose(f);
}

TEST_F(IoIocpTest, CancelTakesTheBufferBack) {
  const socket_pair p;
  int runs = 0;
  error got{};
  const auto on_end = [&](result<std::size_t> n) noexcept {
    ++runs;
    got = error_of(n);
  };
  {
    std::string buf(16, '.');
    io::io_op<reactor> op(r);
    op.start(request::recv(p.a, bytes_of(buf)), on_end);
    (void)r.poll();
    op.cancel();
    EXPECT_EQ(runs, 0);
    ASSERT_TRUE(r.run());
    EXPECT_EQ(runs, 1);
    EXPECT_EQ(got, error::operation_canceled);
    op.start(request::recv(p.a, bytes_of(buf)), on_end);
    (void)r.poll();
  } // destroyed in the kernel: no handler
  p.put("late");
  (void)r.poll();
  EXPECT_EQ(runs, 1);
  std::string buf(8, ' ');
  std::size_t n = 0;
  io::io_op<reactor> op(r);
  op.start(request::recv(p.a, bytes_of(buf)), [&n](result<std::size_t> v) noexcept { n = v ? v.value() : 0; });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(n, 4U);
}

TEST_F(IoIocpTest, ErrorsArriveAsOutcomes) {
  std::string buf(4, ' ');
  error got{};
  io::io_op<reactor> op(r);
  const SOCKET s = ::socket(AF_INET, SOCK_STREAM, 0);
  op.start(request::recv(s, bytes_of(buf)), [&got](result<std::size_t> n) noexcept { got = error_of(n); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, error::not_connected);
  ::closesocket(s);
}

TEST(IoIocpThreads, StartAndCancelFromManyThreads) {
  RELOCO_UNSAFE("test code: everything outlives the threads, which are joined below") {
    const winsock ws;
    shared_reactor r;
    ASSERT_TRUE(r.open());
    std::optional<shared_reactor::work_guard> guard(std::in_place, r);
    std::vector<std::thread> runners;
    for (int i = 0; i < 3; ++i) {
      runners.emplace_back([&r]() noexcept { EXPECT_TRUE(r.run()); });
    }
    std::atomic<int> ended{0};
    std::vector<std::thread> users;
    constexpr int rounds = 100;
    for (int u = 0; u < 3; ++u) {
      users.emplace_back([&r, &ended, u]() noexcept {
        const socket_pair p;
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
          } else {
            op.cancel();
          }
          while (!done) {
            std::this_thread::yield();
          }
        }
      });
    }
    for (auto &t : users) {
      t.join();
    }
    guard.reset();
    r.stop();
    for (auto &t : runners) {
      t.join();
    }
    EXPECT_EQ(ended, 3 * rounds);
  }
}

namespace {

struct event_handle {
  HANDLE h{nullptr};
  event_handle() {
    RELOCO_UNSAFE("makes an auto-reset event of its own") { h = ::CreateEventW(nullptr, FALSE, FALSE, nullptr); }
    EXPECT_NE(h, nullptr);
  }
  ~event_handle() {
    RELOCO_UNSAFE("h is this object's, closed once") { (void)::CloseHandle(h); }
  }
  event_handle(const event_handle &) = delete;
  event_handle &operator=(const event_handle &) = delete;
  void set() const {
    RELOCO_UNSAFE("h is open") { EXPECT_NE(::SetEvent(h), FALSE); }
  }
  [[nodiscard]] bool take() const {
    RELOCO_UNSAFE("h is open") { return ::WaitForSingleObject(h, 0) == WAIT_OBJECT_0; }
  }
};

/** Wine's thread pool can take a signal and then forget the wait. */
bool on_wine() {
  RELOCO_UNSAFE("ntdll is always loaded, and the names are literals") {
    const HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    return ntdll != nullptr && ::GetProcAddress(ntdll, "wine_get_version") != nullptr;
  }
}

task<void> wait_twice(const reactor &r, HANDLE h, const reactor::cancel_signal &stop, std::vector<error> &got) {
  auto a = co_await io::wait_handle(r, h);
  got.push_back(error_of(a));
  auto b = co_await io::wait_handle(r, h, stop);
  got.push_back(error_of(b));
}

} // namespace

TEST(IoHandleWaitTest, SignaledBeforeAndDuringTheWait) {
  reactor r;
  ASSERT_TRUE(r.open());
  const event_handle e;
  io::handle_waiter<reactor> w(r);
  int signaled = 0;
  const auto count = [&signaled](result<void> v) noexcept { signaled += v ? 1 : 100; };
  e.set();
  w.start(e.h, count);
  EXPECT_TRUE(w.busy());
  ASSERT_TRUE(r.run());
  EXPECT_EQ(signaled, 1);
  EXPECT_FALSE(w.busy());
  w.start(e.h, count);
  std::thread t([&e] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    e.set();
  });
  ASSERT_TRUE(r.run());
  t.join();
  EXPECT_EQ(signaled, 2);
  EXPECT_FALSE(e.take()); // the wait took the signal
}

TEST(IoHandleWaitTest, CancelLeavesTheSignal) {
  reactor r;
  ASSERT_TRUE(r.open());
  const event_handle e;
  io::handle_waiter<reactor> w(r);
  error got{};
  w.start(e.h, [&got](result<void> v) noexcept { got = error_of(v); });
  w.cancel();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, error::operation_canceled);
  e.set();
  EXPECT_TRUE(e.take());
}

TEST(IoHandleWaitTest, CancelledWhileItIsSignaled) {
  reactor r;
  ASSERT_TRUE(r.open());
  const event_handle e;
  for (int i = 0; i < 200; ++i) {
    io::handle_waiter<reactor> w(r);
    std::optional<error> got;
    w.start(e.h, [&got](result<void> v) noexcept { got = error_of(v); });
    std::thread t([&e] { e.set(); });
    w.cancel();
    ASSERT_TRUE(r.run());
    t.join();
    ASSERT_TRUE(got.has_value());
    const bool left = e.take();
    if (*got == error{}) {
      EXPECT_FALSE(left) << i; // the wait took it
    } else {
      EXPECT_EQ(*got, error::operation_canceled) << i;
      EXPECT_TRUE(left || on_wine()) << i;
    }
  }
}

TEST(IoHandleWaitTest, DestroyedWhileWaiting) {
  reactor r;
  ASSERT_TRUE(r.open());
  const event_handle e;
  bool handled = false;
  {
    io::handle_waiter<reactor> w(r);
    w.start(e.h, [&handled](result<void>) noexcept { handled = true; });
    e.set();
  }
  ASSERT_TRUE(r.run());
  EXPECT_FALSE(handled);
}

TEST(IoHandleWaitTest, Coroutine) {
  reactor r;
  ASSERT_TRUE(r.open());
  const event_handle e;
  reactor::cancel_signal stop(r);
  std::vector<error> got;
  e.set();
  ASSERT_TRUE(io::spawn(r, wait_twice(r, e.h, stop, got)));
  std::thread t([&stop] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    (void)stop.emit();
  });
  ASSERT_TRUE(r.run());
  t.join();
  EXPECT_EQ(got, (std::vector<error>{error{}, error::operation_canceled}));
}

#endif // RELOCO_IO_HAS_IOCP && RELOCO_HAS_COROUTINES
