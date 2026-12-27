// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// stream.hpp and memory_stream.hpp, and buffered.hpp and copy.hpp on them. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/cell.hpp>
#include <reloco/io/buffered.hpp>
#include <reloco/io/copy.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/sockets.hpp>
#include <reloco/io/stream.hpp>
#include <reloco/lifetime.hpp>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

#include <atomic>
#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
namespace io = reloco::io;
using reactor = io::reactor;
using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;
using stream = io::memory_stream<reactor>;

static_assert(io::is_async_reader_v<stream> && io::is_async_writer_v<stream>);
static_assert(!io::is_async_reader_v<int> && !io::is_async_writer_v<reactor>);
#if RELOCO_IO_HAS_SOCKETS
using socket_type = reloco::net::tcp_stream;
static_assert(!io::is_async_reader_v<socket_type>);
static_assert(io::is_async_reader_v<io::socket_stream<reactor, socket_type>>);
static_assert(io::is_async_writer_v<io::socket_stream<reactor, socket_type>>);
#endif

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }
std::string text(string_view v) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    return std::string(v.begin(), v.end());
  }
}
[[maybe_unused]] std::string text(span<const std::byte> v) { return text(string_view::from_bytes(v)); }
span<const std::byte> view(const std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) {
  return span<const std::byte>(v.data(), v.size());
}
span<std::byte> room(std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) { return span<std::byte>(v.data(), v.size()); }
std::vector<std::byte> pattern(std::size_t size, unsigned seed) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    std::vector<std::byte> v(size);
    for (std::size_t i = 0; i < size; ++i) {
      v[i] = static_cast<std::byte>((i * 31 + (i >> 9U) + seed) & 0xFFU);
    }
    return v;
  }
}

class IoStreamTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(r.open());
    ASSERT_TRUE(pair.open(10));
  }
  reactor r;
  io::memory_stream_pair<reactor> pair{r};
};

TEST_F(IoStreamTest, ReadsAndWrites) {
  const stream a = pair.first();
  const stream b = pair.second();
  const test_cell<error> e{};
  stream::finish_operation finish(r);
  const auto sent = pattern(1000, 1); // a hundred times through the pipe
  const test_cell<std::vector<std::byte>> got(std::size_t{2000});
  const test_cell<std::size_t> n{0};
  io::stream_write_operation<stream> write(r);
  io::stream_read_operation<stream> read(r);
  io::stream_read_some_operation<stream> some(r);
  io::async_write(write, a, view(sent), [&](result<std::size_t> w) noexcept {
    EXPECT_TRUE(w && *w == 1000);
    io::async_finish(finish, a, [](result<void> ok) noexcept { EXPECT_TRUE(ok); });
  });
  io::async_read(read, b, room(*got), [&n](result<std::size_t> g) noexcept { *n = g ? *g : 0; });
  EXPECT_TRUE(read.busy());
  ASSERT_TRUE(r.run());
  ASSERT_EQ(*n, 1000U);
  got->resize(*n);
  EXPECT_TRUE(*got == sent);

  auto on_end = [&](result<std::size_t> g) noexcept {
    *e = error_of(g);
    *n = g ? *g : 999;
  };
  io::async_read_some(some, b, span<std::byte>(got->data(), 4), on_end); // still at the end
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*n, 0U);
  io::async_write(write, a, view(sent), on_end); // after its own end
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::broken_pipe);
  io::async_write(write, a, span<const std::byte>(), on_end); // nothing to write
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error{});
  EXPECT_EQ(*n, 0U);

  a.close(); // the other direction still worked until now
  io::async_write(write, b, view(sent), on_end);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::broken_pipe);
}

TEST_F(IoStreamTest, OpensAgainEmpty) {
  const test_cell<std::vector<std::byte>> got(std::size_t{10});
  {
    const stream to = pair.first();
    io::stream_write_operation<stream> write(r);
    io::async_write(write, to, string_view("unread").as_bytes(), [](result<std::size_t>) noexcept {});
    ASSERT_TRUE(r.run());
  }
  ASSERT_TRUE(pair.open(3));
  const stream to = pair.first();
  const stream from = pair.second();
  io::stream_write_operation<stream> write(r);
  io::stream_read_some_operation<stream> read(r);
  io::async_write(write, to, string_view("new").as_bytes(), [](result<std::size_t>) noexcept {});
  ASSERT_TRUE(r.run());
  io::async_read_some(read, from, room(*got), [&got](result<std::size_t> n) noexcept { got->resize(n ? *n : 0); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(text(view(*got)), "new");
}

TEST_F(IoStreamTest, CancelsAndDrops) {
  const stream a = pair.first();
  const stream b = pair.second();
  const test_cell<std::vector<std::byte>> buf(std::size_t{20});
  reactor::cancel_signal stop(r);
  const test_cell<error> e{};
  io::stream_read_operation<stream> read(r);
  auto on_end = [&e](result<std::size_t> g) noexcept { *e = error_of(g); };
  io::async_read(read, b, room(*buf), on_end, stop);
  ASSERT_TRUE(r.poll());
  EXPECT_EQ(*e, error{});
  stop.emit();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::operation_canceled);
  io::async_read(read, b, room(*buf), on_end, stop); // emitted before
  *e = error{};
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::operation_canceled);
  io::async_read(read, b, room(*buf), on_end);
  *e = error{};
  ASSERT_TRUE(r.poll());
  read.cancel();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::operation_canceled);
  {
    io::stream_read_operation<stream> dropped(r);
    io::async_read(dropped, b, room(*buf), [](result<std::size_t>) noexcept { ADD_FAILURE(); });
    ASSERT_TRUE(r.poll());
  }
  // It left the queue: the bytes go to the next one.
  io::stream_write_operation<stream> write(r);
  const test_cell<std::size_t> n{0};
  io::stream_read_some_operation<stream> some(r);
  io::async_write(write, a, string_view("abc").as_bytes(), [](result<std::size_t> w) noexcept { EXPECT_TRUE(w); });
  io::async_read_some(some, b, room(*buf), [&n](result<std::size_t> g) noexcept { *n = g ? *g : 0; });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*n, 3U);
}

TEST_F(IoStreamTest, Messages) {
  const stream a = pair.first();
  const stream b = pair.second();
  const test_cell in(io::read_buffer::try_create(64));
  const test_cell out(io::write_buffer::try_create(16));
  ASSERT_TRUE(*in && *out);
  const test_cell<io::stream_write_buffered_operation<stream>> write(r);
  const test_cell<io::stream_read_line_operation<stream>> read(r);
  io::async_write_buffered(*write, a, **out, string_view("one\r\nthe second line\nlast").as_bytes(),
                           [&](result<void> ok) noexcept {
                             EXPECT_TRUE(ok);
                             io::async_flush(*write, a, **out, [&](result<void> flushed) noexcept {
                               EXPECT_TRUE(flushed);
                               a.close();
                             });
                           });
  struct lines {
    const test_cell<io::stream_read_line_operation<stream>> &op;
    const stream &from;
    const test_cell<result<io::read_buffer>> &in;
    const test_cell<std::vector<std::string>> got{};
    reloco::cell<bool> ended{false};
    void next() const noexcept {
      io::async_read_line(*op, from, **in, [this](result<reloco::optional<string_view>> line) noexcept {
        ASSERT_TRUE(line);
        if (!line->has_value()) {
          ended.set(true);
          return;
        }
        got->push_back(text(**line));
        next();
      });
    }
  } all{read, b, in};
  all.next();
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(all.ended.get());
  EXPECT_EQ(*all.got, (std::vector<std::string>{"one", "the second line", "last"}));
}

#if RELOCO_IO_HAS_FD_OPS
TEST_F(IoStreamTest, CopiesBothWays) {
  io::memory_stream_pair<reactor> other(r);
  ASSERT_TRUE(other.open(33));
  const stream client = pair.first();
  const stream near_side = pair.second();
  const stream far_side = other.first();
  const stream server = other.second();
  std::vector<std::byte> up(7);
  std::vector<std::byte> down(50);
  const test_cell<reloco::optional<io::copy_totals>> totals{};
  io::copy_both_operation<reactor, stream> both(r);
  io::async_copy_both(both, near_side, far_side, room(up), room(down), [&](result<io::copy_totals> t) noexcept {
    ASSERT_TRUE(t);
    *totals = *t;
  });
  const auto question = pattern(500, 1);
  const auto answer = pattern(3000, 2);
  std::vector<std::byte> asked(500);
  const test_cell<std::vector<std::byte>> answered(std::size_t{4000});
  stream::finish_operation f1(r);
  io::stream_write_operation<stream> w1(r);
  io::stream_write_operation<stream> w2(r);
  const test_cell<std::size_t> n{0};
  io::stream_read_operation<stream> r1(r);
  io::stream_read_operation<stream> r2(r);
  io::async_write(w1, client, view(question),
                  [&](result<std::size_t>) noexcept { io::async_finish(f1, client, [](result<void>) noexcept {}); });
  io::async_read(r1, server, room(asked), [&](result<std::size_t> g) noexcept {
    EXPECT_TRUE(g && *g == 500);
    io::async_write(w2, server, view(answer), [&](result<std::size_t>) noexcept { server.close(); });
  });
  io::async_read(r2, client, room(*answered), [&](result<std::size_t> g) noexcept { *n = g ? *g : 0; });
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(asked == question);
  ASSERT_EQ(*n, 3000U);
  answered->resize(*n);
  EXPECT_TRUE(*answered == answer);
  ASSERT_TRUE(totals->has_value());
  EXPECT_EQ((*totals)->a_to_b, 500U);
  EXPECT_EQ((*totals)->b_to_a, 3000U);
}
#endif

#if RELOCO_IO_HAS_SOCKETS
std::pair<socket_type, socket_type> connected() {
  auto l = reloco::net::tcp_listener::bind({reloco::net::ipv4_address::loopback(), 0});
  EXPECT_TRUE(l);
  auto address = l->local_address();
  EXPECT_TRUE(address);
  auto near_end = socket_type::connect(*address);
  EXPECT_TRUE(near_end);
  auto far_end = l->accept();
  EXPECT_TRUE(far_end);
  EXPECT_TRUE(near_end->set_nonblocking(true) && far_end->stream.set_nonblocking(true));
  return {std::move(*near_end), std::move(far_end->stream)};
}

TEST_F(IoStreamTest, SocketsAndStreams) {
  const auto ends = connected();
  const stream a = pair.first();
  const stream b = pair.second();
  // The stream into the socket, and the socket, as a stream, into memory.
  std::vector<std::byte> buffer(100);
  const test_cell<std::uint64_t> copied{0};
  io::stream_copy_operation<reactor, stream, socket_type> copy(r);
  io::async_copy(copy, b, ends.first, room(buffer), [&](result<std::uint64_t> n) noexcept {
    *copied = n ? *n : 0;
    EXPECT_TRUE(ends.first.shutdown(reloco::net::shutdown_mode::write));
  });
  const io::socket_stream<reactor, socket_type> from(ends.second);
  const test_cell<std::vector<std::byte>> got(std::size_t{1000});
  const test_cell<std::size_t> n{0};
  io::stream_read_operation<io::socket_stream<reactor, socket_type>> read(r);
  io::async_read(read, from, room(*got), [&n](result<std::size_t> g) noexcept { *n = g ? *g : 0; });
  const auto sent = pattern(700, 3);
  io::stream_write_operation<stream> write(r);
  io::async_write(write, a, view(sent), [&a](result<std::size_t>) noexcept { a.close(); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*copied, 700U);
  ASSERT_EQ(*n, 700U);
  got->resize(*n);
  EXPECT_TRUE(*got == sent);
}
#endif

#if RELOCO_HAS_COROUTINES
// The same function for a stream and for a socket, with a cancel signal or without.
template <typename Reactor, typename Stream>
reloco::task<void> echo_lines(const Reactor &r, const Stream &peer,
                              reloco::optional<const typename Reactor::cancel_signal &> cancel) {
  auto in = io::read_buffer::try_create(4096);
  auto out = io::write_buffer::try_create(4096);
  EXPECT_TRUE(in && out);
  for (;;) {
    auto line = co_await io::async_read_line(r, peer, *in, cancel);
    if (!line) {
      EXPECT_TRUE(cancel.has_value());
      EXPECT_EQ(error_of(line), error::operation_canceled);
      co_return;
    }
    if (!line->has_value()) {
      break;
    }
    (void)co_await io::async_write_buffered(r, peer, *out, (**line).as_bytes());
    (void)co_await io::async_write_buffered(r, peer, *out, string_view(";").as_bytes());
  }
  auto flushed = co_await io::async_flush(r, peer, *out);
  EXPECT_TRUE(flushed);
}
template <typename Reactor, typename Stream>
reloco::task<void> ask(const Reactor &r, const Stream &peer, std::string &got) {
  auto n = co_await io::async_write(r, peer, string_view("ab\ncde\nf").as_bytes());
  EXPECT_TRUE(n);
  if constexpr (io::is_async_writer_v<Stream>) {
    auto ok = co_await io::async_finish(r, peer);
    EXPECT_TRUE(ok);
  } else {
    EXPECT_TRUE(peer.shutdown(reloco::net::shutdown_mode::write));
  }
  std::vector<std::byte> buf(9);
  n = co_await io::async_read(r, peer, room(buf));
  EXPECT_TRUE(n && *n == 9);
  got = text(view(buf));
}

TEST_F(IoStreamTest, OneFunctionForBoth) {
  const stream a = pair.first();
  const stream b = pair.second();
  std::string got;
  ASSERT_TRUE(io::spawn(r, echo_lines(r, a, reloco::nullopt)));
  ASSERT_TRUE(io::spawn(r, ask(r, b, got)));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, "ab;cde;f;");
#if RELOCO_IO_HAS_SOCKETS
  got.clear();
  const auto ends = connected();
  ASSERT_TRUE(io::spawn(r, echo_lines(r, ends.first, reloco::nullopt)));
  ASSERT_TRUE(io::spawn(r, ask(r, ends.second, got)));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, "ab;cde;f;");
  const reactor::cancel_signal stop(r);
  stop.emit();
  ASSERT_TRUE(io::spawn(r, echo_lines(r, a, stop)));
  ASSERT_TRUE(io::spawn(r, echo_lines(r, ends.first, stop)));
  ASSERT_TRUE(r.run());
#endif
}

using shared_stream = io::memory_stream<shared_reactor>;
reloco::task<void> produce(const shared_reactor &r, shared_stream to, unsigned seed) {
  const auto sent = pattern(20'000, seed);
  auto n = co_await io::async_write(r, to, view(sent));
  EXPECT_TRUE(n);
  auto ok = co_await io::async_finish(r, to);
  EXPECT_TRUE(ok);
}
reloco::task<void> consume(const shared_reactor &r, shared_stream from, unsigned seed, std::atomic<int> &good) {
  std::vector<std::byte> got(30'000);
  auto n = co_await io::async_read(r, from, room(got));
  EXPECT_TRUE(n);
  got.resize(*n);
  good += got == pattern(20'000, seed) ? 1 : 0;
}
TEST(IoStreamThreadsTest, ManyPairs) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    shared_reactor r;
    ASSERT_TRUE(r.open());
    std::atomic<int> good{0};
    std::vector<std::unique_ptr<io::memory_stream_pair<shared_reactor>>> pairs;
    for (unsigned i = 0; i < 16; ++i) {
      pairs.push_back(std::make_unique<io::memory_stream_pair<shared_reactor>>(r));
      ASSERT_TRUE(pairs[i]->open(100 + i));
      ASSERT_TRUE(io::spawn(r, produce(r, pairs[i]->first(), i)));
      ASSERT_TRUE(io::spawn(r, consume(r, pairs[i]->second(), i, good)));
      ASSERT_TRUE(io::spawn(r, produce(r, pairs[i]->second(), i + 100)));
      ASSERT_TRUE(io::spawn(r, consume(r, pairs[i]->first(), i + 100, good)));
    }
    with_threads([&](scoped_threads &threads) {
      for (int i = 0; i < 4; ++i) {
        threads.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
      }
    });
    EXPECT_EQ(good.load(), 32);
  }
}
#endif

} // namespace

#endif
