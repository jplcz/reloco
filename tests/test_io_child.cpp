// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// child.hpp, on every platform that watches descriptors. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/io/child.hpp>
#include <reloco/io/epoll_platform.hpp>
#include <reloco/io/kqueue_platform.hpp>
#include <reloco/io/poll_platform.hpp>
#include <reloco/io/select_platform.hpp>
#include <reloco/io/uring_platform.hpp>

#if RELOCO_IO_HAS_POSIX && RELOCO_HAS_POSIX_OS

#include <csignal>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco::result;
using reloco::posix::child;
using reloco::posix::exit_status;
namespace io = reloco::io;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }

result<child> shell(std::string_view script) {
  auto c = reloco::posix::command::create("sh");
  EXPECT_TRUE(c);
  EXPECT_TRUE(c->arg("-c"));
  EXPECT_TRUE(c->arg(script));
  return c->spawn();
}

using platforms = ::testing::Types<
#if RELOCO_IO_HAS_EPOLL
    io::epoll_platform,
#endif
#if RELOCO_IO_HAS_KQUEUE
    io::kqueue_platform,
#endif
#if RELOCO_IO_HAS_URING
    io::uring_platform,
#endif
#if RELOCO_IO_HAS_SELECT
    io::select_platform,
#endif
    io::poll_platform>;

template <typename Platform> class IoChildTest : public ::testing::Test {
protected:
  using reactor = io::basic_reactor<Platform>;
  void SetUp() override {
    if (!r.open()) {
      GTEST_SKIP() << "not available here";
    }
  }
  reactor r;
};
TYPED_TEST_SUITE(IoChildTest, platforms, );

} // namespace

TYPED_TEST(IoChildTest, WaitsForTheEnd) {
  const test_cell slow(shell("sleep 0.05; exit 7"));
  const test_cell killed(shell("kill -KILL $$"));
  ASSERT_TRUE(*slow);
  ASSERT_TRUE(*killed);
  const test_cell<int> code{-1};
  const test_cell<int> signal{-1};
  io::wait_child_operation<typename TestFixture::reactor> a(this->r);
  io::wait_child_operation<typename TestFixture::reactor> b(this->r);
  io::async_wait_child(a, **slow, [&code](result<exit_status> s) noexcept { *code = s ? s->code().value_or(-2) : -3; });
  io::async_wait_child(b, **killed,
                       [&signal](result<exit_status> s) noexcept { *signal = s ? s->signal().value_or(-2) : -3; });
  EXPECT_TRUE(a.busy());
  ASSERT_TRUE(this->r.run());
  EXPECT_EQ(*code, 7);
  EXPECT_EQ(*signal, SIGKILL);
  // It has ended, and says so again.
  *code = -1;
  io::async_wait_child(a, **slow, [&code](result<exit_status> s) noexcept { *code = s ? s->code().value_or(-2) : -3; });
  ASSERT_TRUE(this->r.run());
  EXPECT_EQ(*code, 7);
}

TYPED_TEST(IoChildTest, AnOperationIsReusedForOneChildAfterAnother) {
  std::vector<child> children; // outlive the operation that waits for them
  for (int i = 0; i < 5; ++i) {
    auto c = shell("sleep 0.0" + std::to_string(i) + "; exit 3");
    ASSERT_TRUE(c);
    children.push_back(std::move(*c));
  }
  const test_cell<int> code{-1};
  io::wait_child_operation<typename TestFixture::reactor> op(this->r);
  for (child &c : children) {
    *code = -1;
    io::async_wait_child(op, c, [&code](result<exit_status> s) noexcept { *code = s ? s->code().value_or(-2) : -3; });
    ASSERT_TRUE(this->r.run());
    EXPECT_EQ(*code, 3);
  }
}

TYPED_TEST(IoChildTest, CancellingLeavesTheChildAlone) {
  const test_cell c(shell("exec sleep 30"));
  ASSERT_TRUE(*c);
  const test_cell<int> signal{-1};
  const test_cell<error> got{};
  typename TestFixture::reactor::cancel_signal stop(this->r);
  io::wait_child_operation<typename TestFixture::reactor> op(this->r);
  io::async_wait_child(op, **c, [&got](result<exit_status> s) noexcept { *got = error_of(s); }, stop);
  (void)stop.emit();
  ASSERT_TRUE(this->r.run());
  EXPECT_EQ(*got, error::operation_canceled);
  auto still = (*c)->try_wait();
  ASSERT_TRUE(still);
  EXPECT_FALSE(still->has_value());

  ASSERT_TRUE((*c)->kill());
  io::async_wait_child(op, **c,
                       [&signal](result<exit_status> s) noexcept { *signal = s ? s->signal().value_or(-2) : -3; });
  ASSERT_TRUE(this->r.run());
  EXPECT_EQ(*signal, SIGKILL);
}

#if RELOCO_HAS_COROUTINES

namespace {
template <typename Reactor> reloco::task<int> run_two(const Reactor &r) {
  auto first = shell("sleep 0.02; exit 1");
  auto second = shell("exit 2");
  child a = co_await std::move(first);
  child b = co_await std::move(second);
  auto x = co_await io::async_wait_child(r, a);
  auto y = co_await io::async_wait_child(r, b);
  const exit_status sa = co_await std::move(x);
  const exit_status sb = co_await std::move(y);
  co_return sa.code().value_or(-1) * 10 + sb.code().value_or(-1);
}
} // namespace

TYPED_TEST(IoChildTest, Coroutine) {
  int got = 0;
  ASSERT_TRUE(io::spawn(this->r, run_two(this->r), [&got](result<int> v) noexcept { got = v ? *v : -1; }));
  ASSERT_TRUE(this->r.run());
  EXPECT_EQ(got, 12);
}

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_POSIX && RELOCO_HAS_POSIX_OS
