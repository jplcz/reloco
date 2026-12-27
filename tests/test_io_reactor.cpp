// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/cell.hpp>
#include <reloco/io/manual_platform.hpp>
#include <reloco/io/reactor.hpp>
#include <reloco/scope.hpp>

#include <atomic>
#include <cstddef>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

using reloco::duration;
using reloco::io::io_events;
using reloco::io::manual_platform;
using reloco::io::manual_source;
using reloco::io::trigger;
using reactor = reloco::io::basic_reactor<manual_platform>;

const io_events readable = io_events::readable();
const io_events writable = io_events::writable();

// Callbacks run, from a run/poll result (reloco does not dereference a temporary result).
std::size_t ran(reloco::result<std::size_t> r) {
  EXPECT_TRUE(r.has_value());
  return r.has_value() ? r.value() : 0U;
}

class IoReactorTest : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }

  void advance(duration d) const { manual_platform::advance(r.backend(), d); }

  reactor r;
};

} // namespace

TEST_F(IoReactorTest, LevelTriggeredWatchRunsWhileReady) {
  manual_source rx;
  const test_cell<int> runs{0};
  const test_cell<io_events> seen{};
  reactor::watch w;
  w.on_ready([&runs, &seen](io_events ev) noexcept {
    ++*runs;
    *seen = ev;
  });
  ASSERT_TRUE(w.arm(r, &rx, readable));
  EXPECT_EQ(rx.hooked(), 1U);
  EXPECT_EQ(r.outstanding_work(), 1U);

  ASSERT_EQ(ran(r.poll()), 0U); // not ready
  rx.set(readable | writable);
  ASSERT_EQ(ran(r.poll_one()), 1U);
  EXPECT_EQ(*seen, readable); // only what it asked for
  // Still ready: level triggering reports it again on every run.
  ASSERT_EQ(ran(r.poll_one()), 1U);
  ASSERT_EQ(ran(r.poll_one()), 1U);
  EXPECT_EQ(*runs, 3);
  rx.clear(readable);
  ASSERT_EQ(ran(r.poll()), 1U); // the repoll queued before the clear still runs once...
  ASSERT_EQ(ran(r.poll()), 0U); // ...and then nothing
  // error and hangup are reported whatever the interest.
  rx.set(io_events::hangup());
  ASSERT_EQ(ran(r.poll_one()), 1U);
  EXPECT_TRUE(seen->is_hangup());
  EXPECT_TRUE(w.cancel());
  EXPECT_EQ(rx.hooked(), 0U);
  EXPECT_EQ(r.outstanding_work(), 0U);
}

TEST_F(IoReactorTest, AlreadyReadySourceIsReportedOnArm) {
  manual_source rx;
  rx.set(readable);
  const test_cell<int> runs{0};
  reactor::watch w;
  w.on_ready([&runs](io_events) noexcept { ++*runs; });
  ASSERT_TRUE(w.arm(r, &rx, readable, trigger::edge));
  ASSERT_EQ(ran(r.poll()), 1U);
  ASSERT_EQ(ran(r.poll()), 0U); // edge: no repoll while it stays ready
  rx.pulse(readable);
  rx.pulse(readable); // two wakeups before the reactor runs: one callback
  ASSERT_EQ(ran(r.poll()), 1U);
  EXPECT_EQ(*runs, 2);
}

TEST_F(IoReactorTest, OneshotFiresOnceUntilRearmed) {
  manual_source rx;
  const test_cell<int> runs{0};
  reactor::watch w;
  w.on_ready([&runs](io_events) noexcept { ++*runs; });
  ASSERT_TRUE(w.arm(r, &rx, readable, trigger::oneshot));
  rx.set(readable);
  ASSERT_EQ(ran(r.poll()), 1U);
  EXPECT_FALSE(w.armed());
  EXPECT_TRUE(w.attached());
  EXPECT_EQ(r.outstanding_work(), 0U); // a fired oneshot is no longer work
  rx.pulse(readable);
  ASSERT_EQ(ran(r.poll()), 0U); // disarmed: dropped
  // Rearming reports the source if it is still ready.
  ASSERT_TRUE(w.rearm(readable));
  ASSERT_EQ(ran(r.poll()), 1U);
  EXPECT_EQ(*runs, 2);
}

TEST_F(IoReactorTest, CancelDropsReadinessNotYetDispatched) {
  manual_source rx;
  const test_cell<int> runs{0};
  reactor::watch w;
  w.on_ready([&runs](io_events) noexcept { ++*runs; });
  ASSERT_TRUE(w.arm(r, &rx, readable));
  rx.set(readable); // noticed, queued, not dispatched
  EXPECT_TRUE(w.cancel());
  ASSERT_EQ(ran(r.poll()), 0U);
  EXPECT_EQ(*runs, 0);
  EXPECT_FALSE(w.cancel());

  // Re-arming the same watch works after a cancel.
  ASSERT_TRUE(w.arm(r, &rx, readable));
  ASSERT_EQ(ran(r.poll_one()), 1U);
  EXPECT_EQ(*runs, 1);
}

TEST_F(IoReactorTest, CallbacksMayDestroyTheirOwnObject) {
  RELOCO_UNSAFE("test code: values are checked present before they are dereferenced") {
    manual_source rx;
    rx.set(readable);
    const test_cell<std::optional<reactor::watch>> w{};
    w->emplace();
    (*w)->on_ready([&w](io_events) noexcept { w->reset(); }); // level: would be repolled if it survived
    ASSERT_TRUE((*w)->arm(r, &rx, readable));
    ASSERT_EQ(ran(r.poll()), 1U);
    EXPECT_FALSE(w->has_value());
    EXPECT_EQ(rx.hooked(), 0U);
    EXPECT_EQ(r.outstanding_work(), 0U);

    const test_cell<std::optional<reactor::timer>> t{};
    t->emplace();
    (*t)->on_expiry([&t]() noexcept { t->reset(); });
    (*t)->start_periodic(r, duration::from_millis(10));
    ASSERT_EQ(ran(r.run()), 1U); // out of work once the timer is gone
    EXPECT_FALSE(t->has_value());

    const test_cell<std::optional<reactor::completion>> c{};
    c->emplace(r);
    (*c)->on_run([&c]() noexcept { c->reset(); });
    (*c)->post();
    ASSERT_EQ(ran(r.poll()), 1U);
    EXPECT_FALSE(c->has_value());
  }
}

TEST_F(IoReactorTest, DestroyingAnArmedObjectCancelsIt) {
  manual_source rx;
  rx.set(readable);
  {
    reactor::watch w;
    w.on_ready([](io_events) noexcept {});
    ASSERT_TRUE(w.arm(r, &rx, readable));
    reactor::timer t;
    t.on_expiry([]() noexcept {});
    t.start_after(r, duration::from_secs(1));
    reactor::completion c(r);
    c.on_run([]() noexcept {});
    c.post();
    EXPECT_EQ(r.outstanding_work(), 3U);
  }
  EXPECT_EQ(r.outstanding_work(), 0U);
  EXPECT_EQ(rx.hooked(), 0U);
  ASSERT_EQ(ran(r.poll()), 0U);
}

TEST_F(IoReactorTest, CompletionsCoalesceAndCanBeTakenBack) {
  const test_cell<int> runs{0};
  reactor::completion c(r);
  c.on_run([&runs]() noexcept { ++*runs; });
  EXPECT_TRUE(c.post());
  EXPECT_FALSE(c.post()); // already queued
  ASSERT_EQ(ran(r.poll()), 1U);
  EXPECT_EQ(*runs, 1);

  EXPECT_TRUE(c.post());
  EXPECT_TRUE(c.cancel());
  EXPECT_FALSE(c.cancel());
  ASSERT_EQ(ran(r.poll()), 0U);
  EXPECT_EQ(r.outstanding_work(), 0U);

  // Re-posting from its own callback runs it again later, not recursively.
  int left = 3;
  reactor::completion again(r);
  again.on_run([&left](const reactor::completion &self) noexcept {
    if (--left > 0) {
      self.post();
    }
  });
  again.post();
  ASSERT_EQ(ran(r.run()), 3U);
}

TEST_F(IoReactorTest, DispatchOrderIsReadinessOrder) {
  manual_source a, b;
  const test_cell<std::string> order{};
  reactor::watch wa, wb;
  wa.on_ready([&order](io_events) noexcept { *order += 'a'; });
  wb.on_ready([&order](io_events) noexcept { *order += 'b'; });
  reactor::completion c(r);
  c.on_run([&order]() noexcept { *order += 'c'; });
  ASSERT_TRUE(wa.arm(r, &a, readable, trigger::edge));
  ASSERT_TRUE(wb.arm(r, &b, readable, trigger::edge));
  b.pulse(readable);
  c.post();
  a.pulse(readable);
  ASSERT_EQ(ran(r.poll()), 3U);
  EXPECT_EQ(*order, "bca");
}

TEST_F(IoReactorTest, TimersFireInDeadlineThenStartOrder) {
  const test_cell<std::string> order{};
  reactor::timer t1, t2, t3, t4;
  t1.on_expiry([&order]() noexcept { *order += '1'; });
  t2.on_expiry([&order]() noexcept { *order += '2'; });
  t3.on_expiry([&order]() noexcept { *order += '3'; });
  t4.on_expiry([&order]() noexcept { *order += '4'; });
  const auto start = r.now();
  t1.start_after(r, duration::from_millis(30));
  t2.start_after(r, duration::from_millis(10));
  t3.start_after(r, duration::from_millis(20));
  t4.start_after(r, duration::from_millis(10)); // same deadline as t2, started later
  ASSERT_EQ(ran(r.run()), 4U);                  // simulated time: returns at once
  EXPECT_EQ(*order, "2431");
  EXPECT_EQ(r.now() - start, duration::from_millis(30));

  // Restarting moves a pending timer; cancelling removes it.
  t1.start_after(r, duration::from_millis(5));
  t1.start_after(r, duration::from_millis(50));
  t2.start_after(r, duration::from_millis(1));
  EXPECT_TRUE(t2.cancel());
  EXPECT_FALSE(t2.cancel());
  ASSERT_EQ(ran(r.run_for(duration::from_millis(40))), 0U); // t1 not due yet
  EXPECT_TRUE(t1.pending());
  ASSERT_EQ(ran(r.run()), 1U);
  EXPECT_EQ(*order, "24311");
}

TEST_F(IoReactorTest, PeriodicTimersDoNotDriftAndCountOverruns) {
  const test_cell<std::vector<std::uint64_t>> overruns{};
  const test_cell<std::vector<duration>> at{};
  // The callback cancels its own timer, which it is handed.
  const reloco::instant start = r.now();
  reactor::timer t;
  t.on_expiry([this, &start, &overruns, &at](const reactor::timer &self) noexcept {
    overruns->push_back(self.overruns());
    at->push_back(r.now() - start);
    if (at->size() == 2) {
      manual_platform::advance(r.backend(), duration::from_millis(35)); // a slow callback
    }
    if (at->size() == 4) {
      (void)self.cancel();
    }
  });
  t.start_periodic(r, duration::from_millis(10));
  ASSERT_EQ(ran(r.run()), 4U);
  EXPECT_EQ(*at, (std::vector<duration>{duration::from_millis(10), duration::from_millis(20), duration::from_millis(55),
                                        duration::from_millis(60)}));
  EXPECT_EQ(*overruns, (std::vector<std::uint64_t>{0, 0, 2, 0})); // 30 and 40 missed; 50 runs late at 55
}

TEST_F(IoReactorTest, RunReturnsWhenOutOfWorkUnlessGuarded) {
  ASSERT_EQ(ran(r.run()), 0U); // nothing at all

  // A guard keeps run() waiting; the idle hook stands in for another thread posting work, then letting go.
  const test_cell<int> runs{0};
  reactor::completion c(r);
  c.on_run([&runs]() noexcept { ++*runs; });
  std::optional<reactor::work_guard> guard;
  guard.emplace(r);
  int idle = 0;
  auto hook = [&idle, &c, &guard]() noexcept {
    if (++idle == 1) {
      c.post();
    } else {
      guard.reset();
    }
  };
  ASSERT_EQ(ran(manual_platform::with_idle(r.backend(), hook, [&on = std::as_const(r)] { return on.run(); })), 1U);
  EXPECT_EQ(*runs, 1);
  EXPECT_EQ(idle, 2);
}

TEST_F(IoReactorTest, NotifyWakesAWaitingReactor) {
  manual_source rx;
  const test_cell<int> runs{0};
  reactor::watch w;
  w.on_ready([&runs](const reactor::watch &self, io_events) noexcept {
    ++*runs;
    (void)self.cancel();
  });
  ASSERT_TRUE(w.arm(r, &rx, readable));
  // The reactor has nothing to do and sleeps; the "interrupt handler" makes the source ready.
  auto hook = [&rx]() noexcept { rx.set(readable); };
  ASSERT_EQ(ran(manual_platform::with_idle(r.backend(), hook, [&on = std::as_const(r)] { return on.run(); })), 1U);
  EXPECT_EQ(*runs, 1);
}

TEST_F(IoReactorTest, StopAndRestart) {
  const test_cell<int> runs{0};
  reactor::timer t;
  t.on_expiry([&runs, this]() noexcept {
    ++*runs;
    r.stop();
  });
  t.start_periodic(r, duration::from_millis(1));
  ASSERT_EQ(ran(r.run()), 1U);
  EXPECT_TRUE(r.stopped());
  ASSERT_EQ(ran(r.run()), 0U); // stays stopped
  r.restart();
  ASSERT_EQ(ran(r.run()), 1U);
  EXPECT_EQ(*runs, 2);
  (void)t.cancel();
}

TEST_F(IoReactorTest, Errors) {
  reactor closed;
  EXPECT_EQ(closed.poll().error(), reloco::error::not_initialized);
  EXPECT_EQ(r.open().error(), reloco::error::busy);

  manual_source rx;
  reactor::watch w;
  EXPECT_EQ(w.arm(r, &rx, readable).error(), reloco::error::invalid_argument); // no callback
  w.on_ready([](io_events) noexcept {});
  EXPECT_EQ(w.rearm(readable).error(), reloco::error::invalid_state);              // not attached
  EXPECT_EQ(w.arm(r, nullptr, readable).error(), reloco::error::invalid_argument); // platform refused
  EXPECT_FALSE(w.attached());
  EXPECT_EQ(r.outstanding_work(), 0U);
  ASSERT_TRUE(w.arm(r, &rx, readable));
  EXPECT_EQ(w.arm(r, &rx, readable).error(), reloco::error::busy);
  (void)w.cancel();

  // A run with no deadline and no idle hook would sleep forever on this platform.
  reactor::completion c(r);
  c.on_run([]() noexcept {});
  reactor::work_guard guard(r);
  EXPECT_EQ(r.run().error(), reloco::error::timed_out);
}

TEST_F(IoReactorTest, PostFromAnotherThread) {
  static constexpr int posts = 1000; // static: MSVC will not use a local constexpr in a capture-less lambda
  std::atomic<int> runs{0};
  reactor::completion c(r);
  c.on_run([&runs]() noexcept { runs.fetch_add(1); });
  std::atomic<bool> done{false};
  const auto p = c.poster(); // the part of the completion another thread may use
  auto poster_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto poster = s.spawn([&p, &done]() noexcept {
      for (int i = 0; i < posts; ++i) {
        while (!p.post()) {
          std::this_thread::yield(); // still queued from the last post
        }
      }
      done.store(true);
    });
    ASSERT_TRUE(poster.has_value());
    while (!done.load() || r.outstanding_work() != 0) {
      (void)r.poll();
    }
  });
  ASSERT_TRUE(poster_scope.has_value());
  EXPECT_EQ(runs.load(), posts);
}

TEST_F(IoReactorTest, NextExpiryForExternallyDrivenReactors) {
  EXPECT_FALSE(r.next_expiry().has_value());
  const test_cell<int> runs{0};
  reactor::timer a, b;
  a.on_expiry([&runs]() noexcept { ++*runs; });
  b.on_expiry([&runs]() noexcept { ++*runs; });
  a.start_after(r, duration::from_millis(30));
  b.start_after(r, duration::from_millis(10));
  ASSERT_TRUE(r.next_expiry().has_value());
  EXPECT_EQ(*r.next_expiry(), b.deadline());
  // Driven the way a kernel callout would: sleep until next_expiry, then poll.
  while (auto at = r.next_expiry()) {
    advance(*at - r.now());
    (void)r.poll();
  }
  EXPECT_EQ(*runs, 2);
}

TEST_F(IoReactorTest, CancelSignalRunsConnectedSlots) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    reactor::cancel_signal sig(r);
    const test_cell<std::string> order{};
    reactor::cancel_slot a, b, late;
    a.on_cancel([&order]() noexcept { *order += 'a'; });
    b.on_cancel([&order]() noexcept { *order += 'b'; });
    late.on_cancel([&order]() noexcept { *order += 'L'; });
    a.connect(sig);
    b.connect(sig);
    EXPECT_EQ(ran(r.poll()), 0U); // nothing emitted
    EXPECT_TRUE(sig.emit());
    EXPECT_FALSE(sig.emit()); // sticky: emitting again does nothing
    EXPECT_TRUE(sig.emitted());
    EXPECT_EQ(ran(r.poll()), 2U);
    EXPECT_EQ(order->size(), 2U);
    EXPECT_EQ(ran(r.poll()), 0U); // once per emit
    // Connected after the emit: runs at once.
    late.connect(sig);
    EXPECT_EQ(ran(r.poll()), 1U);
    EXPECT_EQ(order->back(), 'L');
    // reset: usable again.
    sig.reset();
    EXPECT_FALSE(sig.emitted());
    EXPECT_EQ(ran(r.poll()), 0U);
    EXPECT_TRUE(sig.emit());
    EXPECT_EQ(ran(r.poll()), 3U);
    EXPECT_TRUE(a.connected());
    EXPECT_FALSE(a.disconnect()); // everything already ran: no callback was still to come
    EXPECT_FALSE(a.connected());
    (void)b.disconnect();
    (void)late.disconnect();
  }
}

TEST_F(IoReactorTest, CancelSlotDisconnectDropsAQueuedCallback) {
  reactor::cancel_signal sig(r);
  const test_cell<int> runs{0};
  reactor::cancel_slot s;
  s.on_cancel([&runs]() noexcept { ++*runs; });
  s.connect(sig);
  sig.emit();
  EXPECT_EQ(ran(r.poll_one()), 1U);
  EXPECT_EQ(*runs, 1);
  sig.reset();
  sig.emit();
  // Emitted, slots not yet fanned out: disconnecting first means no callback.
  EXPECT_FALSE(s.disconnect()); // nothing was queued yet, but it is disconnected now
  EXPECT_EQ(ran(r.poll()), 0U);
  EXPECT_EQ(*runs, 1);
  EXPECT_FALSE(s.connected());
}

TEST_F(IoReactorTest, CancelSlotCancelsAnOperation) {
  // The typical use: a read with a timeout. Whichever comes first cancels the other.
  manual_source rx;
  const test_cell<std::string> what{};
  reactor::cancel_signal timed_out(r);
  reactor::timer deadline;
  reactor::watch w;
  reactor::cancel_slot stop_read;
  // Each callback is set before another one borrows its object.
  deadline.on_expiry([&timed_out]() noexcept { timed_out.emit(); });
  w.on_ready([&what, &deadline](io_events) noexcept {
    *what = "read";
    (void)deadline.cancel();
  });
  stop_read.on_cancel([&what, &w]() noexcept {
    *what = "timeout";
    (void)w.cancel();
  });
  ASSERT_TRUE(w.arm(r, &rx, readable, trigger::oneshot));
  stop_read.connect(timed_out);
  deadline.start_after(r, duration::from_secs(5));
  EXPECT_EQ(ran(r.run()), 2U); // the expiry, then the slot; then nothing is left
  EXPECT_EQ(*what, "timeout");
  EXPECT_FALSE(w.attached());
  (void)stop_read.disconnect();
}

TEST_F(IoReactorTest, SlotMayDestroyItselfFromItsCallback) {
  RELOCO_UNSAFE("test code: values are checked present before they are dereferenced") {
    reactor::cancel_signal sig(r);
    const test_cell<std::optional<reactor::cancel_slot>> s{};
    s->emplace();
    (*s)->on_cancel([&s]() noexcept { s->reset(); });
    (*s)->connect(sig);
    sig.emit();
    EXPECT_EQ(ran(r.poll()), 1U);
    EXPECT_FALSE(s->has_value());
  }
}

TEST_F(IoReactorTest, TimeoutSignalEmitsWhenTimeRunsOut) {
  manual_source rx;
  reactor::timeout_signal timeout(r);
  // Declared before the object whose callback captures it: the callback must not outlive it.
  // Shared with the callback, which the slot keeps: a cell, changed through shared access (Rust's Cell).
  reloco::cell<bool> cancelled(false);
  reactor::cancel_slot slot;
  slot.on_cancel([&cancelled]() noexcept { cancelled.set(true); });
  slot.connect(timeout.signal());
  timeout.start_after(duration::from_secs(3));
  EXPECT_EQ(ran(r.run()), 2U); // the timer, then the slot
  EXPECT_TRUE(cancelled.get());
  EXPECT_TRUE(timeout.expired());
  // Restart: cleared and armed again; stopping in time means no emit.
  cancelled.set(false);
  timeout.start_after(duration::from_secs(3));
  EXPECT_FALSE(timeout.expired());
  EXPECT_FALSE(timeout.signal().emitted());
  timeout.stop();
  EXPECT_EQ(ran(r.run()), 0U);
  EXPECT_FALSE(cancelled.get());
  (void)slot.disconnect();
}

TEST_F(IoReactorTest, TimeoutSignalFollowsALinkedSignal) {
  reactor::cancel_signal outer(r);
  reactor::timeout_signal timeout(r);
  timeout.link(outer);
  timeout.start_after(duration::from_secs(60));
  outer.emit();
  (void)r.poll();
  (void)r.poll();
  EXPECT_TRUE(timeout.signal().emitted());
  EXPECT_FALSE(timeout.expired()); // stopped by the link, not by time
  timeout.stop();
  timeout.unlink();
}

TEST_F(IoReactorTest, CancelDuringPollKeepsNewReadinessForTheNextPass) {
  // a stays ready (level), so after each run it is reported again: for the next pass. b's callback cancels d,
  // which was queued in the same pass; cancelling must not pull a's new report into the pass still running.
  manual_source sa;
  manual_source sb;
  manual_source sd;
  sa.set(readable);
  sb.set(readable);
  sd.set(readable);
  const test_cell<int> a_runs{0};
  const test_cell<int> d_runs{0};
  reactor::watch a;
  reactor::watch d; // before b, whose callback uses it
  reactor::watch b;
  a.on_ready([&a_runs](io_events) noexcept { ++*a_runs; });
  d.on_ready([&d_runs](io_events) noexcept { ++*d_runs; }); // before b's callback borrows d
  b.on_ready([&d](io_events) noexcept { (void)d.cancel(); });
  ASSERT_TRUE(a.arm(r, &sa, readable));
  ASSERT_TRUE(b.arm(r, &sb, readable));
  ASSERT_TRUE(d.arm(r, &sd, readable));

  EXPECT_EQ(ran(r.poll()), 2U); // a and b; d was cancelled before its turn
  EXPECT_EQ(*a_runs, 1);
  EXPECT_EQ(*d_runs, 0);
  EXPECT_EQ(ran(r.poll()), 2U); // a and b again, each once
  EXPECT_EQ(*a_runs, 2);
  (void)a.cancel();
  (void)b.cancel();
}

TEST_F(IoReactorTest, PollerRunsEveryPassUntilStopped) {
  const test_cell<int> rounds{0};
  reactor::poller p;
  p.on_poll([&rounds]() noexcept { ++*rounds; });
  EXPECT_FALSE(p.armed());
  p.start(r);
  EXPECT_TRUE(p.armed());
  EXPECT_EQ(r.outstanding_work(), 1U);
  EXPECT_EQ(ran(r.poll()), 1U);
  EXPECT_EQ(ran(r.poll()), 1U); // once per pass, never twice in one
  EXPECT_EQ(*rounds, 2);
  p.start(r); // already armed: nothing changes
  EXPECT_EQ(r.outstanding_work(), 1U);
  EXPECT_TRUE(p.stop());
  EXPECT_FALSE(p.stop());
  EXPECT_EQ(r.outstanding_work(), 0U);
  EXPECT_EQ(ran(r.poll()), 0U);
  EXPECT_EQ(*rounds, 2);
}

TEST_F(IoReactorTest, RunKeepsPollingUntilThePollerStopsItself) {
  const test_cell<int> rounds{0};
  reactor::poller p;
  p.on_poll([&rounds](const reactor::poller &self) noexcept {
    if (++*rounds == 5) {
      (void)self.stop();
    }
  });
  p.start(r);
  EXPECT_EQ(ran(r.run()), 5U); // never slept: no idle hook was needed
  EXPECT_EQ(*rounds, 5);
  EXPECT_EQ(r.outstanding_work(), 0U);
}

TEST_F(IoReactorTest, WatchesAndTimersFireWhilePolling) {
  struct state {
    const reactor &r;
    manual_source rx;
    bool got = false;
    bool fired = false;
    int rounds = 0;
  };
  const test_cell<state> st([this] { return state{r, {}}; });
  reactor::watch w;
  w.on_ready([&st](reloco::io::io_events) noexcept {
    st->got = true;
    st->rx.clear(readable);
  });
  ASSERT_TRUE(w.arm(r, &st->rx, readable, trigger::oneshot));
  reactor::timer t;
  t.on_expiry([&st]() noexcept { st->fired = true; });
  t.start_after(r, duration::from_millis(3));
  reactor::poller p;
  p.on_poll([&st, &w](const reactor::poller &self) noexcept {
    ++st->rounds;
    if (st->rounds == 2) {
      st->rx.set(readable); // a device the poller serves raised a line the reactor watches
    }
    manual_platform::advance(st->r.backend(), duration::from_millis(1)); // time passes between rounds
    if (st->got && st->fired) {
      (void)self.stop();
      (void)w.cancel();
    }
  });
  p.start(r);
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(st->got);
  EXPECT_TRUE(st->fired);
  EXPECT_GE(st->rounds, 3);
  EXPECT_LE(st->rounds, 5);
}

TEST_F(IoReactorTest, PollerTakesTurnsWithReadyWork) {
  const test_cell<std::string> order{};
  reactor::completion c(r);
  c.on_run([&order](const reactor::completion &self) noexcept {
    *order += 'c';
    if (order->size() < 6) {
      (void)self.post(); // always ready again
    }
  });
  reactor::poller p;
  p.on_poll([&order](const reactor::poller &self) noexcept {
    *order += 'p';
    if (order->size() >= 6) {
      (void)self.stop();
    }
  });
  (void)c.post();
  p.start(r);
  ASSERT_TRUE(r.run());
  // Round robin: neither runs twice while the other waits, whichever went first.
  EXPECT_GE(order->size(), 6U);
  EXPECT_EQ(order->find("cc"), std::string::npos) << *order;
  EXPECT_EQ(order->find("pp"), std::string::npos) << *order;
}

TEST_F(IoReactorTest, DestroyingAnArmedPollerReleasesItsWork) {
  {
    reactor::poller p;
    p.on_poll([]() noexcept {});
    p.start(r);
    EXPECT_EQ(r.outstanding_work(), 1U);
  }
  EXPECT_EQ(r.outstanding_work(), 0U);
  EXPECT_EQ(ran(r.poll()), 0U);
}

TEST_F(IoReactorTest, EventWakesEveryWaiterAndStaysSet) {
  reactor::event ev(r);
  const test_cell<int> a{0};
  const test_cell<int> b{0};
  reactor::event_waiter wa(r);
  reactor::event_waiter wb(r);
  wa.on_set([&a]() noexcept { ++*a; });
  wb.on_set([&b]() noexcept { ++*b; });
  wa.wait(ev);
  wb.wait(ev);
  EXPECT_TRUE(wa.waiting());
  EXPECT_EQ(r.outstanding_work(), 2U); // waiters keep run() going
  EXPECT_EQ(ran(r.poll()), 0U);
  EXPECT_FALSE(ev.is_set());
  ev.set();
  EXPECT_TRUE(ev.is_set());
  EXPECT_FALSE(wa.waiting());
  EXPECT_EQ(ran(r.poll()), 2U);
  EXPECT_EQ(*a + *b, 2);
  wa.wait(ev); // already set: posted at once
  EXPECT_EQ(ran(r.poll()), 1U);
  EXPECT_EQ(*a, 2);
  ev.reset();
  wa.wait(ev);
  EXPECT_TRUE(wa.waiting());
  EXPECT_TRUE(wa.cancel());
  EXPECT_FALSE(wa.cancel());
  ev.set();
  EXPECT_EQ(ran(r.poll()), 0U);
  EXPECT_EQ(r.outstanding_work(), 0U);
}

TEST_F(IoReactorTest, EventDroppedOrWaiterDroppedLeavesNothingBehind) {
  const test_cell<int> runs{0};
  {
    reactor::event ev(r);
    reactor::event_waiter w(r);
    w.on_set([&runs]() noexcept { ++*runs; });
    {
      reactor::event_waiter gone(r);
      gone.on_set([&runs]() noexcept { ++*runs; });
      gone.wait(ev);
    } // unlinks itself
    w.wait(ev);
    ev.set();
  } // the waiter's posted callback is taken back with it
  EXPECT_EQ(ran(r.poll()), 0U);
  EXPECT_EQ(*runs, 0);
  EXPECT_EQ(r.outstanding_work(), 0U);
}
