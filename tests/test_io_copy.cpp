// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// copy.hpp, on the platform's default reactor. Built as C++17 and as C++20.

#include <gtest/gtest.h>

#include <reloco/io/copy.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/sockets.hpp>

#if RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM

#include <csignal>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !RELOCO_IO_HAS_POSIX
#include <io.h>
#endif

namespace {

using reloco::error;
using reloco::result;
using reloco::span;
namespace io = reloco::io;
namespace net = reloco::net;
using net::shutdown_mode;
using reactor = io::reactor;
using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }

struct link {
  net::tcp_stream outside; // blocking, for a thread of the test
  net::tcp_stream inside;  // for the reactor
};
link connected() {
  auto l = net::tcp_listener::bind(net::socket_address(net::ipv4_address::loopback(), 0));
  EXPECT_TRUE(l);
  auto address = l->local_address();
  EXPECT_TRUE(address);
  auto outside = net::tcp_stream::connect(*address);
  EXPECT_TRUE(outside);
  auto inside = l->accept();
  EXPECT_TRUE(inside);
  EXPECT_TRUE(inside->stream.set_nonblocking(true));
  return link{std::move(*outside), std::move(inside->stream)};
}

std::vector<std::byte> pattern(std::size_t size, unsigned seed) {
  std::vector<std::byte> v(size);
  for (std::size_t i = 0; i < size; ++i) {
    v[i] = static_cast<std::byte>((i * 31 + (i >> 9U) + seed) & 0xFFU);
  }
  return v;
}
void send_all(const net::tcp_stream &s, const std::vector<std::byte> &bytes) {
  EXPECT_TRUE(s.write_all(span<const std::byte>(bytes.data(), bytes.size())));
  EXPECT_TRUE(s.shutdown(shutdown_mode::write));
}
std::vector<std::byte> receive_all(const net::tcp_stream &s) {
  std::vector<std::byte> all;
  std::vector<std::byte> part(65536);
  for (;;) {
    auto n = s.read(span<std::byte>(part.data(), part.size()));
    EXPECT_TRUE(n);
    if (!n || *n == 0) {
      return all;
    }
    all.insert(all.end(), part.begin(), part.begin() + static_cast<std::ptrdiff_t>(*n));
  }
}

class IoCopyTest : public ::testing::Test {
protected:
  void SetUp() override {
#if RELOCO_IO_HAS_POSIX
    std::signal(SIGPIPE, SIG_IGN);
#endif
    ASSERT_TRUE(r.open());
  }
  reactor r;
};

TEST_F(IoCopyTest, ToTheEnd) {
  const link a = connected();
  link b = connected();
  const auto sent = pattern(3'000'000, 1);
  std::vector<std::byte> got;
  std::thread sender([&] { send_all(a.outside, sent); });
  std::thread receiver([&] { got = receive_all(b.outside); });
  std::vector<std::byte> buffer(10'000);
  io::copy_operation<reactor> copy(r);
  std::uint64_t n = 0;
  io::async_copy(copy, a.inside, b.inside, span<std::byte>(buffer.data(), buffer.size()),
                 [&](result<std::uint64_t> c) noexcept {
                   EXPECT_TRUE(c);
                   n = c ? *c : 0;
                   EXPECT_TRUE(b.inside.shutdown(shutdown_mode::write));
                 });
  EXPECT_TRUE(r.run());
  sender.join();
  receiver.join();
  EXPECT_EQ(n, sent.size());
  EXPECT_EQ(copy.copied(), sent.size());
  EXPECT_TRUE(got == sent);
}

TEST_F(IoCopyTest, CancelledAndRefused) {
  const link a = connected();
  const link b = connected();
  reloco::array<std::byte, 64> buffer{};
  io::copy_operation<reactor> copy(r);
  reactor::cancel_signal stop(r);
  error e{};
  auto on_end = [&e](result<std::uint64_t> c) noexcept { e = error_of(c); };
  ASSERT_TRUE(a.outside.write_all(reloco::string_view("abc").as_bytes()));
  io::async_copy(copy, a.inside, b.inside, buffer.as_span(), on_end, stop);
  ASSERT_TRUE(r.run_until(r.now() + reloco::duration::from_millis(50)));
  EXPECT_TRUE(copy.busy());
  EXPECT_EQ(copy.copied(), 3U);
  stop.emit();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(e, error::operation_canceled);
  EXPECT_EQ(copy.copied(), 3U);

  io::async_copy(copy, a.inside, b.inside, buffer.as_span(), on_end);
  copy.cancel();
  e = error{};
  ASSERT_TRUE(r.run());
  EXPECT_EQ(e, error::operation_canceled);

  io::async_copy(copy, a.inside, b.inside, span<std::byte>(), on_end);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(e, error::invalid_argument);

  { // destroyed while it copies
    io::copy_operation<reactor> dropped(r);
    io::async_copy(dropped, a.inside, b.inside, buffer.as_span(),
                   [](result<std::uint64_t>) noexcept { ADD_FAILURE(); });
    ASSERT_TRUE(r.poll());
  }
  ASSERT_TRUE(r.run());
}

#if RELOCO_IO_HAS_SPLICE

TEST_F(IoCopyTest, Splices) {
  const link a = connected();
  link b = connected();
  const auto sent = pattern(3'000'000, 2);
  std::vector<std::byte> got;
  std::thread sender([&] { send_all(a.outside, sent); });
  std::thread receiver([&] { got = receive_all(b.outside); });
  auto pipe = io::splice_pipe::create();
  ASSERT_TRUE(pipe);
  io::copy_operation<reactor, io::pipe_relay> copy(r);
  std::uint64_t n = 0;
  io::async_copy(copy, a.inside, b.inside, *pipe, [&](result<std::uint64_t> c) noexcept {
    EXPECT_TRUE(c);
    n = c ? *c : 0;
    EXPECT_TRUE(b.inside.shutdown(shutdown_mode::write));
  });
  EXPECT_TRUE(r.run());
  sender.join();
  receiver.join();
  EXPECT_EQ(n, sent.size());
  EXPECT_TRUE(got == sent);
  EXPECT_EQ(pipe->held(), 0U);
}

// Cancelled while the peer does not read: the bytes in the pipe are lost, and it says so.
TEST_F(IoCopyTest, ASplicePipeWithBytesLeftIsRefused) {
  const link a = connected();
  const link b = connected();
  ASSERT_TRUE(a.outside.set_nonblocking(true));
  auto pipe = io::splice_pipe::create();
  ASSERT_TRUE(pipe);
  io::copy_operation<reactor, io::pipe_relay> copy(r);
  error e{};
  auto on_end = [&e](result<std::uint64_t> c) noexcept { e = error_of(c); };
  io::async_copy(copy, a.inside, b.inside, *pipe, on_end);
  const auto much = pattern(1'000'000, 3);
  for (int idle = 0; idle < 5;) { // until everything between the two is full
    idle = a.outside.write(span<const std::byte>(much.data(), much.size())) ? 0 : idle + 1;
    ASSERT_TRUE(r.run_until(r.now() + reloco::duration::from_millis(10)));
  }
  copy.cancel();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(e, error::operation_canceled);
  EXPECT_GT(pipe->held(), 0U);
  io::async_copy(copy, a.inside, b.inside, *pipe, on_end);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(e, error::invalid_state);
}

#endif // RELOCO_IO_HAS_SPLICE

template <typename Reactor> void proxy(int threads) {
  Reactor r;
  ASSERT_TRUE(r.open());
  const link a = connected();
  const link b = connected();
  const auto up = pattern(700'000, 4);
  const auto down = pattern(1'500'000, 5);
  std::vector<std::byte> got_up;
  std::vector<std::byte> got_down;
  std::vector<std::thread> peers;
  peers.emplace_back([&] { send_all(a.outside, up); });
  peers.emplace_back([&] { got_down = receive_all(a.outside); });
  peers.emplace_back([&] { got_up = receive_all(b.outside); });
  peers.emplace_back([&] { send_all(b.outside, down); });
  std::vector<std::byte> one(8192);
  std::vector<std::byte> two(8192);
  using operation = io::copy_both_operation<Reactor, net::tcp_stream>;
  auto both = std::make_unique<operation>(r);
  io::copy_totals totals{};
  io::async_copy_both(*both, a.inside, b.inside, span<std::byte>(one.data(), one.size()),
                      span<std::byte>(two.data(), two.size()), [&](result<io::copy_totals> t) noexcept {
                        EXPECT_TRUE(t);
                        totals = t ? *t : io::copy_totals{};
                        both.reset();
                      });
  std::vector<std::thread> runners;
  for (int i = 1; i < threads; ++i) {
    runners.emplace_back([&r] { EXPECT_TRUE(r.run()); });
  }
  EXPECT_TRUE(r.run());
  for (auto &t : runners) {
    t.join();
  }
  for (auto &t : peers) {
    t.join();
  }
  EXPECT_EQ(totals.a_to_b, up.size());
  EXPECT_EQ(totals.b_to_a, down.size());
  EXPECT_TRUE(got_up == up);
  EXPECT_TRUE(got_down == down);
}
TEST(IoCopyThreadsTest, BothWays) { proxy<reactor>(1); }
TEST(IoCopyThreadsTest, BothWaysOnManyThreads) { proxy<shared_reactor>(4); }

TEST_F(IoCopyTest, BothWaysCancelled) {
  const link a = connected();
  const link b = connected();
  reloco::array<std::byte, 64> one{};
  reloco::array<std::byte, 64> two{};
  io::copy_both_operation<reactor, net::tcp_stream> both(r);
  reactor::cancel_signal stop(r);
  int ends = 0;
  io::async_copy_both(
      both, a.inside, b.inside, one.as_span(), two.as_span(),
      [&ends](result<io::copy_totals> t) noexcept {
        EXPECT_EQ(error_of(t), error::operation_canceled);
        ++ends;
      },
      stop);
  ASSERT_TRUE(a.outside.shutdown(shutdown_mode::write)); // one direction ends, the other goes on
  ASSERT_TRUE(r.run_until(r.now() + reloco::duration::from_millis(50)));
  EXPECT_EQ(ends, 0);
  EXPECT_EQ(receive_all(b.outside).size(), 0U); // and b was told
  stop.emit();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(ends, 1);
}

/** A temporary file with @p bytes in it. */
class file {
public:
  explicit file(const std::vector<std::byte> &bytes) : f_(std::tmpfile()) {
    EXPECT_NE(f_, nullptr);
    EXPECT_EQ(std::fwrite(bytes.data(), 1, bytes.size(), f_), bytes.size());
    std::fflush(f_);
  }
  ~file() { std::fclose(f_); }
  file(const file &) = delete;
  file &operator=(const file &) = delete;
#if RELOCO_IO_HAS_POSIX
  [[nodiscard]] int get() const { return fileno(f_); }
#else
  [[nodiscard]] HANDLE get() const { return reinterpret_cast<HANDLE>(::_get_osfhandle(::_fileno(f_))); }
#endif

  /** @brief Moves the file's own position. */
  void seek(long to) const { EXPECT_EQ(std::fseek(f_, to, SEEK_SET), 0); }

private:
  std::FILE *f_;
};
io::file_arg arg(const file &f) { return f.get(); }

TEST_F(IoCopyTest, SendsPartOfAFile) {
  const auto all = pattern(2'000'000, 6);
  const file f(all);
  struct part {
    std::uint64_t offset;
    std::uint64_t length;
    std::size_t expected;
    long position; // the file's own, which does not matter
  };
  for (const part p : {part{0, 2'000'000, 2'000'000, 2'000'000}, part{0, 1'000, 1'000, 0}, part{0, 1'000, 1'000, 777},
                       part{12'345, 1'000'000, 1'000'000, 0}, part{1'999'990, 500, 10, 5}, part{3'000'000, 5, 0, 0},
                       part{0, 0, 0, 0}}) {
    SCOPED_TRACE(::testing::Message() << p.length << " from " << p.offset << ", position " << p.position);
    f.seek(p.position);
    link a = connected();
    std::vector<std::byte> got;
    std::thread receiver([&] { got = receive_all(a.outside); });
    io::send_file_operation<reactor> send(r);
    std::uint64_t n = 99;
    io::async_send_file(send, a.inside, arg(f), p.offset, p.length, [&](result<std::uint64_t> s) noexcept {
      EXPECT_TRUE(s) << (s ? "" : reloco::error_name(s.error()));
      n = s ? *s : 99;
      EXPECT_TRUE(a.inside.shutdown(shutdown_mode::write));
    });
    EXPECT_TRUE(r.run());
    receiver.join();
    EXPECT_EQ(n, p.expected);
    const auto from = all.begin() + static_cast<std::ptrdiff_t>(p.expected == 0 ? 0 : p.offset);
    EXPECT_TRUE(got == std::vector<std::byte>(from, from + static_cast<std::ptrdiff_t>(p.expected)));
  }
}

#if RELOCO_HAS_COROUTINES

reloco::task<void> relay(const reactor &r, const link &a, const link &b, io::file_arg f, std::uint64_t size) {
  reloco::array<std::byte, 512> one{};
  reloco::array<std::byte, 512> two{};
  auto sent = co_await io::async_send_file(r, a.inside, f, 0, size);
  EXPECT_TRUE(sent);
  EXPECT_EQ(*sent, size);
  auto totals = co_await io::async_copy_both(r, a.inside, b.inside, one.as_span(), two.as_span());
  EXPECT_TRUE(totals);
  EXPECT_EQ(totals->a_to_b, 5U);
  EXPECT_EQ(totals->b_to_a, 3U);
  auto rest = co_await io::async_copy(r, a.inside, b.inside, one.as_span()); // both have ended already
  EXPECT_TRUE(rest);
  EXPECT_EQ(*rest, 0U);
}

TEST_F(IoCopyTest, Coroutines) {
  const link a = connected();
  const link b = connected();
  const auto content = pattern(100, 7);
  const file f(content);
  send_all(a.outside, pattern(5, 8));
  send_all(b.outside, pattern(3, 9));
  ASSERT_TRUE(io::spawn(r, relay(r, a, b, arg(f), content.size())));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(receive_all(a.outside).size(), content.size() + 3);
  EXPECT_EQ(receive_all(b.outside).size(), 5U);
}

#endif // RELOCO_HAS_COROUTINES

} // namespace

#endif // RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM
