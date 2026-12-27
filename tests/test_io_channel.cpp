// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// async_channel.hpp and blocking_channel.hpp, on the platform's default reactor. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/cell.hpp>
#include <reloco/io/async_channel.hpp>
#include <reloco/io/blocking_channel.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/unique_ptr.hpp>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::result;
namespace io = reloco::io;
using reactor = io::reactor;
using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;
using box = reloco::unique_ptr<int>;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }
int value_of(const result<int> &v) noexcept { return v ? *v : -1; }

class IoChannelTest : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  /** Runs what is ready, without waiting. */
  void settle() const {
    for (int i = 0; i < 20; ++i) {
      ASSERT_TRUE(r.poll());
    }
  }
  reactor r;
};

TEST_F(IoChannelTest, TryFunctions) {
  io::async_channel<reactor, box> c(r);
  auto one = box::try_create(1);
  auto two = box::try_create(2);
  ASSERT_TRUE(one && two);
  EXPECT_EQ(error_of(c.try_send(test_moved(one))), error::invalid_state); // not open
  EXPECT_EQ(error_of(c.open(0)), error::invalid_argument);
  ASSERT_TRUE(c.open(1));
  EXPECT_EQ(error_of(c.open(1)), error::busy);
  EXPECT_EQ(error_of(c.try_receive()), error::try_again);
  ASSERT_TRUE(c.try_send(test_moved(one)));
  EXPECT_EQ(error_of(c.try_send(test_moved(two))), error::try_again);
  ASSERT_TRUE(*two); // not moved from
  c.close();
  EXPECT_TRUE(c.is_closed());
  EXPECT_EQ(error_of(c.try_send(test_moved(two))), error::invalid_state);
  auto got = c.try_receive();
  ASSERT_TRUE(got);
  EXPECT_EQ(**got, 1);
  EXPECT_EQ(error_of(c.try_receive()), error::container_empty);
}

TEST_F(IoChannelTest, HandlersAreServedInOrder) {
  io::async_channel<reactor, int> c(r);
  ASSERT_TRUE(c.open(2));
  const test_cell<std::vector<int>> got{};
  io::receive_operation<reactor, int> a(r);
  io::receive_operation<reactor, int> b(r);
  io::async_receive(a, c, [&got](result<int> v) noexcept { got->push_back(10 + value_of(v)); });
  io::async_receive(b, c, [&got](result<int> v) noexcept { got->push_back(20 + value_of(v)); });
  settle();
  EXPECT_TRUE(got->empty());
  EXPECT_TRUE(c.try_send(1));
  EXPECT_EQ(error_of(c.try_receive()), error::try_again); // a waits for it
  EXPECT_TRUE(c.try_send(2));
  settle();
  EXPECT_EQ(*got, (std::vector<int>{11, 22}));
  EXPECT_FALSE(a.busy());
}

TEST_F(IoChannelTest, SendersWaitForRoom) {
  io::async_channel<reactor, int> c(r);
  ASSERT_TRUE(c.open(1));
  const test_cell<std::vector<int>> sent{};
  io::send_operation<reactor, int> a(r);
  io::send_operation<reactor, int> b(r);
  ASSERT_TRUE(c.try_send(0));
  io::async_send(a, c, 1, [&sent](result<void> v) noexcept { sent->push_back(v ? 1 : -1); });
  io::async_send(b, c, 2, [&sent](result<void> v) noexcept { sent->push_back(v ? 2 : -2); });
  settle();
  EXPECT_TRUE(sent->empty());
  EXPECT_EQ(value_of(c.try_receive()), 0);
  EXPECT_EQ(error_of(c.try_send(9)), error::try_again); // a is first
  settle();
  EXPECT_EQ(*sent, (std::vector<int>{1}));
  EXPECT_EQ(value_of(c.try_receive()), 1);
  settle();
  EXPECT_EQ(*sent, (std::vector<int>{1, 2}));
  EXPECT_EQ(value_of(c.try_receive()), 2);
}

TEST_F(IoChannelTest, CloseEndsEveryWait) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    io::async_channel<reactor, int> full(r);
    io::async_channel<reactor, int> empty(r);
    ASSERT_TRUE(full.open(1) && empty.open(1));
    ASSERT_TRUE(full.try_send(7));
    const test_cell<std::vector<error>> got{};
    auto on_sent = [&got](result<void> v) noexcept { got->push_back(error_of(v)); };
    auto on_value = [&got](result<int> v) noexcept { got->push_back(error_of(v)); };
    io::send_operation<reactor, int> s1(r);
    io::send_operation<reactor, int> s2(r);
    io::receive_operation<reactor, int> r1(r);
    io::receive_operation<reactor, int> r2(r);
    io::async_send(s1, full, 1, on_sent);
    io::async_send(s2, full, 2, on_sent);
    io::async_receive(r1, empty, on_value);
    io::async_receive(r2, empty, on_value);
    settle();
    EXPECT_TRUE(got->empty());
    full.close();
    settle();
    EXPECT_EQ(*got, (std::vector<error>{error::invalid_state, error::invalid_state}));
    EXPECT_EQ(*s2.take_unsent(), 2);
    EXPECT_FALSE(s2.take_unsent().has_value());
    empty.close();
    settle();
    EXPECT_EQ(got->size(), 4U);
    EXPECT_EQ(got->back(), error::container_empty);
    EXPECT_EQ(value_of(full.try_receive()), 7);
  }
}

TEST_F(IoChannelTest, CancelAndDestroyLoseNothing) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    io::async_channel<reactor, int> c(r);
    ASSERT_TRUE(c.open(4));
    int first = 0;
    const test_cell<int> second{0};
    const test_cell<error> e{};
    reactor::cancel_signal stop(r);
    const test_cell<int> got{0};
    io::receive_operation<reactor, int> cancelled(r);
    auto dropped = std::make_unique<io::receive_operation<reactor, int>>(r);
    io::receive_operation<reactor, int> last(r);
    io::async_receive(cancelled, c, [&e](result<int> v) noexcept { *e = error_of(v); }, stop);
    io::async_receive(*dropped, c, [&first](result<int> v) noexcept { first = value_of(v); });
    io::async_receive(last, c, [&second](result<int> v) noexcept { *second = value_of(v); });
    settle();
    stop.emit();
    settle();
    EXPECT_EQ(*e, error::operation_canceled);
    ASSERT_TRUE(c.try_send(5)); // dropped has been woken for it
    dropped.reset();
    settle();
    EXPECT_EQ(first, 0);
    EXPECT_EQ(*second, 5);

    // A value that is there wins over a cancellation.
    io::async_receive(cancelled, c, [&got](result<int> v) noexcept { *got = value_of(v); });
    settle();
    ASSERT_TRUE(c.try_send(6));
    cancelled.cancel();
    settle();
    EXPECT_EQ(*got, 6);

    for (int i = 0; i < 4; ++i) {
      ASSERT_TRUE(c.try_send(+i)); // a temporary: for MSVC, int(i) is still i
    }
    io::send_operation<reactor, int> s(r);
    io::async_send(s, c, 9, [&e](result<void> v) noexcept { *e = error_of(v); });
    s.cancel();
    settle();
    EXPECT_EQ(*e, error::operation_canceled);
    EXPECT_EQ(*s.take_unsent(), 9);
  }
}

TEST_F(IoChannelTest, AHandlerStartsTheNextReceive) {
  io::async_channel<reactor, int> c(r);
  ASSERT_TRUE(c.open(8));
  struct sink {
    sink(const reactor &on RELOCO_LIFETIMEBOUND, const io::async_channel<reactor, int> &from RELOCO_LIFETIMEBOUND)
        : c(from), op(on) {}
    const io::async_channel<reactor, int> &c;
    test_cell<io::receive_operation<reactor, int>> op;
    reloco::cell<int> sum{0};
    reloco::cell<bool> closed{false};
    void go() const noexcept {
      io::async_receive(*op, c, [this](result<int> v) noexcept {
        if (!v) {
          closed.set(v.error() == error::container_empty);
          return;
        }
        sum.set(sum.get() + (*v));
        go();
      });
    }
  };
  const sink s(r, c);
  s.go();
  for (int i = 1; i <= 100; ++i) {
    while (!c.try_send(+i)) {
      ASSERT_TRUE(r.poll());
    }
  }
  c.close();
  settle();
  EXPECT_EQ(s.sum.get(), 5050);
  EXPECT_TRUE(s.closed.get());
}

TEST_F(IoChannelTest, WatchSeesTheLatest) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const io::async_watch<reactor, int> w(r, 1);
    const test_cell a(w.subscribe());
    const test_cell b(w.subscribe());
    EXPECT_FALSE(a->has_changed());
    const test_cell<std::vector<int>> got{};
    io::changed_operation<reactor, int> on_a(r);
    io::changed_operation<reactor, int> on_b(r);
    io::async_changed(on_a, *a, [&got](result<int> v) noexcept { got->push_back(value_of(v)); });
    io::async_changed(on_b, *b, [&got](result<int> v) noexcept { got->push_back(value_of(v)); });
    settle();
    EXPECT_TRUE(got->empty());
    EXPECT_TRUE(w.set(2));
    EXPECT_TRUE(w.set(3));
    settle();
    EXPECT_EQ(*got, (std::vector<int>{3, 3}));
    EXPECT_FALSE(a->has_changed());
    EXPECT_TRUE(w.set(4));
    EXPECT_TRUE(a->has_changed());
    EXPECT_EQ(a->get(), 4);
    io::async_changed(on_a, *a, [&got](result<int> v) noexcept { got->push_back(value_of(v)); });
    io::async_changed(on_b, *b, [&got](result<int> v) noexcept { got->push_back(value_of(v)); });
    w.close();
    settle();
    EXPECT_EQ(got->size(), 4U);
    EXPECT_EQ((*got)[2] + (*got)[3], 3); // a has seen everything (-1), b gets 4
    EXPECT_EQ(error_of(w.set(5)), error::invalid_state);
    EXPECT_EQ(w.get(), 4);
  }
}

TEST_F(IoChannelTest, BroadcastReachesEverybody) {
  io::async_broadcast<reactor, int> c(r);
  ASSERT_TRUE(c.open(2));
  const test_cell a(c.subscribe());
  const test_cell b(c.subscribe());
  const test_cell<std::vector<int>> got{};
  io::broadcast_operation<reactor, int> on_a(r);
  io::broadcast_operation<reactor, int> on_b(r);
  io::async_receive(on_a, *a, [&got](result<int> v) noexcept { got->push_back(value_of(v)); });
  io::async_receive(on_b, *b, [&got](result<int> v) noexcept { got->push_back(value_of(v)); });
  settle();
  EXPECT_TRUE(c.send(1));
  settle();
  EXPECT_EQ(*got, (std::vector<int>{1, 1}));
  EXPECT_TRUE(c.send(2) && c.send(3) && c.send(4));
  EXPECT_EQ(error_of(a->try_receive()), error::capacity_exceeded);
  EXPECT_EQ(a->take_missed(), 1U);
  EXPECT_EQ(value_of(a->try_receive()), 3);
  auto late = c.subscribe();
  c.close();
  EXPECT_EQ(value_of(a->try_receive()), 4);
  EXPECT_EQ(error_of(a->try_receive()), error::container_empty);
  EXPECT_EQ(error_of(late.try_receive()), error::container_empty);
  EXPECT_EQ(error_of(c.send(5)), error::invalid_state);
}

// Threads that block on one side, handlers of a reactor run by two threads on the other.
TEST(IoChannelThreadsTest, WorkersAndHandlers) {
  static constexpr int each = 2000;
  shared_reactor r;
  ASSERT_TRUE(r.open());
  io::async_channel<shared_reactor, int> requests(r);
  io::async_channel<shared_reactor, int> answers(r);
  ASSERT_TRUE(requests.open(4) && answers.open(4));
  shared_reactor::work_guard keep(r);

  struct echo {
    const io::async_channel<shared_reactor, int> &in;
    const io::async_channel<shared_reactor, int> &out;
    const test_cell<io::receive_operation<shared_reactor, int>> rx;
    const test_cell<io::send_operation<shared_reactor, int>> tx;
    echo(const shared_reactor &r RELOCO_LIFETIMEBOUND,
         const io::async_channel<shared_reactor, int> &from RELOCO_LIFETIMEBOUND,
         const io::async_channel<shared_reactor, int> &to RELOCO_LIFETIMEBOUND)
        : in(from), out(to), rx(r), tx(r) {}
    void go() const noexcept {
      io::async_receive(*rx, in, [this](result<int> v) noexcept {
        if (v) {
          io::async_send(*tx, out, *v * 2, [this](result<void> sent) noexcept {
            if (sent) {
              go();
            }
          });
        }
      });
    }
  };
  echo e1(r, requests, answers);
  echo e2(r, requests, answers);
  e1.go();
  e2.go();

  std::atomic<long long> sum{0};
  std::atomic<int> count{0};
  with_threads([&](scoped_threads &loops) {
    with_threads([&](scoped_threads &workers) {
      for (int i = 0; i < 2; ++i) {
        loops.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
        workers.spawn([&requests]() noexcept {
          for (int n = 1; n <= each; ++n) {
            EXPECT_TRUE(io::blocking_send(requests, n));
          }
        });
        workers.spawn([&]() noexcept {
          while (auto v = io::blocking_receive(answers)) {
            sum += *v;
            if (++count == 2 * each) {
              answers.close();
            }
          }
        });
      }
    });
    requests.close();
    r.stop();
  });
  EXPECT_EQ(sum.load(), 2LL * each * (each + 1));
}

#if RELOCO_HAS_COROUTINES

reloco::task<void> produce(const io::async_channel<reactor, int> &c, int from, int n) {
  for (int i = from; i < from + n; ++i) {
    auto sent = co_await io::async_send(c, i);
    EXPECT_TRUE(sent);
  }
  co_return;
}
reloco::task<void> consume(const io::async_channel<reactor, int> &c, int &sum, error &end) {
  for (;;) {
    auto v = co_await io::async_receive(c);
    if (!v) {
      end = v.error();
      co_return;
    }
    sum += *v;
  }
}

TEST_F(IoChannelTest, Coroutines) {
  io::async_channel<reactor, int> c(r);
  ASSERT_TRUE(c.open(3));
  int a = 0;
  int b = 0;
  error end_a{};
  error end_b{};
  ASSERT_TRUE(io::spawn(r, consume(c, a, end_a)));
  ASSERT_TRUE(io::spawn(r, consume(c, b, end_b)));
  ASSERT_TRUE(io::spawn(r, produce(c, 1, 50)));
  ASSERT_TRUE(io::spawn(r, produce(c, 51, 50), [&c](result<void>) noexcept { c.close(); }));
  for (int i = 0; i < 400; ++i) {
    ASSERT_TRUE(r.poll());
  }
  c.close();
  settle();
  EXPECT_EQ(a + b, 5050);
  EXPECT_EQ(end_a, error::container_empty);
  EXPECT_EQ(end_b, error::container_empty);
}

reloco::task<void> wait_for_all(const reactor &r, const io::async_channel<reactor, int> &c,
                                io::async_watch_receiver<reactor, int> &w,
                                io::async_broadcast_receiver<reactor, int> &b, const reactor::cancel_signal &stop,
                                std::vector<error> &got) {
  got.push_back(error_of(co_await io::async_receive(c, stop)));
  got.push_back(error_of(co_await io::async_changed(r, w)));
  got.push_back(error_of(co_await io::async_receive(r, b)));
  got.push_back(error_of(co_await io::async_changed(r, w, stop))); // emitted before
  got.push_back(error_of(co_await io::async_receive(r, b, stop)));
  got.push_back(error_of(co_await io::async_send(c, 1, stop)));
  co_return;
}

TEST_F(IoChannelTest, CoroutinesCancelledAndTheOtherChannels) {
  io::async_channel<reactor, int> c(r);
  io::async_broadcast<reactor, int> cast(r);
  ASSERT_TRUE(c.open(1) && cast.open(1));
  const io::async_watch<reactor, int> w(r, 0);
  auto on_w = w.subscribe();
  auto on_cast = cast.subscribe();
  reactor::cancel_signal stop(r);
  std::vector<error> got;
  ASSERT_TRUE(io::spawn(r, wait_for_all(r, c, on_w, on_cast, stop, got)));
  settle();
  EXPECT_TRUE(got.empty());
  stop.emit();
  settle();
  EXPECT_EQ(got, (std::vector<error>{error::operation_canceled}));
  EXPECT_TRUE(w.set(1));
  settle();
  EXPECT_TRUE(cast.send(1));
  settle();
  EXPECT_EQ(got, (std::vector<error>{error::operation_canceled, error{}, error{}, error::operation_canceled,
                                     error::operation_canceled, error::operation_canceled}));
}

#endif // RELOCO_HAS_COROUTINES

} // namespace

#endif // RELOCO_IO_HAS_DEFAULT_PLATFORM
