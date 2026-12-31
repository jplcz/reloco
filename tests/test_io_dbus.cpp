// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/dbus.hpp, with a bus that the test plays at the other end of a memory stream.

#include <reloco/io/platform.hpp>
#include <reloco/io/reactor.hpp>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

#include "run_ready.hpp"
#include "test_cell.hpp"

#include <reloco/dbus.hpp>
#include <reloco/duration.hpp>
#include <reloco/error.hpp>
#include <reloco/io/dbus.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>

#include <cstddef>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

namespace io = reloco::io;
namespace dbus = reloco::dbus;
using dbus::message_type;
using reloco::duration;
using reloco::error;
using reloco::span;
using reloco::string_view;
using reactor = io::reactor;
using stream_type = io::memory_stream<reactor>;
using bytes = std::vector<std::byte>;
using answer = reloco::result<dbus::message>;

bytes to_bytes(span<const std::byte> s) {
  bytes b;
  for (const std::byte v : s) {
    b.push_back(v);
  }
  return b;
}

/** @brief The other end: reads all that is sent, and answers `Hello`. */
class fake_bus {
public:
  fake_bus(const reactor &r RELOCO_LIFETIMEBOUND, const stream_type &s RELOCO_LIFETIMEBOUND)
      : r_(r), stream_(s), room_(4096) {}

  void welcome() {
    say_text("DATA\r\nOK 12\r\n");
    take();
    ASSERT_GT(got.size(), login_size);
    got = to_bytes(span<const std::byte>(got).subspan(login_size));
    const auto hello = next();
    ASSERT_EQ(hello, "Hello");
    say(reply(serial, "s"), ":1.5");
  }
  template <typename... T> void say(const dbus::head &h, const T &...values) {
    bytes room(1000);
    dbus::message_writer w(room, h, ++said_);
    w.add(values...);
    const auto b = w.finish();
    ASSERT_TRUE(b);
    say_raw(*b);
  }
  void say_text(string_view s) { say_raw(s.as_bytes()); }

  /** @brief The method, signal or error of the next message; its number is in `serial`. */
  std::string next() {
    take();
    if (got.empty()) {
      return "nothing";
    }
    const auto size = dbus::message_size(got);
    if (!size || *size > got.size()) {
      return "a part";
    }
    std::string name;
    {
      const auto m = dbus::read_message(span<const std::byte>(got).first(*size));
      if (!m) {
        return "bad";
      }
      serial = m->serial;
      reply_serial = m->reply_serial;
      for (const char c : m->type == message_type::error ? m->error_name : m->member) {
        name.push_back(c);
      }
    }
    got = to_bytes(span<const std::byte>(got).subspan(*size));
    return name;
  }
  static dbus::head reply(std::uint32_t to, string_view signature RELOCO_LIFETIMEBOUND) {
    dbus::head h;
    h.type = message_type::method_return;
    h.reply_serial = to;
    h.signature = signature;
    return h;
  }
  void hang_up() {
    stream_type::finish_operation op(r_);
    stream_.start_finish(op, [](reloco::result<void>) noexcept {}, reloco::nullopt);
    wait();
  }
  void wait() const { ASSERT_TRUE(run_ready(r_, duration::from_millis(0))); }

  std::uint32_t serial{0};
  std::uint32_t reply_serial{0};
  bytes got{};

private:
  static constexpr std::size_t login_size = 29;

  void say_raw(span<const std::byte> b) {
    while (!b.empty()) {
      reloco::optional<reloco::result<std::size_t>> done;
      {
        stream_type::write_operation op(r_);
        stream_.start_write(op, b, [&done](reloco::result<std::size_t> n) noexcept { done = n; }, reloco::nullopt);
        wait();
      }
      ASSERT_TRUE(done.has_value() && *done);
      b = b.subspan(**done);
    }
    wait();
  }
  void take() {
    for (;;) {
      reloco::optional<reloco::result<std::size_t>> done;
      {
        stream_type::read_operation op(r_);
        stream_.start_read(op, room_, [&done](reloco::result<std::size_t> n) noexcept { done = n; }, reloco::nullopt);
        wait();
      }
      if (!done.has_value() || !*done || **done == 0) {
        return;
      }
      for (const std::byte b : span<const std::byte>(room_).first(**done)) {
        got.push_back(b);
      }
    }
  }

  const reactor &r_;
  const stream_type &stream_;
  bytes room_;
  std::uint32_t said_{0};
};

std::uint32_t number_in(const answer &a) {
  std::uint32_t n = 0;
  return a && a->read(n) ? n : 0;
}
const dbus::head count = dbus::call("org.example.Lamp", "/", "org.example.Lamp", "Count", "s");

class IoDbus : public ::testing::TestWithParam<std::size_t> {};
INSTANTIATE_TEST_SUITE_P(BytesOnTheWay, IoDbus, ::testing::Values(7, 65536));

TEST_P(IoDbus, CallsAndSignals) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(GetParam()));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  bytes in(1000);
  bytes out(1000);
  const test_cell<int> changes{0};
  const test_cell<reloco::optional<error>> ended{};
  const test_cell<std::uint32_t> first{0};
  const test_cell<std::uint32_t> second{0};
  dbus::client client(in, out);
  io::dbus_connection<stream_type> bus(r, here, client);
  fake_bus other(r, there);
  bus.on_message([&changes](const dbus::message &m) noexcept {
    std::uint32_t n = 0;
    if (m.is_signal("org.example.Lamp", "Changed") && m.read(n)) {
      *changes += static_cast<int>(n);
    }
  });
  bus.on_end([&ended](error e) noexcept { *ended = e; });
  ASSERT_TRUE(bus.start());

  // Two calls before anything came, whose answers come in the other order.
  io::dbus_call<stream_type> one(r);
  io::dbus_call<stream_type> two(r);
  ASSERT_TRUE(bus.start_call(one, [&first](const answer &a) noexcept { *first = number_in(a); }, count, "a"));
  ASSERT_TRUE(bus.start_call(two, [&second](const answer &a) noexcept { *second = number_in(a); }, count, "b"));
  other.welcome();
  EXPECT_EQ(bus.name(), ":1.5");
  ASSERT_EQ(other.next(), "Count");
  const std::uint32_t asked = other.serial;
  ASSERT_EQ(other.next(), "Count");
  other.say(fake_bus::reply(other.serial, "u"), 2U);
  EXPECT_EQ(*second, 2U);
  EXPECT_EQ(*first, 0U);
  EXPECT_TRUE(one.waits());
  other.say(dbus::signal_of("/", "org.example.Lamp", "Changed", "u"), 5U);
  other.say(dbus::signal_of("/", "org.example.Lamp", "Changed", "u"), 6U);
  EXPECT_EQ(*changes, 11);
  other.say(fake_bus::reply(asked, "u"), 1U);
  EXPECT_EQ(*first, 1U);

  // An answer to a call that was taken back is nobody's.
  {
    io::dbus_call<stream_type> gone(r);
    ASSERT_TRUE(bus.start_call(gone, [](const answer &) noexcept { ADD_FAILURE(); }, count, "c"));
  }
  ASSERT_EQ(other.next(), "Count");
  other.say(fake_bus::reply(other.serial, "u"), 3U);

  // The end is told to who waits first.
  *first = 7;
  ASSERT_TRUE(bus.start_call(
      one, [&first, &ended](const answer &a) noexcept { *first = a || ended->has_value() ? 0U : 9U; }, count, "a"));
  other.hang_up();
  EXPECT_EQ(*first, 9U);
  EXPECT_EQ(*ended, error::connection_reset);
  EXPECT_FALSE(bus.send(count, "d"));
}

TEST(IoDbusCalls, UnknownOnesAreRefused) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(4096));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  bytes in(1000);
  bytes out(1000);
  dbus::client client(in, out);
  io::dbus_connection<stream_type> bus(r, here, client);
  fake_bus other(r, there);
  ASSERT_TRUE(bus.start());
  other.welcome();
  other.say(dbus::call(":1.5", "/", "a.b", "C"));
  EXPECT_EQ(other.next(), "org.freedesktop.DBus.Error.UnknownMethod");
  EXPECT_EQ(other.reply_serial, 2U);
}
TEST(IoDbusCalls, NobodyAnswers) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(4096));
  const stream_type here = pair.first();
  const test_cell<reloco::optional<error>> why{};
  bytes in(1000);
  bytes out(1000);
  dbus::client client(in, out);
  io::dbus_options options;
  options.call = duration::from_millis(5);
  io::dbus_connection<stream_type> bus(r, here, client, options);
  ASSERT_TRUE(bus.start());
  io::dbus_call<stream_type> op(r);
  ASSERT_TRUE(bus.start_call(op, [&why](const answer &a) noexcept { *why = a ? error::busy : a.error(); }, count, "a"));
  for (int i = 0; i < 2000 && !why->has_value(); ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  }
  EXPECT_EQ(*why, error::timed_out);
}
TEST(IoDbusCalls, HandlerDestroysTheConnection) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(4096));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  bytes in(1000);
  bytes out(1000);
  dbus::client client(in, out);
  const test_cell<reloco::optional<io::dbus_connection<stream_type>>> bus{};
  bus->emplace(r, here, client);
  fake_bus other(r, there);
  (*bus)->on_message([&bus](const dbus::message &) noexcept { bus->reset(); });
  ASSERT_TRUE((*bus)->start());
  other.welcome();
  other.say(dbus::signal_of("/", "a.b", "C"));
  EXPECT_FALSE(bus->has_value());
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> ask_twice(io::dbus_connection<stream_type> &bus, const test_cell<std::uint32_t> &sum) {
  const auto a = co_await bus.call(count, "a");
  *sum += number_in(a);
  const auto b = co_await bus.call_with(count, [](dbus::message_writer &w) noexcept { w.add("b"); });
  *sum += number_in(b);
  const auto wrong = co_await bus.call(count, 1U);
  EXPECT_EQ(wrong.error(), error::invalid_argument);
  const auto c = co_await bus.call(count, "c");
  EXPECT_EQ(c.error(), error::operation_canceled);
  *sum += 100;
}
TEST(IoDbusCalls, Coroutine) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(4096));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  bytes in(1000);
  bytes out(1000);
  dbus::client client(in, out);
  io::dbus_connection<stream_type> bus(r, here, client);
  fake_bus other(r, there);
  ASSERT_TRUE(bus.start());
  const test_cell<std::uint32_t> sum{0};
  ASSERT_TRUE(io::spawn(r, ask_twice(bus, sum)));
  other.welcome();
  ASSERT_EQ(other.next(), "Count");
  other.say(fake_bus::reply(other.serial, "u"), 3U);
  EXPECT_EQ(*sum, 3U);
  ASSERT_EQ(other.next(), "Count");
  other.say(fake_bus::reply(other.serial, "u"), 4U);
  EXPECT_EQ(*sum, 7U);
  bus.close();
  other.wait();
  EXPECT_EQ(*sum, 107U);
}
#endif

} // namespace

#endif
