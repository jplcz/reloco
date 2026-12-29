// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// posix/can_socket.hpp, io/can.hpp and io/uds.hpp. Built as C++17 and as C++20. The bus is a pair of sockets, which
// takes and gives the same bytes as one of Linux's; the last test needs a real one, or `vcan0`.

#include "run_ready.hpp"
#include "scoped_threads.hpp"
#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/io/can.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/uds.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if RELOCO_IO_HAS_CAN && RELOCO_IO_HAS_DEFAULT_PLATFORM

namespace can_tests {

namespace io = reloco::io;
namespace uds = reloco::uds;
using reloco::can_frame;
using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using reloco::posix::can_socket;
using reactor = io::reactor;

std::string text(span<const std::byte> s) {
  std::string t;
  for (const std::byte b : s) {
    t += static_cast<char>(b);
  }
  return t;
}
can_frame frame(std::uint32_t id, string_view data) {
  can_frame f;
  f.id = id;
  f.size = static_cast<std::uint8_t>(data.size());
  f.data.as_span().first(data.size()).copy_from(data.as_bytes());
  return f;
}
std::pair<can_socket, can_socket> bus() {
  RELOCO_UNSAFE("the C interface: socketpair fills exactly two descriptors, each owned once here") {
    int fds[2] = {-1, -1};
    EXPECT_EQ(::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, fds), 0);
    return {can_socket::from_fd(reloco::owned_c_fd::from_raw(fds[0])),
            can_socket::from_fd(reloco::owned_c_fd::from_raw(fds[1]))};
  }
}

TEST(CanSocket, Frames) {
  const auto [a, b] = bus();
  EXPECT_EQ(b.receive().error(), error::try_again);
  can_frame f = frame(0x123, "abc");
  ASSERT_TRUE(a.send(f));
  auto got = b.receive();
  ASSERT_TRUE(got);
  EXPECT_EQ(got->id, 0x123U);
  EXPECT_FALSE(got->extended);
  EXPECT_FALSE(got->remote);
  EXPECT_EQ(text(got->bytes()), "abc");

  f.id = 0x18DAF110;
  EXPECT_EQ(a.send(f).error(), error::invalid_argument); // too long for 11 bits
  f.extended = true;
  f.remote = true;
  ASSERT_TRUE(a.send(f));
  got = b.receive();
  ASSERT_TRUE(got);
  EXPECT_EQ(got->id, 0x18DAF110U);
  EXPECT_TRUE(got->extended);
  EXPECT_TRUE(got->remote);
  f.size = 9;
  EXPECT_EQ(a.send(f).error(), error::invalid_argument);
}

TEST(CanSocket, WhatIsNoFrame) {
  const auto [a, b] = bus();
  const auto put = [&from = a](std::uint32_t id, std::uint8_t size, std::size_t bytes) {
    RELOCO_UNSAFE("sends the first bytes of a buffer that is larger") {
      unsigned char raw[72] = {};
      std::memcpy(raw, &id, sizeof(id));
      raw[4] = size;
      EXPECT_EQ(::send(from.borrow().as_raw(), raw, bytes, 0), static_cast<ssize_t>(bytes));
    }
  };
  put(1, 0, 15);
  EXPECT_EQ(b.receive().error(), error::bad_message);
  put(1, 9, 16);
  EXPECT_EQ(b.receive().error(), error::bad_message);
  put(0x20000001, 8, 16); // tells of an error of the bus
  EXPECT_EQ(b.receive().error(), error::bad_message);
  put(1, 8, 16);
  EXPECT_TRUE(b.receive());
}

TEST(CanSocket, Names) {
  EXPECT_EQ(can_socket::open("a name that is too long").error(), error::invalid_argument);
  EXPECT_EQ(can_socket::open(string_view("a\0b", 3)).error(), error::invalid_argument);
  EXPECT_FALSE(can_socket::open("no-such-bus"));
}

class IoCan : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  struct outcome {
    int ends{0};
    error end{};
    std::string said;
  };
  static auto into(const test_cell<outcome> &o RELOCO_LIFETIMEBOUND) {
    return [&o](result<span<const std::byte>> m) noexcept {
      ++o->ends;
      o->end = m ? error{} : m.error();
      o->said = m ? text(*m) : "";
    };
  }
  template <typename Exchange> void finish(const Exchange &e) const {
    for (int i = 0; i < 3000 && e.busy(); ++i) {
      EXPECT_TRUE(run_ready(r, duration::from_millis(1)));
    }
    EXPECT_FALSE(e.busy());
  }
  static io::isotp_options_for<> tester() {
    io::isotp_options_for<> o;
    o.link.send_id = 0x7E0;
    o.link.receive_id = 0x7E8;
    o.link.timeout = duration::from_millis(30);
    o.rules.answer = duration::from_millis(30);
    return o;
  }
  static reloco::isotp_options device() {
    reloco::isotp_options o;
    o.send_id = 0x7E8;
    o.receive_id = 0x7E0;
    o.block_size = 4;
    o.separation = duration::from_micros(200);
    return o;
  }
  reactor r;
  const std::pair<can_socket, can_socket> wire = bus();
};

TEST_F(IoCan, Frames) {
  const test_cell<int> sent(0);
  const test_cell<std::string> got{};
  io::receive_can_operation<reactor> receive(r);
  io::async_receive_can(receive, wire.second,
                        [&got](const result<can_frame> &f) noexcept { *got = f ? text(f->bytes()) : "error"; });
  ASSERT_TRUE(run_ready(r, duration::from_millis(1)));
  io::send_can_operation<reactor> send(r);
  io::async_send_can(send, wire.first, frame(1, "hello"), [&sent](result<void> x) noexcept { *sent = x ? 1 : -1; });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*sent, 1);
  EXPECT_EQ(*got, "hello");
}

TEST_F(IoCan, QuestionsAndAnswers) {
  const test_cell<outcome> end{};
  const reactor::cancel_signal stop(r);
  io::isotp_server<reactor, 512> server(r, device());
  server.start(
      wire.second,
      [](span<const std::byte> q, span<std::byte> out) noexcept -> std::size_t { // twice the question
        if (q[0] == std::byte{'-'}) {
          return 0;
        }
        out.first(q.size()).copy_from(q);
        out.subspan(q.size(), q.size()).copy_from(q);
        return 2 * q.size();
      },
      [&end](result<void> e) noexcept {
        ++end->ends;
        end->end = e ? error{} : e.error();
      },
      stop);
  const auto ask = [this](string_view q, std::size_t room = 512) {
    const test_cell<outcome> o{};
    const test_cell<reloco::array<std::byte, 512>> in{};
    io::isotp_exchange<reactor, 512> exchange(r, tester());
    exchange.start(wire.first, q.as_bytes(), in->as_span().first(room), into(o));
    finish(exchange);
    EXPECT_EQ(o->ends, 1);
    return *o;
  };
  const std::string large(513, 'x');
  const string_view many(large);
  for (const std::size_t size : {1U, 3U, 4U, 7U, 8U, 100U, 256U}) {
    EXPECT_EQ(ask(many.substr(0, size)).said, std::string(2 * size, 'x'));
  }
  EXPECT_EQ(ask("-").end, error::timed_out);
  EXPECT_EQ(ask("four", 7).end, error::capacity_exceeded);
  EXPECT_EQ(ask("").end, error::invalid_argument);
  EXPECT_EQ(ask(many).end, error::message_too_large);

  EXPECT_TRUE(server.busy());
  (void)stop.emit();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(end->ends, 1);
  EXPECT_EQ(end->end, error{});
}

TEST_F(IoCan, Ends) {
  const test_cell<outcome> o{};
  const test_cell<reloco::array<std::byte, 64>> in{};
  const string_view q = "0123456789";
  const reactor::cancel_signal stop(r);
  {
    io::isotp_exchange<reactor, 64> ask(r, tester()); // nobody says that it may go on
    ask.start(wire.first, q.as_bytes(), in->as_span(), into(o));
    finish(ask);
    EXPECT_EQ(o->end, error::timed_out);

    ask.start(wire.first, q.as_bytes(), in->as_span(), into(o), stop);
    ASSERT_TRUE(run_ready(r, duration::from_millis(2)));
    EXPECT_TRUE(ask.busy());
    (void)stop.emit();
    finish(ask);
    EXPECT_EQ(o->end, error::operation_canceled);

    ask.start(wire.first, q.as_bytes(), in->as_span(), into(o));
    ask.cancel(); // before it has begun
    finish(ask);
    EXPECT_EQ(o->end, error::operation_canceled);
    EXPECT_EQ(o->ends, 3);

    ask.start(wire.first, q.as_bytes(), in->as_span(), into(o));
    ASSERT_TRUE(run_ready(r, duration::from_millis(2)));
  } // destroyed while it runs: the handler does not
  ASSERT_TRUE(run_ready(r, duration::from_millis(2)));
  EXPECT_EQ(o->ends, 3);
}

TEST_F(IoCan, TheOtherEndIsGone) {
  auto [here, there] = bus();
  const test_cell<outcome> o{};
  io::isotp_server<reactor, 64> server(r, device());
  server.start(
      here, [](span<const std::byte>, span<std::byte>) noexcept -> std::size_t { return 0; },
      [&o](result<void> e) noexcept {
        ++o->ends;
        o->end = e ? error{} : e.error();
      });
  ASSERT_TRUE(run_ready(r, duration::from_millis(1)));
  {
    const can_socket gone = std::move(there);
  }
  ASSERT_TRUE(r.run());
  EXPECT_EQ(o->ends, 1);
  EXPECT_EQ(o->end, error::connection_reset);
}

TEST_F(IoCan, Diagnostics) {
  io::uds_options options;
  options.link = tester().link;
  options.rules.timing.answer = duration::from_millis(250); // much longer than the steps below, on a busy machine too
  options.rules.timing.pending = duration::from_secs(10);
  const test_cell<reloco::array<std::byte, 64>> in{};
  const test_cell<outcome> o{};
  reloco::array<std::byte, 8> room{};
  reloco::array<std::byte, 8> other_room{};
  const auto say = [this](string_view m) {
    ASSERT_TRUE(wire.second.send(frame(0x7E8, m)));
    ASSERT_TRUE(run_ready(r, duration::from_millis(3)));
  };
  const auto q = uds::read_data(room.as_span(), 0xF190);
  const auto present = uds::tester_present(other_room.as_span());
  ASSERT_TRUE(q && present);
  io::uds_exchange<reactor, 64> ask(r, options);
  ask.start(wire.first, *q, in->as_span(), into(o));
  ASSERT_TRUE(run_ready(r, duration::from_millis(3)));
  say(string_view("\x02\x7e\x00", 3));     // about something else
  say(string_view("\x03\x7f\x22\x78", 4)); // it takes a while
  ASSERT_TRUE(r.run_for(duration::from_millis(300)));
  EXPECT_EQ(o->ends, 0);
  say("\x05\x62\xf1\x90ok");
  EXPECT_EQ(o->ends, 1);
  EXPECT_EQ(o->said, "\x62\xf1\x90ok");

  ask.start(wire.first, *present, in->as_span(), into(o));
  finish(ask);
  EXPECT_EQ(o->ends, 2);
  EXPECT_EQ(o->end, error{});
  EXPECT_EQ(o->said, "");
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> converse(const reactor &r, const can_socket &here, const can_socket &there,
                            const io::isotp_options_for<> &options, span<std::byte> in, std::string &out) {
  if (const auto sent = co_await io::async_send_can(r, there, frame(5, "one")); sent) {
    const auto f = co_await io::async_receive_can(r, here);
    out = f ? text(f->bytes()) : "error";
  }
  const auto a = co_await io::isotp_ask<64>(r, options, here, string_view("a longer question").as_bytes(), in);
  out += a ? text(*a) : "error";
}
TEST_F(IoCan, Coroutines) {
  io::isotp_server<reactor, 64> server(r, device());
  const auto options = tester();
  std::string out;
  reloco::array<std::byte, 64> in{};
  ASSERT_TRUE(io::spawn(r, converse(r, wire.first, wire.second, options, in.as_span(), out)));
  server.start(
      wire.second,
      [](span<const std::byte> q, span<std::byte> to) noexcept -> std::size_t {
        to.first(q.size()).copy_from(q);
        return q.size();
      },
      [](result<void>) noexcept {});
  for (int i = 0; i < 1000 && out.size() < 4; ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(1)));
  }
  EXPECT_EQ(out, "onea longer question");
}
#endif

// Each question may be answered, time out or be canceled on any thread, and the next one starts at once.
TEST(IoCanThreads, ManyConversations) {
  using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;
  constexpr int rounds = 60;
  shared_reactor r;
  ASSERT_TRUE(r.open());
  std::atomic<int> answered{0};
  std::atomic<int> other{0};
  std::atomic<int> servers{0};
  const auto conversation = [&r, &answered, &other, &servers](int number) noexcept {
    const shared_reactor::cancel_signal stop(r);
    const auto wire = bus();
    const auto device = [] {
      reloco::isotp_options o;
      o.send_id = 0x7E8;
      o.receive_id = 0x7E0;
      return o;
    }();
    io::isotp_options_for<> options;
    options.link.send_id = 0x7E0;
    options.link.receive_id = 0x7E8;
    options.rules.answer = duration::from_millis(number % 2 == 0 ? 2000 : 1); // some do not wait long enough
    const std::string q(static_cast<std::size_t>(40 + number), 'q');
    io::isotp_server<shared_reactor, 128> server(r, device);
    server.start(
        wire.second,
        [](span<const std::byte> question, span<std::byte> out) noexcept -> std::size_t {
          out.first(question.size()).copy_from(question);
          return question.size();
        },
        [&servers](result<void>) noexcept { servers.fetch_add(1); }, stop);
    for (int i = 0; i < rounds; ++i) {
      std::atomic<bool> done{false};
      reloco::array<std::byte, 128> room{};
      const shared_reactor::cancel_signal give_up(r);
      io::isotp_exchange<shared_reactor, 128> ask(r, options);
      ask.start(
          wire.first, string_view(q).as_bytes(), room.as_span(),
          [&answered, &other, &done, size = q.size()](result<span<const std::byte>> a) noexcept {
            (a && a->size() == size ? answered : other).fetch_add(1);
            done.store(true, std::memory_order_release);
          },
          give_up);
      if (i % 5 == 4) {
        (void)give_up.emit();
      }
      while (!done.load(std::memory_order_acquire) || ask.busy()) {
        std::this_thread::sleep_for(std::chrono::microseconds(50));
      }
    }
    while (server.busy()) {
      (void)stop.emit();
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  };
  std::optional<shared_reactor::work_guard> guard(r);
  with_threads([&](scoped_threads &running) {
    for (int i = 0; i < 4; ++i) {
      running.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
    }
    with_threads([&](scoped_threads &talks) {
      for (int i = 0; i < 4; ++i) {
        talks.spawn([&conversation, i]() noexcept { conversation(i); });
      }
    });
    guard.reset();
  });
  EXPECT_EQ(answered.load() + other.load(), 4 * rounds);
  EXPECT_GE(answered.load(), 2 * (rounds - rounds / 5));
  EXPECT_EQ(servers.load(), 4);
}

// `ip link add dev vcan0 type vcan && ip link set vcan0 up`
TEST_F(IoCan, RealBus) {
  auto a = io::can_open("vcan0");
  auto b = io::can_open("vcan0");
  if (!a || !b) {
    GTEST_SKIP() << "there is no vcan0";
  }
  const reloco::array<reloco::can_filter, 1> only{{{0x7E8, 0x7FF, false}}};
  ASSERT_TRUE(b->set_filters(only.as_span()));
  ASSERT_TRUE(a->send(frame(0x7E7, "no")));
  can_frame f = frame(0x7E8, "neither");
  f.extended = true;
  ASSERT_TRUE(a->send(f));
  ASSERT_TRUE(a->send(frame(0x7E8, "yes")));
  const auto got = b->receive();
  ASSERT_TRUE(got);
  EXPECT_EQ(text(got->bytes()), "yes");
  ASSERT_TRUE(b->set_filters({}));
  ASSERT_TRUE(a->send(frame(0x7E8, "yes")));
  EXPECT_EQ(b->receive().error(), error::try_again);
}

} // namespace can_tests

#endif
