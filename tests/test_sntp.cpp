// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// sntp.hpp and io/sntp.hpp. Built as C++17 and as C++20.

#include "run_ready.hpp"
#include "scoped_threads.hpp"
#include "test_cell.hpp"

#include <reloco/io/coroutine.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/sntp.hpp>
#include <reloco/sntp.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <gtest/gtest.h>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace {

namespace sntp = reloco::sntp;
using reloco::duration;
using reloco::error;
using reloco::instant;
using message = reloco::array<std::byte, sntp::message_size>;

void put(message &m, std::size_t at, std::uint64_t v) {
  for (std::size_t i = 0; i < 8; ++i) {
    m[at + i] = static_cast<std::byte>(v >> (56U - 8U * i) & 0xFFU);
  }
}
/** An answer to `random` 7: it came to the server at `came`, and left it at `left`, in the format of NTP. */
message made(std::uint64_t came, std::uint64_t left, unsigned stratum = 2, unsigned first = 0x24) {
  message m{};
  m[0] = static_cast<std::byte>(first);
  m[1] = static_cast<std::byte>(stratum);
  put(m, 24, 7);
  put(m, 32, came);
  put(m, 40, left);
  return m;
}
constexpr std::uint64_t second = std::uint64_t{1} << 32U;
constexpr std::uint64_t start_of_2026 = 3976214400U; // seconds after 1900
const instant then = instant() + duration::from_secs(100);

std::string text(const reloco::civil_time &t) {
  const auto written = t.to_rfc3339();
  std::string out;
  for (const char c : written.view()) {
    out += c;
  }
  return out;
}
error why(const message &m, std::uint64_t random = 7) {
  const auto a = sntp::read_answer(m.as_span(), random, then, then);
  return a ? error{} : a.error();
}

TEST(Sntp, RequestAndAnswer) {
  const auto q = sntp::request(0x0102030405060708);
  EXPECT_EQ(q[0], std::byte{0x23});
  EXPECT_EQ(q[40], std::byte{1});
  EXPECT_EQ(q[47], std::byte{8});

  // 300 ms in all, of which the server had it for 100: the answer left 100 ms ago.
  const message m = made(start_of_2026 * second, start_of_2026 * second + second / 10);
  const auto a = sntp::read_answer(m.as_span(), 7, then, then + duration::from_millis(300));
  ASSERT_TRUE(a);
  EXPECT_EQ(a->time.unix_seconds(), 1767225600);
  EXPECT_NEAR(a->time.nanosecond(), 200'000'000, 2);
  EXPECT_NEAR(static_cast<double>(a->within.as_nanos()), 100e6, 2);
  EXPECT_EQ(a->stratum, 2);

  const sntp::clock c(*a);
  EXPECT_EQ(c.at(a->at + duration::from_secs(3600)).value().unix_seconds(), 1767225600 + 3600);
  EXPECT_EQ(c.at(a->at + duration::from_millis(900)).value().unix_seconds(), 1767225601);
  EXPECT_EQ(c.at(then).value().unix_seconds(), 1767225599); // before it came
  EXPECT_NEAR(c.at(then).value().nanosecond(), 900'000'000, 2);
}

TEST(Sntp, After2036) {
  const message m = made(5 * second, 5 * second);
  const auto a = sntp::read_answer(m.as_span(), 7, then, then);
  ASSERT_TRUE(a);
  EXPECT_EQ(text(a->time), "2036-02-07T06:28:21Z");
  const message over = made(~std::uint64_t{0}, second / 2); // the seconds began again while the server had it
  const auto b = sntp::read_answer(over.as_span(), 7, then, then + duration::from_secs(1));
  ASSERT_TRUE(b);
  EXPECT_NEAR(static_cast<double>(b->within.as_nanos()), 250e6, 2);
}

TEST(Sntp, WhatIsNoAnswer) {
  const message good = made(start_of_2026 * second, start_of_2026 * second);
  EXPECT_EQ(why(good), error{});
  EXPECT_EQ(why(good, 8), error::bad_message);
  EXPECT_FALSE(sntp::read_answer(good.as_span().first(47), 7, then, then));
  EXPECT_EQ(why(made(1, start_of_2026 * second, 2, 0x23)), error::bad_message);   // a question
  EXPECT_EQ(why(made(1, start_of_2026 * second, 2, 0xE4)), error::invalid_state); // not synchronized
  EXPECT_EQ(why(made(1, start_of_2026 * second, 16)), error::invalid_state);
  EXPECT_EQ(why(made(0, 0)), error::invalid_state);
  message kiss = made(0, 0, 0);
  put(kiss, 8, 0x52415445);
  EXPECT_EQ(why(kiss), error::busy);
  put(kiss, 8, 0x44454E59); // "DENY"
  EXPECT_EQ(why(kiss), error::permission_denied);
  // Clocks that run backwards: here, and at the server.
  const auto a = sntp::read_answer(good.as_span(), 7, then + duration::from_secs(1), then);
  ASSERT_TRUE(a);
  EXPECT_EQ(a->within.as_nanos(), 0U);
  const message odd = made((start_of_2026 + 9) * second, start_of_2026 * second);
  EXPECT_TRUE(sntp::read_answer(odd.as_span(), 7, then, then));
}

#if RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM

namespace io = reloco::io;
namespace net = reloco::net;
using reactor = io::reactor;

class IoSntp : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  struct outcome {
    int ends{0};
    error end{};
    std::int64_t seconds{0};
  };
  static net::udp_socket socket() {
    auto s = io::udp_bind(net::socket_address(net::ipv4_address::loopback(), 0));
    EXPECT_TRUE(s);
    return std::move(*s);
  }
  static auto into(const test_cell<outcome> &o RELOCO_LIFETIMEBOUND) {
    return [&o](const reloco::result<sntp::answer> &a) noexcept {
      ++o->ends;
      o->end = a ? error{} : a.error();
      o->seconds = a ? a->time.unix_seconds() : 0;
    };
  }
  static io::sntp_options fast() { return {duration::from_millis(20), 3}; }
  /** Waits for a question, and answers it after @p change. */
  template <typename F> void serve(const net::udp_socket &s, F change) const {
    message q{};
    for (int i = 0; i < 2000; ++i) {
      if (const auto d = s.receive_from(q.as_span()); d) {
        EXPECT_EQ(d->size, sntp::message_size);
        message a = made(start_of_2026 * second, start_of_2026 * second);
        a.as_span().subspan(24, 8).copy_from(q.as_span().subspan(40, 8));
        change(a);
        EXPECT_TRUE(s.send_to(a.as_span(), d->sender));
        return;
      }
      EXPECT_TRUE(run_ready(r, duration::from_millis(1)));
    }
    ADD_FAILURE() << "nothing came";
  }
  reactor r;
};

TEST_F(IoSntp, Asks) {
  const auto theirs = socket();
  const auto ours = socket();
  const net::socket_address server = theirs.local_address().value();
  const test_cell<outcome> o{};
  io::sntp_query<reactor> query(r, {duration::from_millis(250), 3}); // time enough on a busy machine
  query.start(ours, server, 1, into(o));
  serve(theirs, [](message &a) { a[24] ^= std::byte{1}; }); // for somebody else
  serve(theirs, [](message &) {});                          // the second question
  ASSERT_TRUE(r.run());
  EXPECT_EQ(o->ends, 1);
  EXPECT_EQ(o->seconds, 1767225600);

  query.start(ours, server, 1, into(o));
  serve(theirs, [](message &a) {
    a[1] = std::byte{0};
    put(a, 8, 0x52415445);
  });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(o->end, error::busy);
}

TEST_F(IoSntp, Ends) {
  const auto theirs = socket();
  const auto ours = socket();
  const net::socket_address server = theirs.local_address().value();
  const test_cell<outcome> o{};
  const reactor::cancel_signal stop(r);
  {
    io::sntp_query<reactor> query(r, fast());
    query.start(ours, server, 1, into(o));
    ASSERT_TRUE(r.run());
    EXPECT_EQ(o->end, error::timed_out);
    message first{};
    message next{};
    ASSERT_TRUE(theirs.receive_from(first.as_span()));
    ASSERT_TRUE(theirs.receive_from(next.as_span()));
    EXPECT_FALSE(first.as_span().equals(next.as_span())) << "each question has a number of its own";
    ASSERT_TRUE(theirs.receive_from(next.as_span()));
    EXPECT_FALSE(theirs.receive_from(next.as_span()));

    query.start(ours, server, 1, into(o), stop);
    ASSERT_TRUE(run_ready(r, duration::from_millis(2)));
    (void)stop.emit();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(o->end, error::operation_canceled);
    EXPECT_EQ(o->ends, 2);
    query.start(ours, server, 1, into(o));
    ASSERT_TRUE(run_ready(r, duration::from_millis(2)));
  } // destroyed while it runs: the handler does not
  ASSERT_TRUE(run_ready(r, duration::from_millis(2)));
  EXPECT_EQ(o->ends, 2);
}

// Answers, ends of the wait and cancellation meet on any thread.
TEST(IoSntpThreads, ManyQueries) {
  using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;
  static constexpr int rounds = 60;
  shared_reactor r;
  ASSERT_TRUE(r.open());
  std::atomic<int> answered{0};
  std::atomic<int> other{0};
  const auto ask = [&r, &answered, &other](int number) noexcept {
    const auto bound = io::udp_bind(net::socket_address(net::ipv4_address::loopback(), 0));
    const auto theirs = io::udp_bind(net::socket_address(net::ipv4_address::loopback(), 0));
    ASSERT_TRUE(bound && theirs);
    const auto server = theirs->local_address();
    ASSERT_TRUE(server);
    for (int i = 0; i < rounds; ++i) {
      std::atomic<bool> done{false};
      const shared_reactor::cancel_signal give_up(r);
      io::sntp_query<shared_reactor> query(r, {duration::from_millis(number % 2 == 0 ? 1000 : 1), 2});
      query.start(
          *bound, *server, static_cast<std::uint64_t>(i) + 1,
          [&answered, &other, &done](const reloco::result<sntp::answer> &a) noexcept {
            (a ? answered : other).fetch_add(1);
            done.store(true, std::memory_order_release);
          },
          give_up);
      if (i % 5 == 4) {
        (void)give_up.emit();
      }
      while (!done.load(std::memory_order_acquire) || query.busy()) {
        message q{};
        if (const auto d = theirs->receive_from(q.as_span()); d) {
          message a = made(start_of_2026 * second, start_of_2026 * second);
          a.as_span().subspan(24, 8).copy_from(q.as_span().subspan(40, 8));
          (void)theirs->send_to(a.as_span(), d->sender);
        } else {
          std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
      }
    }
  };
  std::optional<shared_reactor::work_guard> guard(r);
  with_threads([&](scoped_threads &running) {
    for (int i = 0; i < 4; ++i) {
      running.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
    }
    with_threads([&](scoped_threads &asking) {
      for (int i = 0; i < 4; ++i) {
        asking.spawn([&ask, i]() noexcept { ask(i); });
      }
    });
    guard.reset();
  });
  EXPECT_EQ(answered.load() + other.load(), 4 * rounds);
  EXPECT_GE(answered.load(), 2 * (rounds - rounds / 5));
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> look(const reactor &r, const net::udp_socket &ours, net::socket_address server, std::int64_t &out) {
  const auto a = co_await io::sntp_ask(r, ours, server, 5);
  out = a ? a->time.unix_seconds() : -1;
}
TEST_F(IoSntp, Coroutine) {
  const auto theirs = socket();
  const auto ours = socket();
  std::int64_t out = 0;
  ASSERT_TRUE(io::spawn(r, look(r, ours, theirs.local_address().value(), out)));
  serve(theirs, [](message &) {});
  ASSERT_TRUE(r.run());
  EXPECT_EQ(out, 1767225600);
}
#endif

#endif

} // namespace
