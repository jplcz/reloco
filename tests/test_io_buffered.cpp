// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// buffered.hpp, on the platform's default reactor. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/io/buffered.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/sockets.hpp>

#if RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM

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

#if RELOCO_IO_HAS_POSIX
using stream = reloco::posix::unix_stream;
auto make_pair() { return stream::make_pair(); }
#else
using stream = reloco::net::tcp_stream;
result<std::pair<stream, stream>> make_pair() {
  auto listener = reloco::net::tcp_listener::bind({reloco::net::ipv4_address::loopback(), 0});
  if (!listener) {
    return reloco::unexpected(listener.error());
  }
  auto at = listener->local_address();
  auto a = stream::connect(*at);
  if (!a) {
    return reloco::unexpected(a.error());
  }
  auto b = listener->accept();
  if (!b) {
    return reloco::unexpected(b.error());
  }
  return std::pair<stream, stream>(std::move(*a), std::move(b->stream));
}
#endif

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }
std::string text(string_view v) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    return std::string(v.begin(), v.end());
  }
}
std::string text(span<const std::byte> v) { return text(string_view::from_bytes(v)); }

io::read_buffer reader(std::size_t n) {
  auto b = io::read_buffer::try_create(n);
  EXPECT_TRUE(b);
  return std::move(*b);
}
io::write_buffer output(std::size_t n) {
  auto b = io::write_buffer::try_create(n);
  EXPECT_TRUE(b);
  return std::move(*b);
}

class IoBufferedTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(r.open());
    auto ends = make_pair();
    ASSERT_TRUE(ends);
    mine.emplace(std::move(ends->first));
    peer.emplace(std::move(ends->second));
    ASSERT_TRUE(mine->set_nonblocking(true) && peer->set_nonblocking(true));
  }
  void put(string_view bytes) const { ASSERT_TRUE(peer->write_all(bytes.as_bytes())); }
  void settle() const {
    for (int i = 0; i < 10; ++i) {
      ASSERT_TRUE(r.poll());
    }
  }
  /** Reads messages until something other than a message comes: "none" at the end, or the error. */
  template <typename Op, typename Start> std::vector<std::string> all(Op &op, Start start) const {
    struct outcome {
      std::vector<std::string> got{};
      bool more{true};
    };
    const std::shared_ptr<test_cell<outcome>> out = std::make_shared<test_cell<outcome>>(); // as long as op may use it
    const auto now = [&out]() -> outcome & {
      RELOCO_UNSAFE("made just above, and never null") { return **out; }
    };
    while (now().more) {
      start(op, [out](auto item) noexcept {
        RELOCO_UNSAFE("made by all(), and never null") {
          outcome &o = **out;
          if (!item) {
            o.got.push_back("error " + std::to_string(static_cast<int>(item.error())));
            o.more = false;
          } else if (!item->has_value()) {
            o.got.push_back("none");
            o.more = false;
          } else {
            o.got.push_back(text(**item));
          }
        }
      });
      EXPECT_TRUE(r.run());
    }
    return now().got;
  }

  reactor r;
  reloco::optional<stream> mine;
  reloco::optional<stream> peer;
};

std::string failed(error e) { return "error " + std::to_string(static_cast<int>(e)); }

TEST_F(IoBufferedTest, Lines) {
  put("one\r\n\ntwo\nlast");
  ASSERT_TRUE(peer->shutdown(reloco::net::shutdown_mode::write));
  const test_cell<io::read_buffer> in(
      reader(5)); // every line but the first fits only after the buffer has been moved up
  io::read_line_operation<reactor> op(r);
  const auto got = all(op, [&in, &from = *mine](auto &o, auto handler) { io::async_read_line(o, from, *in, handler); });
  EXPECT_EQ(got, (std::vector<std::string>{"one", "", "two", "last", "none"}));
}

TEST_F(IoBufferedTest, ALineThatDoesNotFit) {
  put("12345678\n");
  const test_cell<io::read_buffer> in(reader(8));
  io::read_line_operation<reactor> op(r);
  const auto start = [&in, &from = *mine](auto &o, auto handler) { io::async_read_line(o, from, *in, handler); };
  EXPECT_EQ(all(op, start), (std::vector<std::string>{failed(error::capacity_exceeded)}));
  EXPECT_EQ(text(in->buffered()), "12345678"); // untouched
}

TEST_F(IoBufferedTest, BytesArriveOneByOne) {
  auto in = reader(16);
  const test_cell<std::vector<std::string>> got{};
  io::read_until_operation<reactor> op(r);
  io::async_read_until(op, *mine, in, std::byte{';'}, [&got](auto item) noexcept { got->push_back(text(**item)); });
  for (const char c : std::string("ab;c")) {
    settle();
    EXPECT_TRUE(got->empty());
    put(string_view(&c, 1));
    if (c == ';') {
      settle();
      EXPECT_EQ(*got, (std::vector<std::string>{"ab"}));
      break;
    }
  }
}

TEST_F(IoBufferedTest, Frames) {
  using order = io::length_prefix::byte_order;
  for (const auto &format : {io::length_prefix(2), io::length_prefix(8, order::little), io::length_prefix(1)}) {
    auto out = output(64);
    const test_cell<io::read_buffer> in(reader(16));
    ASSERT_TRUE(out.append_frame(format, string_view("hello").as_bytes()));
    ASSERT_TRUE(out.append_frame(format, {}));
    ASSERT_TRUE(out.append_frame(format, string_view("12345678").as_bytes()));
    const test_cell<error> e{error::busy};
    io::write_buffered_operation<reactor> flush(r);
    io::async_flush(flush, *peer, out, [&e](result<void> v) noexcept { *e = error_of(v); });
    ASSERT_TRUE(r.run());
    EXPECT_EQ(*e, error{});
    EXPECT_TRUE(out.pending().empty());

    const test_cell<std::vector<std::string>> got{};
    io::read_frame_operation<reactor, io::length_prefix> op(r);
    for (int i = 0; i < 3; ++i) {
      io::async_read_frame(op, *mine, *in, format, [&got](auto item) noexcept { got->push_back(text(**item)); });
      ASSERT_TRUE(r.run());
    }
    EXPECT_EQ(*got, (std::vector<std::string>{"hello", "", "12345678"}));
  }
  EXPECT_EQ(error_of(output(1024).append_frame(io::length_prefix(1), span<const std::byte>(output(300).pending()))),
            error{});
}

TEST_F(IoBufferedTest, BadFrames) {
  const test_cell<io::read_buffer> in(reader(16));
  io::read_frame_operation<reactor, io::length_prefix> op(r);
  const auto start = [&in, &from = *mine](auto &o, auto handler) {
    io::async_read_frame(o, from, *in, io::length_prefix(1), handler);
  };
  put(string_view("\x10", 1)); // with the prefix, one more than the buffer holds
  EXPECT_EQ(all(op, start), (std::vector<std::string>{failed(error::message_too_large)}));
  in->consume(1);
  put(string_view("\x03", 1));
  put("ab");
  ASSERT_TRUE(peer->shutdown(reloco::net::shutdown_mode::write));
  EXPECT_EQ(all(op, start), (std::vector<std::string>{failed(error::out_of_bounds)}));

  reloco::array<std::byte, 8> number{};
  EXPECT_EQ(error_of(io::length_prefix(1).encode(256, number)), error::message_too_large);
  EXPECT_EQ(error_of(io::length_prefix(4, io::length_prefix::byte_order::big, 10).encode(11, number)),
            error::message_too_large);
  ASSERT_TRUE(io::length_prefix(3).encode(0x010203, number));
  EXPECT_EQ(number[0], std::byte{1});
  EXPECT_EQ(number[2], std::byte{3});
}

TEST_F(IoBufferedTest, FillAndExactReads) {
  const test_cell<io::read_buffer> in(reader(8));
  put("abcdefghijkl");
  const test_cell<std::string> got{};
  const test_cell<error> e{error::busy};
  io::fill_operation<reactor> fill(r);
  io::async_fill(fill, *mine, *in, 3, [&got](result<span<const std::byte>> v) noexcept { *got = text(*v); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*got, "abcdefgh");
  in->consume(1);
  std::string big(11, ' ');
  span<std::byte> room;
  RELOCO_UNSAFE("test code: the string's own bytes") {
    room = span<std::byte>(reinterpret_cast<std::byte *>(big.data()), big.size());
  }
  io::read_exact_operation<reactor> exact(r);
  io::async_read_exact(exact, *mine, *in, room, [&e](result<void> v) noexcept { *e = error_of(v); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error{});
  EXPECT_EQ(big, "bcdefghijkl");

  put("x");
  ASSERT_TRUE(peer->shutdown(reloco::net::shutdown_mode::write));
  io::async_read_exact(exact, *mine, *in, room.first(2), [&e](result<void> v) noexcept { *e = error_of(v); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::out_of_bounds);
  io::async_fill(fill, *mine, *in, 9, [&e](auto v) noexcept { *e = error_of(v); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::capacity_exceeded);
}

TEST_F(IoBufferedTest, CancellingAReadKeepsWhatWasRead) {
  const test_cell<io::read_buffer> in(reader(16));
  const test_cell<error> e{error::busy};
  const test_cell<std::string> got{};
  reactor::cancel_signal stop(r);
  io::read_line_operation<reactor> op(r);
  put("hal");
  io::async_read_line(op, *mine, *in, [&e](auto v) noexcept { *e = error_of(v); }, stop);
  settle();
  stop.emit();
  settle();
  EXPECT_EQ(*e, error::operation_canceled);
  put("f\n");
  io::async_read_line(op, *mine, *in, [&got](auto v) noexcept { *got = text(**v); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*got, "half");
}

TEST_F(IoBufferedTest, WritesMoreThanTheBufferOrTheSocketHolds) {
  std::string all;
  const test_cell<io::write_buffer> out(output(1000));
  const test_cell<error> e{};
  const test_cell<std::string> part{};
  io::write_buffered_operation<reactor> write(r);
  auto done = [&e](result<void> v) noexcept { *e = v ? *e : v.error(); };
  std::string received;
  auto drain = [&received, &from = *mine] {
    reloco::array<std::byte, 4096> buf{};
    while (auto n = from.read(buf)) {
      if (*n == 0) {
        break;
      }
      received += text(span<const std::byte>(buf).first(*n));
    }
  };
  for (std::size_t i = 0; i < 60; ++i) {
    part->assign(i * 397 % 1500 + (i == 30 ? 600000 : 0), static_cast<char>('a' + i % 26));
    all += *part;
    io::async_write_buffered(write, *peer, *out, string_view(*part).as_bytes(), done);
    while (write.busy()) {
      ASSERT_TRUE(r.poll());
      drain();
    }
  }
  io::async_flush(write, *peer, *out, done);
  ASSERT_TRUE(r.run());
  drain();
  EXPECT_EQ(*e, error{});
  EXPECT_TRUE(received == all);
}

#if RELOCO_HAS_COROUTINES

reloco::task<void> shout(const reactor &r, const stream &peer) {
  auto in = reader(64);
  auto out = output(64);
  for (;;) {
    auto line = co_await io::async_read_line(r, peer, in);
    if (!line || !line->has_value()) {
      break;
    }
    EXPECT_TRUE(co_await io::async_write_buffered(r, peer, out, (**line).as_bytes()));
    EXPECT_TRUE(co_await io::async_write_buffered(r, peer, out, string_view("!\n").as_bytes()));
    if (in.buffered().empty()) {
      EXPECT_TRUE(co_await io::async_flush(r, peer, out));
    }
  }
  EXPECT_TRUE(peer.shutdown(reloco::net::shutdown_mode::write));
}

TEST_F(IoBufferedTest, Coroutine) {
  ASSERT_TRUE(io::spawn(r, shout(r, *mine)));
  put("a\nbc\n");
  ASSERT_TRUE(peer->shutdown(reloco::net::shutdown_mode::write));
  ASSERT_TRUE(r.run());
  reloco::array<std::byte, 64> buf{};
  auto n = peer->read(buf);
  ASSERT_TRUE(n);
  EXPECT_EQ(text(span<const std::byte>(buf).first(*n)), "a!\nbc!\n");
}

#endif // RELOCO_HAS_COROUTINES

} // namespace

#endif // RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM
