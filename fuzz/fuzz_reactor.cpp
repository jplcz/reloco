// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// reloco::io::basic_reactor on manual_platform (hand-driven wait sources, simulated time) against a model.
//
// Objects: 4 sources, 4 watches (level, edge or oneshot), 4 timers (one-shot or periodic) and 4 completions. The
// input is a program of operations: arm/rearm/cancel/destroy watches, set/clear/pulse sources, start/cancel/destroy
// timers, post/cancel/destroy completions, advance the clock, poll, run_for, stop/restart, settle. Callbacks read
// "reactions" from the same input and act from inside the callback: cancel, rearm, restart, post or destroy any
// object (their own included), change a source, stop the reactor.
//
// Checked on every callback: the object is live and armed/pending/posted in the model; a watch's events are within
// its interest (plus error and hangup) and among the events notified since it last ran; a timer never runs before
// its deadline, and a periodic timer's deadlines advance by exactly (1 + overruns) periods; nothing runs twice in
// one poll(); poll and run_for return how many callbacks ran. Checked on every call: cancel() returns whether a
// callback was still to come, post() whether it queued. Checked after "settle" (two polls with reactions off):
// nothing posted is left, no pending timer is due, next_expiry is the earliest deadline, every armed watch with
// events it must deliver has run, outstanding_work counts exactly what is armed, pending or posted, and each
// source has exactly the watches armed on it hooked. At the end everything is cancelled and no work is left.

#include "fuzz_common.hpp"

#include <reloco/io/manual_platform.hpp>
#include <reloco/io/reactor.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

// Build with -DRELOCO_FUZZ_TRACE to print every operation and callback of a failing input.
#ifdef RELOCO_FUZZ_TRACE
#include <cstdio>
#define TRACE(...) std::fprintf(stderr, __VA_ARGS__)
#else
#define TRACE(...) static_cast<void>(0)
#endif

namespace {

namespace io = reloco::io;
using reloco::duration;
using reloco::instant;
using reloco_fuzz::input;
using reactor = io::basic_reactor<io::manual_platform>;
using io::io_events;

constexpr std::size_t count = 4;

struct watch_model {
  bool attached = false;
  bool armed = false;
  io::trigger how = io::trigger::level;
  io_events interest;
  std::size_t source = 0;
  io_events may;  ///< Every event notified since it last ran or was cancelled: a superset of what it may report.
  io_events must; ///< Events it is certain to deliver: a subset.
  int ran_in_poll = 0;
};

struct timer_model {
  bool pending = false;
  instant deadline;
  duration period;
  int ran_in_poll = 0;
};

struct completion_model {
  bool posted = false;
  int ran_in_poll = 0;
};

struct world {
  input *in = nullptr;
  reactor *r = nullptr;
  std::array<io::manual_source, count> *sources = nullptr;
  std::array<std::optional<reactor::watch>, count> watches;
  std::array<std::optional<reactor::timer>, count> timers;
  std::array<std::optional<reactor::completion>, count> completions;
  std::array<watch_model, count> wm{};
  std::array<timer_model, count> tm{};
  std::array<completion_model, count> cm{};
  bool reactions = true;
  bool stopped = false;
  bool in_poll = false;
  std::size_t callbacks = 0;
};

constexpr io_events extra = io_events::error() | io_events::hangup();

io_events filtered(io_events raw, io_events wanted) { return io_events::filter(raw, wanted); }

bool subset(io_events a, io_events b) { return a.without(b).empty(); }

void react(world &w);

// ---- callbacks: copy what they need first, since a reaction may destroy their own object ----------------------------

void on_watch(world &w, std::size_t i, io_events ev) {
  watch_model &m = w.wm[i];
  TRACE("  watch %zu runs ev=%x\n", i, ev.bits());
  RELOCO_FUZZ_CHECK(w.watches[i].has_value() && m.attached && m.armed);
  RELOCO_FUZZ_CHECK(!ev.empty() && subset(ev, m.interest | extra) && subset(ev, m.may));
  RELOCO_FUZZ_CHECK(!w.in_poll || m.ran_in_poll == 0);
  ++m.ran_in_poll;
  ++w.callbacks;
  m.may = io_events();
  m.must = io_events();
  if (m.how == io::trigger::oneshot) {
    m.armed = false;
  }
  react(w);
  // The reactor re-checks a level-triggered source once the callback returned.
  if (w.watches[i].has_value() && m.attached && m.armed && m.how == io::trigger::level) {
    const io_events again = filtered((*w.sources)[m.source].state(), m.interest);
    m.may |= again;
    m.must |= again;
  }
}

void on_timer(world &w, std::size_t i) {
  timer_model &m = w.tm[i];
  TRACE("  timer %zu runs\n", i);
  RELOCO_FUZZ_CHECK(w.timers[i].has_value() && m.pending);
  RELOCO_FUZZ_CHECK(!(w.r->now() < m.deadline)); // never early
  RELOCO_FUZZ_CHECK(!w.in_poll || m.ran_in_poll == 0);
  ++m.ran_in_poll;
  ++w.callbacks;
  if (m.period.is_zero()) {
    m.pending = false;
  } else {
    // The deadlines this run covers: the one due, plus those that passed without a run.
    const std::uint64_t covered = 1U + w.timers[i]->overruns();
    m.deadline = m.deadline + duration::from_nanos(m.period.as_nanos() * covered);
    RELOCO_FUZZ_CHECK(w.timers[i]->deadline() == m.deadline); // no drift
    RELOCO_FUZZ_CHECK(w.timers[i]->pending());
  }
  react(w);
}

void on_completion(world &w, std::size_t i) {
  completion_model &m = w.cm[i];
  TRACE("  completion %zu runs\n", i);
  RELOCO_FUZZ_CHECK(w.completions[i].has_value() && m.posted);
  RELOCO_FUZZ_CHECK(!w.in_poll || m.ran_in_poll == 0);
  ++m.ran_in_poll;
  ++w.callbacks;
  m.posted = false;
  react(w);
}

// ---- operations, from the main program or from a callback -----------------------------------------------------------

reactor::watch &make_watch(world &w, std::size_t i) {
  if (!w.watches[i].has_value()) {
    w.watches[i].emplace();
    w.wm[i] = watch_model{};
    world *pw = &w;
    w.watches[i]->on_ready([pw, i](io_events ev) noexcept { on_watch(*pw, i, ev); });
  }
  return *w.watches[i];
}

reactor::timer &make_timer(world &w, std::size_t i) {
  if (!w.timers[i].has_value()) {
    w.timers[i].emplace();
    w.tm[i] = timer_model{};
    world *pw = &w;
    w.timers[i]->on_expiry([pw, i]() noexcept { on_timer(*pw, i); });
  }
  return *w.timers[i];
}

reactor::completion &make_completion(world &w, std::size_t i) {
  if (!w.completions[i].has_value()) {
    w.completions[i].emplace(*w.r);
    w.cm[i] = completion_model{};
    world *pw = &w;
    w.completions[i]->on_run([pw, i]() noexcept { on_completion(*pw, i); });
  }
  return *w.completions[i];
}

io_events take_events(std::uint8_t b) { return io_events(b & io_events::all_bits); }

/** @brief What a source's wake reports to watch @p i for @p ev (manual_source::wake). */
void notified(world &w, std::size_t src, io_events ev) {
  for (std::size_t i = 0; i < count; ++i) {
    watch_model &m = w.wm[i];
    if (w.watches[i].has_value() && m.attached && m.source == src && !filtered(ev, m.interest).empty()) {
      m.may |= ev;
      // During a pass, readiness for an unarmed watch may join its node already queued in that pass, which the pass
      // then drops on reaching it (a oneshot that fired waits for rearm); queued afresh, it waits for the next pass.
      // Which one happens is the queue's order, so it may be delivered but is not certain to be.
      if (m.armed || !w.in_poll) {
        m.must |= filtered(ev, m.interest);
      }
    }
  }
}

void arm_watch(world &w, std::size_t i, std::size_t src, io_events what, io::trigger how) {
  reactor::watch &x = make_watch(w, i);
  watch_model &m = w.wm[i];
  auto res = x.arm(*w.r, &(*w.sources)[src], what, how);
  if (m.attached) {
    RELOCO_FUZZ_CHECK(!res && res.error() == reloco::error::busy);
    return;
  }
  RELOCO_FUZZ_CHECK_OK(res);
  m = watch_model{true, true, how, what, src, io_events(), io_events(), m.ran_in_poll};
  const io_events ready = filtered((*w.sources)[src].state(), what);
  m.may |= ready;
  m.must |= ready;
}

void rearm_watch(world &w, std::size_t i, io_events what, io::trigger how) {
  if (!w.watches[i].has_value()) {
    return;
  }
  watch_model &m = w.wm[i];
  auto res = w.watches[i]->rearm(what, how);
  if (!m.attached) {
    RELOCO_FUZZ_CHECK(!res && res.error() == reloco::error::invalid_state);
    return;
  }
  RELOCO_FUZZ_CHECK_OK(res);
  m.armed = true;
  m.how = how;
  m.interest = what;
  m.must = filtered(m.must, what); // bits outside the new interest are dropped when it runs
  const io_events ready = filtered((*w.sources)[m.source].state(), what);
  m.may |= ready;
  m.must |= ready;
}

void forget_watch(watch_model &m) {
  m.attached = false;
  m.armed = false;
  m.may = io_events();
  m.must = io_events();
}

void cancel_watch(world &w, std::size_t i) {
  if (!w.watches[i].has_value()) {
    return;
  }
  const bool was = w.watches[i]->cancel();
  RELOCO_FUZZ_CHECK(was == w.wm[i].armed);
  forget_watch(w.wm[i]);
  RELOCO_FUZZ_CHECK(!w.watches[i]->attached() && !w.watches[i]->armed());
}

void destroy_watch(world &w, std::size_t i) {
  w.watches[i].reset();
  forget_watch(w.wm[i]);
}

void start_timer(world &w, std::size_t i, std::uint8_t kind, std::uint32_t amount) {
  reactor::timer &t = make_timer(w, i);
  timer_model &m = w.tm[i];
  const instant now = w.r->now();
  switch (kind % 3U) {
  case 0:
    t.start_after(*w.r, duration::from_millis(amount % 2000U));
    m.deadline = now + duration::from_millis(amount % 2000U);
    m.period = duration();
    break;
  case 1: {
    const duration back = duration::from_millis(amount % 500U); // a deadline already passed
    t.start_at(*w.r, now - back);
    m.deadline = now - back;
    m.period = duration();
    break;
  }
  default:
    t.start_periodic(*w.r, duration::from_millis(1U + amount % 700U));
    m.period = duration::from_millis(1U + amount % 700U);
    m.deadline = now + m.period;
    break;
  }
  m.pending = true;
  RELOCO_FUZZ_CHECK(t.pending() && t.deadline() == m.deadline);
}

void cancel_timer(world &w, std::size_t i) {
  if (!w.timers[i].has_value()) {
    return;
  }
  const bool was = w.timers[i]->cancel();
  RELOCO_FUZZ_CHECK(was == w.tm[i].pending);
  w.tm[i].pending = false;
  RELOCO_FUZZ_CHECK(!w.timers[i]->pending());
}

void destroy_timer(world &w, std::size_t i) {
  w.timers[i].reset();
  w.tm[i].pending = false;
}

void post(world &w, std::size_t i) {
  reactor::completion &c = make_completion(w, i);
  const bool queued = c.post();
  RELOCO_FUZZ_CHECK(queued == !w.cm[i].posted);
  w.cm[i].posted = true;
}

void cancel_completion(world &w, std::size_t i) {
  if (!w.completions[i].has_value()) {
    return;
  }
  const bool was = w.completions[i]->cancel();
  RELOCO_FUZZ_CHECK(was == w.cm[i].posted);
  w.cm[i].posted = false;
}

void destroy_completion(world &w, std::size_t i) {
  w.completions[i].reset();
  w.cm[i].posted = false;
}

void change_source(world &w, std::size_t src, std::uint8_t how, io_events ev) {
  io::manual_source &s = (*w.sources)[src];
  switch (how % 3U) {
  case 0:
    s.set(ev);
    notified(w, src, ev);
    break;
  case 1:
    s.clear(ev);
    break;
  default:
    s.pulse(ev);
    notified(w, src, ev);
    break;
  }
}

io::trigger take_trigger(std::uint8_t b) {
  switch (b % 3U) {
  case 0:
    return io::trigger::level;
  case 1:
    return io::trigger::edge;
  default:
    return io::trigger::oneshot;
  }
}

/** @brief One reaction from inside a callback: most often nothing. */
void react(world &w) {
  if (!w.reactions || w.in->size() < 2) {
    return;
  }
  const std::uint8_t op = w.in->take_byte();
  const std::uint8_t arg = w.in->take_byte();
  const std::size_t i = arg % count;
  TRACE("    reaction %u on %zu (arg %u)\n", op % 16U, i, arg);
  switch (op % 16U) {
  case 0:
    cancel_watch(w, i);
    break;
  case 1:
    destroy_watch(w, i);
    break;
  case 2:
    rearm_watch(w, i, take_events(arg >> 2U), take_trigger(op >> 4U));
    break;
  case 3:
    cancel_timer(w, i);
    break;
  case 4:
    destroy_timer(w, i);
    break;
  case 5:
    start_timer(w, i, static_cast<std::uint8_t>(op >> 4U), arg);
    break;
  case 6:
    post(w, i);
    break;
  case 7:
    cancel_completion(w, i);
    break;
  case 8:
    destroy_completion(w, i);
    break;
  case 9:
    change_source(w, i, static_cast<std::uint8_t>(op >> 4U), take_events(arg >> 2U));
    break;
  case 10:
    w.r->stop();
    w.stopped = true;
    break;
  default:
    break; // nothing
  }
}

// ---- running --------------------------------------------------------------------------------------------------------

void start_pass(world &w) {
  for (auto &m : w.wm) {
    m.ran_in_poll = 0;
    if (!m.armed) {
      m.must = io_events(); // queued readiness of an unarmed watch is dropped when the pass reaches it
    }
  }
  for (auto &m : w.tm) {
    m.ran_in_poll = 0;
  }
  for (auto &m : w.cm) {
    m.ran_in_poll = 0;
  }
  w.callbacks = 0;
}

void poll(world &w) {
  start_pass(w);
  w.in_poll = true;
  auto res = w.r->poll();
  w.in_poll = false;
  RELOCO_FUZZ_CHECK_OK(res);
  RELOCO_FUZZ_CHECK(*res == w.callbacks);
}

/** @brief Whether running until a deadline would spin forever: a level-triggered watch whose source stays ready. */
bool would_spin(const world &w) {
  for (std::size_t i = 0; i < count; ++i) {
    const watch_model &m = w.wm[i];
    if (w.watches[i].has_value() && m.armed && m.how == io::trigger::level &&
        !filtered((*w.sources)[m.source].state(), m.interest).empty()) {
      return true;
    }
  }
  return false;
}

void run_for(world &w, duration d) {
  if (would_spin(w)) {
    return;
  }
  w.r->restart();
  w.stopped = false;
  w.reactions = false; // a reaction could make a level source ready and spin the loop
  const instant target = w.r->now() + d;
  start_pass(w);
  auto res = w.r->run_until(target);
  w.reactions = true;
  RELOCO_FUZZ_CHECK_OK(res);
  RELOCO_FUZZ_CHECK(*res == w.callbacks);
  if (w.r->outstanding_work() != 0) {
    RELOCO_FUZZ_CHECK(w.r->now() == target); // with work left, it ran until the deadline
  }
  for (std::size_t i = 0; i < count; ++i) {
    RELOCO_FUZZ_CHECK(!w.tm[i].pending || w.r->now() < w.tm[i].deadline); // everything due has run
    RELOCO_FUZZ_CHECK(!w.cm[i].posted);
  }
}

void settle(world &w) {
  w.r->restart();
  w.stopped = false;
  w.reactions = false;
  poll(w);
  poll(w);
  w.reactions = true;

  std::size_t work = 0;
  std::optional<instant> earliest;
  for (std::size_t i = 0; i < count; ++i) {
    const completion_model &c = w.cm[i];
    RELOCO_FUZZ_CHECK(!c.posted);
    const timer_model &t = w.tm[i];
    if (t.pending) {
      ++work;
      RELOCO_FUZZ_CHECK(w.r->now() < t.deadline); // nothing due is left
      if (!earliest || t.deadline < *earliest) {
        earliest = t.deadline;
      }
    }
    const watch_model &m = w.wm[i];
    if (m.armed) {
      ++work;
      if (!m.must.empty()) {
        // Only a level-triggered watch has events left: the re-check after it ran in the second poll.
        RELOCO_FUZZ_CHECK(m.how == io::trigger::level && m.ran_in_poll == 1);
      }
      if (m.how == io::trigger::level && !filtered((*w.sources)[m.source].state(), m.interest).empty()) {
        RELOCO_FUZZ_CHECK(m.ran_in_poll == 1); // runs every pass while ready
      }
    }
  }
  RELOCO_FUZZ_CHECK(w.r->outstanding_work() == work);
  const auto next = w.r->next_expiry();
  RELOCO_FUZZ_CHECK(next.has_value() == earliest.has_value() && (!next || *next == *earliest));
  for (std::size_t s = 0; s < count; ++s) {
    std::size_t hooked = 0;
    for (std::size_t i = 0; i < count; ++i) {
      hooked += (w.watches[i].has_value() && w.wm[i].attached && w.wm[i].source == s) ? 1U : 0U;
    }
    RELOCO_FUZZ_CHECK((*w.sources)[s].hooked() == hooked);
  }
}

void run(input &in) {
  std::array<io::manual_source, count> sources;
  reactor r;
  RELOCO_FUZZ_CHECK_OK(r.open());
  {
    world w;
    w.in = &in;
    w.r = &r;
    w.sources = &sources;

    while (in.size() >= 3) {
      const std::uint8_t op = in.take_byte();
      const std::uint8_t a = in.take_byte();
      const std::uint8_t b = in.take_byte();
      const std::size_t i = a % count;
      TRACE("op %u on %zu (a %u b %u)\n", op % 20U, i, a, b);
      switch (op % 20U) {
      case 0:
      case 1:
        arm_watch(w, i, (a >> 2U) % count, take_events(b), take_trigger(a >> 4U));
        break;
      case 2:
        rearm_watch(w, i, take_events(b), take_trigger(a >> 4U));
        break;
      case 3:
        cancel_watch(w, i);
        break;
      case 4:
        destroy_watch(w, i);
        break;
      case 5:
      case 6:
        change_source(w, i, static_cast<std::uint8_t>(a >> 2U), take_events(b));
        break;
      case 7:
      case 8:
        start_timer(w, i, static_cast<std::uint8_t>(a >> 2U), b * 7U);
        break;
      case 9:
        cancel_timer(w, i);
        break;
      case 10:
        destroy_timer(w, i);
        break;
      case 11:
        post(w, i);
        break;
      case 12:
        cancel_completion(w, i);
        break;
      case 13:
        destroy_completion(w, i);
        break;
      case 14:
        io::manual_platform::advance(r.backend(), duration::from_millis(b * 4U));
        break;
      case 15:
      case 16: {
        const bool was_stopped = w.stopped;
        poll(w);
        if (was_stopped) {
          RELOCO_FUZZ_CHECK(w.callbacks == 0); // a stopped reactor runs nothing
        }
        break;
      }
      case 17:
        run_for(w, duration::from_millis(b * 8U));
        break;
      case 18:
        if ((a & 1U) != 0) {
          r.stop();
          w.stopped = true;
        } else {
          r.restart();
          w.stopped = false;
        }
        break;
      default:
        settle(w);
        break;
      }
    }
    settle(w);

    for (std::size_t i = 0; i < count; ++i) {
      cancel_watch(w, i);
      cancel_timer(w, i);
      cancel_completion(w, i);
    }
    RELOCO_FUZZ_CHECK(r.outstanding_work() == 0);
  } // the objects go before the reactor and the sources
  for (const auto &s : sources) {
    RELOCO_FUZZ_CHECK(s.hooked() == 0);
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  run(in);
  return 0;
}
