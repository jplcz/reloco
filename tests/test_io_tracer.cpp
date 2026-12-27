// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/tracer.hpp

#include "test_cell.hpp"

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/io/platform.hpp>
#include <reloco/io/sockets.hpp>
#include <reloco/io/tracer.hpp>

#if RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace io = reloco::io;
namespace net = reloco::net;
using reloco::duration;
using reloco::result;
using reactor = io::basic_reactor<io::default_platform>;
using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;

net::udp_socket socket() {
  auto s = io::udp_bind(net::socket_address(net::ipv4_address::loopback(), 0));
  EXPECT_TRUE(s);
  return std::move(*s);
}

template <typename Detector> std::size_t waits(const Detector &d, reloco::instant now, duration at_least) {
  std::size_t n = 0;
  d.for_each_wait(now, at_least, [&](const io::traced_wait &) noexcept { ++n; });
  return n;
}

TEST(IoTracerTest, SlowHandlers) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const test_cell<io::stall_detector<16>> stalls(duration::from_millis(20));
    const test_chain_cell<std::vector<io::traced_handler>> slow{};
    const test_cell<std::size_t> running{0};
    reactor r;
    r.set_tracer(*stalls);
    ASSERT_TRUE(r.open());
    stalls->on_slow_handler([&slow](const io::traced_handler &h) noexcept { slow->push_back(h); });
    reactor::completion quick(r);
    quick.on_run([]() noexcept {});
    reactor::timer lazy;
    lazy.on_expiry([&]() noexcept {
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      stalls->for_each_handler(r.now(), duration::from_millis(25), [&](const io::traced_handler &h) noexcept {
        EXPECT_EQ(h.kind, io::traced_kind::timer);
        ++*running;
      });
    });
    (void)quick.post();
    lazy.start_after(r, duration::from_millis(1));
    ASSERT_TRUE(r.run());
    ASSERT_EQ(slow->size(), 1U);
    EXPECT_EQ((*slow)[0].kind, io::traced_kind::timer);
    EXPECT_GE((*slow)[0].took, duration::from_millis(28));
    EXPECT_EQ(*running, 1U);
    stalls->for_each_handler(r.now(), {}, [](const io::traced_handler &) noexcept { ADD_FAILURE(); });
  }
}

TEST(IoTracerTest, WaitsThatDoNotEnd) {
  io::stall_detector<4> stalls(duration::from_secs(9));
  reactor r;
  r.set_tracer(stalls);
  ASSERT_TRUE(r.open());
  const auto s = socket();
  const auto t = socket();
  const test_cell<reloco::array<std::byte, 4>> buf{};
  {
    io::receive_from_operation<reactor> never(r);
    io::receive_from_operation<reactor> soon(r);
    io::async_receive_from(never, s, *buf, [](result<net::udp_socket::datagram>) noexcept {});
    io::async_receive_from(soon, t, *buf, [](result<net::udp_socket::datagram> d) noexcept { EXPECT_TRUE(d); });
    EXPECT_EQ(waits(stalls, r.now(), {}), 2U);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto at = t.local_address();
    ASSERT_TRUE(at);
    ASSERT_TRUE(s.send_to(*buf, *at));
    ASSERT_TRUE(r.run_for(duration::from_millis(50)));
    EXPECT_FALSE(soon.busy());
    stalls.for_each_wait(r.now(), duration::from_millis(60), [&](const io::traced_wait &w) noexcept {
      RELOCO_UNSAFE("addresses are only compared") {
        const auto begin = reinterpret_cast<std::uintptr_t>(&never);
        EXPECT_TRUE(w.object >= begin && w.object < begin + sizeof(never));
      }
      EXPECT_LT(w.waited, duration::from_secs(9));
#if RELOCO_IO_HAS_POSIX
      EXPECT_EQ(w.fd, s.borrow().as_raw());
#endif
    });
    EXPECT_EQ(waits(stalls, r.now(), duration::from_millis(60)), 1U);
    EXPECT_EQ(waits(stalls, r.now(), duration::from_secs(9)), 0U);
  }
  EXPECT_EQ(waits(stalls, r.now(), {}), 0U); // the destructor ended it
  EXPECT_EQ(stalls.left_out(), 0U);
}

TEST(IoTracerTest, MoreWaitsThanRoom) {
  io::stall_detector<2> stalls(duration::from_secs(9));
  reactor r;
  r.set_tracer(stalls);
  ASSERT_TRUE(r.open());
  const auto s = socket();
  const auto t = socket();
  const auto u = socket();
  const test_cell<reloco::array<std::byte, 4>> buf{};
  io::receive_from_operation<reactor> a(r);
  io::receive_from_operation<reactor> b(r);
  io::receive_from_operation<reactor> c(r);
  const auto ignore = [](result<net::udp_socket::datagram>) noexcept {};
  io::async_receive_from(a, s, *buf, ignore);
  io::async_receive_from(b, t, *buf, ignore);
  io::async_receive_from(c, u, *buf, ignore);
  EXPECT_EQ(waits(stalls, r.now(), {}), 2U);
  EXPECT_EQ(stalls.left_out(), 1U);
  c.cancel(); // not in the table
  a.cancel();
  EXPECT_TRUE(r.run_for(duration::from_millis(20)));
  EXPECT_EQ(waits(stalls, r.now(), {}), 1U);
}

TEST(IoTracerTest, ManyThreads) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    std::atomic<int> handlers{0};
    io::stall_detector<64> stalls(duration::from_nanos(0));
    stalls.on_slow_handler([&handlers](const io::traced_handler &) noexcept { ++handlers; });
    shared_reactor r;
    r.set_tracer(stalls);
    ASSERT_TRUE(r.open());
    std::atomic<int> left{4000};
    reloco::optional<shared_reactor::work_guard> guard;
    guard.emplace(r);
    std::vector<std::unique_ptr<shared_reactor::timer>> timers;
    for (int i = 0; i < 20; ++i) {
      timers.push_back(std::make_unique<shared_reactor::timer>());
      timers.back()->on_expiry([&left, &r](const shared_reactor::timer &self) noexcept {
        if (left.fetch_sub(1) > 0) {
          self.start_after(r, duration::from_micros(10));
        }
      });
      timers.back()->start_after(r, duration::from_micros(10));
    }
    with_threads([&](scoped_threads &threads) {
      for (int i = 0; i < 4; ++i) {
        threads.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
      }
      while (left.load() > 0) { // a thread that watches
        stalls.for_each_handler(
            r.now(), {}, [](const io::traced_handler &h) noexcept { EXPECT_EQ(h.kind, io::traced_kind::timer); });
      }
      guard.reset();
    });
    EXPECT_EQ(handlers.load(), 4020);
    EXPECT_EQ(stalls.left_out(), 0U);
  }
}

} // namespace

#endif // RELOCO_IO_HAS_SOCKETS
