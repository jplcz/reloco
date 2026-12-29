// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// retry.hpp and io/retry.hpp. Built as C++17 and as C++20.

#include "run_ready.hpp"
#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/io/coroutine.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/retry.hpp>
#include <reloco/retry.hpp>

#include <utility>
#include <vector>

namespace retry_tests {

using reloco::circuit_breaker;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::result;
using reloco::retry_backoff;
using reloco::retry_options;
using reloco::retry_policy;

retry_options quick(std::uint32_t retries, bool jitter = false) {
  retry_options o;
  o.pauses = retry_backoff(duration::from_millis(2), duration::from_millis(8), retries);
  o.jitter = jitter;
  return o;
}

TEST(RetryPolicy, Pauses) {
  const instant t{};
  retry_policy p(quick(4), t, 1);
  for (const unsigned ms : {2U, 4U, 8U, 8U}) {
    EXPECT_EQ(p.next(error::timed_out, t).value_or(duration()), duration::from_millis(ms));
  }
  EXPECT_FALSE(p.next(error::timed_out, t).has_value());
  EXPECT_EQ(p.retries(), 4U);
  retry_policy q(quick(4), t, 1);
  EXPECT_FALSE(q.next(error::not_found, t).has_value());
  retry_policy random(quick(50, true), t, 7);
  bool differs = false;
  for (int i = 0; i < 50; ++i) {
    const auto d = random.next(error::busy, t);
    ASSERT_TRUE(d.has_value());
    EXPECT_LE(*d, duration::from_millis(8));
    differs = differs || *d != duration::from_millis(8);
  }
  EXPECT_TRUE(differs);
}

TEST(RetryPolicy, Limits) {
  const instant t{};
  retry_options o = quick(retry_backoff::unlimited);
  EXPECT_FALSE(retry_policy(o, t, 1).limit(t).has_value());
  o.deadline = duration::from_millis(5);
  o.attempt_timeout = duration::from_millis(3);
  retry_policy p(o, t, 1);
  EXPECT_TRUE(p.limit(t) == t + duration::from_millis(3));
  EXPECT_TRUE(p.limit(t + duration::from_millis(4)) == t + duration::from_millis(5));
  EXPECT_TRUE(p.next(error::timed_out, t).has_value());
  EXPECT_FALSE(p.next(error::timed_out, t + duration::from_millis(1)).has_value()); // 4 ms more would be too late
}

TEST(CircuitBreaker, OpensAndCloses) {
  const circuit_breaker b({3, duration::from_secs(10)});
  instant t{};
  b.failed(t);
  b.failed(t);
  b.succeeded();
  b.failed(t);
  b.failed(t);
  EXPECT_TRUE(b.allow(t));
  EXPECT_FALSE(b.is_open());
  b.failed(t);
  EXPECT_TRUE(b.is_open());
  EXPECT_FALSE(b.allow(t + duration::from_secs(9)));
  t = t + duration::from_secs(10);
  EXPECT_TRUE(b.allow(t));  // one of them
  EXPECT_FALSE(b.allow(t)); // the others not
  b.failed(t);
  EXPECT_FALSE(b.allow(t + duration::from_secs(9)));
  EXPECT_TRUE(b.allow(t + duration::from_secs(10)));
  b.succeeded();
  EXPECT_FALSE(b.is_open());
  EXPECT_TRUE(b.allow(t));
}

} // namespace retry_tests

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

namespace retry_tests {

namespace io = reloco::io;
using reactor = io::reactor;
using operation = io::retry_operation<reactor, int>;

struct seen {
  int attempts{0};
  int ends{0};
  int value{0};
  error end{};
};

class IoRetry : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  static auto ending(const test_cell<seen> &s RELOCO_LIFETIMEBOUND) {
    return [&s](result<int> v) noexcept {
      ++s->ends;
      s->value = v ? *v : 0;
      s->end = v ? error{} : v.error();
    };
  }
  reactor r;
};

TEST_F(IoRetry, UntilItSucceeds) {
  const test_cell<seen> s{};
  operation op(r);
  op.start(
      quick(5),
      [&s](operation::attempt a) noexcept {
        ++s->attempts;
        a.finish(s->attempts < 4 ? result<int>(reloco::unexpected(error::connection_refused)) : result<int>(42));
      },
      ending(s));
  EXPECT_TRUE(op.busy());
  ASSERT_TRUE(r.run());
  EXPECT_FALSE(op.busy());
  EXPECT_EQ(s->attempts, 4);
  EXPECT_EQ(s->ends, 1);
  EXPECT_EQ(s->value, 42);
}

TEST_F(IoRetry, GivesUp) {
  for (const auto &[e, attempts] : {std::pair<error, int>{error::connection_reset, 3}, {error::not_found, 1}}) {
    const test_cell<seen> s{};
    operation op(r);
    op.start(
        quick(2),
        [&s, why = e](operation::attempt a) noexcept {
          ++s->attempts;
          a.finish(reloco::unexpected(why));
        },
        ending(s));
    ASSERT_TRUE(r.run());
    EXPECT_EQ(s->attempts, attempts);
    EXPECT_EQ(s->end, e);
  }
}

/** An attempt that takes @p d, unless it is told to stop. */
struct slow_work {
  explicit slow_work(const reactor &r RELOCO_LIFETIMEBOUND) : reactor_(r) {}
  slow_work(const slow_work &) = delete;
  slow_work &operator=(const slow_work &) = delete;
  ~slow_work() = default;
  void begin(operation::attempt a, duration d) const noexcept {
    timer_->on_expiry([this, a]() noexcept {
      (void)slot_->disconnect();
      a.finish(1);
    });
    timer_->start_after(reactor_, d);
    slot_->on_cancel([this, a]() noexcept {
      if (timer_->cancel()) {
        (void)slot_->disconnect();
        a.finish(reloco::unexpected(error::operation_canceled));
      }
    });
    slot_->connect(a.signal());
  }
  const reactor &reactor_;
  const test_cell<reactor::timer> timer_{};
  const test_cell<reactor::cancel_slot> slot_{};
};

TEST_F(IoRetry, TimeForAnAttempt) {
  const test_cell<seen> s{};
  const slow_work work(r);
  operation op(r);
  retry_options o = quick(3);
  o.attempt_timeout = duration::from_millis(5);
  op.start(
      o,
      [&s, &work](operation::attempt a) noexcept {
        ++s->attempts;
        work.begin(a, s->attempts < 3 ? duration::from_secs(60) : duration());
      },
      ending(s));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(s->attempts, 3);
  EXPECT_EQ(s->value, 1);
}

TEST_F(IoRetry, TimeForAll) {
  const test_cell<seen> s{};
  const slow_work work(r);
  operation op(r);
  retry_options o = quick(retry_backoff::unlimited);
  o.deadline = duration::from_millis(30);
  op.start(
      o,
      [&s, &work](operation::attempt a) noexcept {
        ++s->attempts;
        work.begin(a, duration::from_secs(60));
      },
      ending(s));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(s->attempts, 1);
  EXPECT_EQ(s->end, error::timed_out);
}

TEST_F(IoRetry, Cancel) {
  for (const bool pausing : {false, true}) {
    const test_cell<seen> s{};
    const slow_work work(r);
    const reactor::cancel_signal stop(r);
    operation op(r);
    retry_options o = quick(3);
    o.pauses = retry_backoff(duration::from_secs(60), duration::from_secs(60));
    op.start(
        o,
        [&s, &work, pausing](operation::attempt a) noexcept {
          ++s->attempts;
          if (pausing) {
            a.finish(reloco::unexpected(error::busy));
          } else {
            work.begin(a, duration::from_secs(60));
          }
        },
        ending(s), stop);
    ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
    EXPECT_EQ(s->ends, 0);
    (void)stop.emit();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(s->attempts, 1);
    EXPECT_EQ(s->end, error::operation_canceled);
  }
}

TEST_F(IoRetry, Breaker) {
  const circuit_breaker b({2, duration::from_secs(60)});
  const test_cell<seen> s{};
  operation op(r);
  op.start(
      quick(9),
      [&s](operation::attempt a) noexcept {
        ++s->attempts;
        a.finish(reloco::unexpected(error::timed_out));
      },
      ending(s), reloco::nullopt, b);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(s->attempts, 2); // then nobody asks any more
  EXPECT_EQ(s->end, error::try_again);
  EXPECT_TRUE(b.is_open());
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> twice(const reactor &r, const reactor::cancel_signal &shutdown, int &attempts, error &late,
                         bool &good) {
  retry_options o = quick(3);
  o.attempt_timeout = duration::from_millis(5);
  // An event that nobody ever sets: each attempt runs out of time.
  const reactor::event never(r);
  const auto got = co_await io::retry(
      r, o,
      [&r, &never, &attempts](const auto &stop) noexcept {
        ++attempts;
        return io::wait_event(r, never, stop);
      },
      shutdown);
  late = got ? error{} : got.error();
  const reactor::event now(r);
  now.set();
  const auto then =
      co_await io::retry(r, o, [&r, &now](const auto &stop) noexcept { return io::wait_event(r, now, stop); });
  good = then.has_value();
}
TEST_F(IoRetry, Coroutine) {
  const reactor::cancel_signal shutdown(r);
  int attempts = 0;
  error late{};
  bool good = false;
  ASSERT_TRUE(io::spawn(r, twice(r, shutdown, attempts, late, good)));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(late, error::timed_out);
  EXPECT_EQ(attempts, 4);
  EXPECT_TRUE(good);
}
#endif

} // namespace retry_tests

#endif
