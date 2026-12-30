// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once
// std-interop-file: only for tests on a hosted system, and reloco's own types are what it tests

/** @file engine.hpp
 * @brief What runs the threads of `model.hpp`, one at a time, and remembers every store. Not for direct use.
 *
 * One execution is a path of decisions: which thread goes next, and which of the stores that the memory model allows a
 * load returns. The engine runs the body again and again, each time with the next path, depth first.
 *
 * The memory model is that of C++20, with one limit: the stores to one atomic are ordered as they were run. Each
 * thread has a vector clock of what happens before it, and with it the stores it can no longer miss. As the
 * executions run in the order of the seq_cst operations, a seq_cst load sees the newest store that a seq_cst operation
 * wrote or read, or that a seq_cst fence covers.
 */

#if !defined(RELOCO_MODEL_CHECK)
#error "reloco: the model checker needs RELOCO_MODEL_CHECK to be defined for the whole program"
#endif
#if defined(RELOCO_KERNEL) || defined(RELOCO_SHARED)
#error "reloco: RELOCO_MODEL_CHECK is for header-only tests on a hosted system"
#endif

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#if !defined(__cpp_lib_is_constant_evaluated)
#error "reloco: RELOCO_MODEL_CHECK needs C++20"
#endif

#include "../../array.hpp"
#include "../../int_ops.hpp"
#include "../../lifetime.hpp"

namespace reloco::model {

/** @brief What went wrong. */
enum class failure : std::uint8_t {
  none,
  /** @brief A failed `RELOCO_ASSERT`, in the body or in the library. */
  assertion,
  /** @brief Two threads used a `tracked` value, or an object's lifetime, without an order between them. */
  data_race,
  /** @brief Memory was used after it was given back to its allocator, or a `tracked` value after its end. */
  use_after_free,
  /** @brief All threads wait. A lost wake-up shows as this. */
  deadlock,
  /** @brief An execution did not end within `options::max_steps`. A loop that waits has to yield or pause. */
  livelock,
  /** @brief The body did something else when run again: it must depend on nothing but the threads in it. */
  not_repeatable,
};

/** @brief How much to try. */
struct options {
  /** @brief How often one execution may stop a thread that could go on. Most bugs need no more than 2. */
  unsigned preemptions = 2;
  /** @brief Stops after so many executions; the report then says that it is not complete. */
  std::uint64_t max_executions = 1'000'000;
  /** @brief Steps of one execution, before it counts as a livelock. */
  std::uint32_t max_steps = 5'000;
  /** @brief Whether `compare_exchange_weak` may fail for no reason, which counts as a preemption. */
  bool spurious_failures = false;
};

namespace detail {

inline constexpr std::size_t max_threads = 8;
inline constexpr std::size_t max_value = 16;

using clock = array<std::uint32_t, max_threads>;
inline void join(clock &into, const clock &from) noexcept {
  for (std::size_t i = 0; i < max_threads; ++i) {
    into[i] = std::max(into[i], from[i]);
  }
}

/** What a thread knows, and what a release hands on. */
struct knowledge {
  clock before{};           // happens before now
  clock visible{};          // what must be seen from now on: the above, and what seq_cst fences add
  std::uint32_t ordered{0}; // seq_cst operations that a seq_cst fence of ours follows
  void join_with(const knowledge &other) noexcept {
    join(before, other.before);
    join(visible, other.visible);
    ordered = std::max(ordered, other.ordered);
  }
};

struct value_bytes {
  array<unsigned char, max_value> bytes{};
  [[nodiscard]] bool is(const value_bytes &other) const noexcept {
    bool same = true;
    for (std::size_t i = 0; i < max_value; ++i) {
      same = same && bytes[i] == other.bytes[i];
    }
    return same;
  }
};

struct store_record {
  value_bytes value;
  knowledge released;
  clock seen{};             // when each thread first saw it; 0: not yet
  std::uint32_t ordered{0}; // the first seq_cst operation that wrote or read it; 0: none
};

struct location {
  std::vector<store_record> stores;
  clock used{}; // the last use by each thread
  std::size_t size{0};
  std::size_t maker{0};
  std::uint32_t made{0}; // 0: before the execution
  unsigned name{0};
};

struct plain {
  std::size_t writer{0};
  std::uint32_t written{0};
  clock read{};
  bool alive{true};
  unsigned name{0};
};

struct lock_record {
  knowledge released;
  std::size_t owner{max_threads};
  unsigned held{0};    // how often by the owner
  unsigned readers{0}; // how many
  unsigned name{0};
};

enum class state : std::uint8_t { idle, ready, waiting, joining, finished };
enum class wake : std::uint8_t { woken, timed_out };

struct thread_record {
  state now{state::idle};
  bool yielded{false};
  bool may_time_out{false};
  std::uint64_t deadline{0};
  std::uintptr_t waits_for{0};
  wake reason{wake::woken};
  std::uint32_t last_yield{0};
  knowledge knows;
  knowledge at_release_fence;
  knowledge pending; // from relaxed loads, for an acquire fence
};

enum class action : std::uint8_t {
  load,
  store,
  exchange,
  cas_failed,
  fence,
  read,
  write,
  lock,
  unlock,
  wait,
  wake,
  time_out,
  yield,
  start,
  finish,
};

struct event {
  action what;
  std::uint8_t thread;
  std::memory_order order;
  unsigned name;
  std::uint64_t value;
  std::size_t behind; // how many stores newer than what was read
};

struct decision {
  std::uint32_t chosen;
  std::uint32_t count;
};

using job = std::function<void()>;

[[nodiscard]] constexpr bool acquires(std::memory_order o) noexcept {
  return o == std::memory_order_acquire || o == std::memory_order_consume || o == std::memory_order_acq_rel ||
         o == std::memory_order_seq_cst;
}
[[nodiscard]] constexpr bool releases(std::memory_order o) noexcept {
  return o == std::memory_order_release || o == std::memory_order_acq_rel || o == std::memory_order_seq_cst;
}

/** Text, with a count for a line that repeats. */
class lines {
public:
  void add(std::string line) {
    if (line == last_) {
      ++again_;
      return;
    }
    end();
    out_ += line;
    last_ = std::move(line);
    again_ = 1;
  }
  [[nodiscard]] std::string text() {
    end();
    return out_;
  }

private:
  void end() {
    if (again_ > 1) {
      out_ += " (" + std::to_string(again_) + " times)";
    }
    if (again_ != 0) {
      out_ += '\n';
    }
  }

  std::string out_;
  std::string last_;
  std::size_t again_{0};
};

class RELOCO_OWNER engine {
  struct RELOCO_UNSAFE("only the thread whose turn it is uses the engine, and the mutex hands over the turns")
      RELOCO_SEND worker {
    engine *e;
    std::size_t i;
    void operator()() const {
      RELOCO_UNSAFE("the engine outlives its threads") { e->work(i); }
    }
  };

public:
  explicit engine(const options &how) : how_(how) {}
  engine(const engine &) = delete;
  engine &operator=(const engine &) = delete;

  // --- the side of explore() -----------------------------------------------------------------------------------------

  /** Runs body along every path. False after a failure: then the threads stay where they are, for ever, and so must
   * this object. */
  bool run(const job &body) {
    for (std::size_t i = 0; i < max_threads; ++i) {
      RELOCO_UNSAFE("the engine outlives its threads") { workers_.emplace_back(worker{this, i}); }
    }
    bool good = true;
    for (;;) {
      begin_execution();
      {
        std::unique_lock held(m_);
        jobs_[0] = body;
        threads_[0].now = state::ready;
        current_ = 0;
        turn_[0].notify_one();
        done_.wait(held, [this] { return over_; });
      }
      ++executions_;
      good = what_ == failure::none;
      if (!good) {
        break;
      }
      if (!next_path()) {
        complete_ = true;
        break;
      }
      if (executions_ >= how_.max_executions) {
        break;
      }
    }
    if (good) {
      {
        const std::unique_lock held(m_);
        stop_ = true;
        for (std::condition_variable &c : turn_) {
          c.notify_one();
        }
      }
      for (std::thread &w : workers_) {
        w.join();
      }
    } else {
      for (std::thread &w : workers_) {
        w.detach();
      }
    }
    return good;
  }

  [[nodiscard]] failure what() const noexcept { return what_; }
  [[nodiscard]] const std::string &message() const noexcept RELOCO_LIFETIMEBOUND { return message_; }
  [[nodiscard]] std::uint64_t executions() const noexcept { return executions_; }
  [[nodiscard]] bool complete() const noexcept { return complete_; }

  /** What each thread did in the last execution, a line for each step. */
  [[nodiscard]] std::string trace() const {
    lines out;
    for (std::size_t i = 0; i < events_.size(); ++i) {
      if (i == 200 && events_.size() > 400) { // only a loop is this long: its start and its end tell enough
        out.add("...");
        i = events_.size() - 200;
      }
      out.add(described(events_.at(i)));
    }
    return out.text();
  }

  // --- the side of the threads: only the one whose turn it is calls these
  // ---------------------------------------------

  [[noreturn]] void fail(failure what, std::string message) {
    std::unique_lock held(m_);
    what_ = what;
    message_ = std::move(message);
    over_ = true;
    done_.notify_one();
    for (;;) { // the invariants are gone, so nothing may run on
      turn_[current_].wait(held);
    }
  }

  /** Runs the jobs, each on a thread, until all have ended. */
  template <std::size_t N> void run_threads(const array<job, N> &jobs) {
    static_assert(N < max_threads, "model: too many threads");
    if (current_ != 0) {
      fail(failure::not_repeatable, "run_threads: only the body itself can start threads");
    }
    tick();
    for (std::size_t i = 0; i < N; ++i) {
      thread_record t;
      t.knows = threads_[0].knows;
      t.knows.before[i + 1] = std::max(threads_[i + 1].knows.before[i + 1], t.knows.before[i + 1]) + 1;
      t.knows.visible[i + 1] = t.knows.before[i + 1];
      t.now = state::ready;
      threads_[i + 1] = t;
      jobs_[i + 1] = jobs[i];
    }
    threads_[0].now = state::joining;
    joined_ = N;
    switch_away();
    for (std::size_t i = 0; i < N; ++i) {
      const knowledge theirs = threads_[i + 1].knows;
      threads_[0].knows.join_with(theirs);
      threads_[i + 1].now = state::idle;
      jobs_[i + 1] = nullptr;
    }
  }

  [[nodiscard]] value_bytes load(std::uintptr_t at, std::size_t size, const value_bytes &now, std::memory_order order) {
    point();
    use(at, size, now);
    const std::size_t from = choose_store(at, order, std::nullopt);
    note_store(action::load, at, from, order);
    return read_store(at, from, order);
  }

  void store(std::uintptr_t at, std::size_t size, const value_bytes &now, const value_bytes &value,
             std::memory_order order) {
    point();
    use(at, size, now);
    append(at, value, order, knowledge{});
    note_store(action::store, at, newest(at), order);
  }

  /** Any read-modify-write: change(old) is the new value. Gives the old one. */
  template <typename F>
  [[nodiscard]] value_bytes update(std::uintptr_t at, std::size_t size, const value_bytes &now, std::memory_order order,
                                   F &&change) {
    point();
    use(at, size, now);
    const value_bytes old = read_store(at, newest(at), order);
    exchange(at, change(old), order);
    return old;
  }

  /** Whether it exchanged; if not, expected is what was there. */
  [[nodiscard]] bool compare_exchange(std::uintptr_t at, std::size_t size, const value_bytes &now,
                                      value_bytes &expected, const value_bytes &value, std::memory_order good,
                                      std::memory_order bad, bool weak) {
    point();
    use(at, size, now);
    const std::size_t from = choose_store(at, bad, std::optional<value_bytes>(expected));
    const bool same = atomics_.at(at).stores.at(from).value.is(expected);
    bool spurious = false;
    if (same && weak && how_.spurious_failures && preempted_ < how_.preemptions && live() > 1) {
      spurious = decide(2) == 1;
      preempted_ += spurious ? 1U : 0U;
    }
    if (!same || spurious) {
      note_store(action::cas_failed, at, from, bad);
      expected = read_store(at, from, bad);
      return false;
    }
    (void)read_store(at, from, good);
    exchange(at, value, good);
    return true;
  }

  void fence(std::memory_order order) {
    point();
    if (acquires(order)) {
      const knowledge pending = threads_[current_].pending;
      threads_[current_].knows.join_with(pending);
    }
    if (order == std::memory_order_seq_cst) {
      join(threads_[current_].knows.visible, fenced_);
      fenced_ = threads_[current_].knows.visible;
      threads_[current_].knows.ordered = ++ordered_;
    }
    if (releases(order)) {
      const knowledge now = threads_[current_].knows;
      threads_[current_].at_release_fence = now;
    }
    note(action::fence, 0, {}, order, 0);
  }

  /** A new atomic: what was known of its address is over. */
  void made(std::uintptr_t at, std::size_t size, const value_bytes &value) {
    tick();
    location l;
    l.size = size;
    l.maker = current_;
    l.made = time();
    l.name = ++names_;
    l.stores.push_back(store_record{value, {}, {}, 0});
    revive(at, size);
    atomics_.insert_or_assign(at, std::move(l));
  }

  void plain_made(std::uintptr_t at) {
    tick();
    plain p;
    p.name = ++names_;
    if (plains_.count(at) != 0) {
      p.name = plains_.at(at).name;
      if (plains_.at(at).alive) {
        fail(failure::data_race, "a tracked value was constructed where another one still lives");
      }
      check_exclusive(at);
    }
    p.writer = current_;
    p.written = time();
    revive(at, 1);
    plains_.insert_or_assign(at, p);
    note(action::write, p.name, {}, std::memory_order_relaxed, 0);
  }
  void plain_ended(std::uintptr_t at) {
    plain_write(at);
    plains_.at(at).alive = false;
  }
  void plain_read(std::uintptr_t at) {
    tick();
    use_plain(at);
    if (plains_.at(at).written > threads_[current_].knows.before[plains_.at(at).writer]) {
      fail(failure::data_race, race("read", at));
    }
    plains_.at(at).read[current_] = time();
    note(action::read, plains_.at(at).name, {}, std::memory_order_relaxed, 0);
  }
  void plain_write(std::uintptr_t at) {
    tick();
    use_plain(at);
    check_exclusive(at);
    plains_.at(at).writer = current_;
    plains_.at(at).written = time();
    note(action::write, plains_.at(at).name, {}, std::memory_order_relaxed, 0);
  }

  /** Memory from an allocator: nothing is known of it. */
  void allocated(std::uintptr_t at, std::size_t size) {
    forget(atomics_, at, size);
    forget(plains_, at, size);
    forget(locks_, at, size);
    revive(at, size);
  }
  /** Memory back to its allocator, after which nobody may use it, and before which everybody has to be done. */
  void deallocated(std::uintptr_t at, std::size_t size) {
    tick();
    const clock before = threads_[current_].knows.before;
    for (const auto &[where, l] : atomics_) {
      for (std::size_t t = 0; where >= at && where - at < size && t < max_threads; ++t) {
        if (t != current_ && l.used[t] > before[t]) {
          fail(failure::data_race, "thread " + std::to_string(current_) + " frees the memory of a" +
                                       std::to_string(l.name) + ", with no order after its use by thread " +
                                       std::to_string(t));
        }
      }
    }
    allocated(at, size);
    freed_.insert_or_assign(at, size);
  }

  /** To be called before the memory is looked at. */
  void check_alive(std::uintptr_t at) {
    for (const auto &[from, size] : freed_) {
      if (at >= from && at < from + size) {
        fail(failure::use_after_free,
             "thread " + std::to_string(current_) + " uses memory that was given back to its allocator");
      }
    }
  }

  void yield() {
    tick();
    threads_[current_].last_yield = time();
    if (live() == 1) {
      step();
      return;
    }
    threads_[current_].yielded = true;
    note(action::yield, 0, {}, std::memory_order_relaxed, 0);
    step();
    for (std::size_t t = 0; t < max_threads; ++t) {
      if (t != current_) {
        threads_[t].yielded = false;
      }
    }
    switch_away();
  }

  /** As a futex: sleeps if the word, now, is still expected. False if the time ran out. */
  [[nodiscard]] bool futex_wait(std::uintptr_t at, std::size_t size, const value_bytes &now,
                                const value_bytes &expected, bool may_time_out, std::uint64_t nanoseconds) {
    point();
    use(at, size, now);
    threads_[current_].last_yield = time(); // what it saw before is no reason to wait any more
    if (!atomics_.at(at).stores.at(newest(at)).value.is(expected)) {
      return true;
    }
    return sleep(at, may_time_out, nanoseconds);
  }
  void wake_up(std::uintptr_t at, bool all) {
    point();
    array<std::size_t, max_threads> who{};
    std::size_t n = 0;
    for (std::size_t t = 0; t < max_threads; ++t) {
      if (threads_[t].now == state::waiting && threads_[t].waits_for == at) {
        who[n++] = t;
      }
    }
    note(action::wake, 0, {}, std::memory_order_relaxed, 0);
    if (n == 0) {
      return;
    }
    if (!all) {
      who[0] = who[decide(n)];
      n = 1;
    }
    for (std::size_t i = 0; i < n; ++i) {
      threads_[who[i]].now = state::ready;
      threads_[who[i]].reason = wake::woken;
    }
  }

  void lock(std::uintptr_t at, bool shared, bool recursive) {
    point();
    while (!take(at, shared, recursive)) {
      (void)sleep(at, false, 0);
    }
  }
  [[nodiscard]] bool try_lock(std::uintptr_t at, bool shared, bool recursive) {
    point();
    return take(at, shared, recursive);
  }
  void unlock(std::uintptr_t at, bool shared) {
    point();
    unlock_now(at, shared);
  }
  void lock_made(std::uintptr_t at) { locks_.erase(at); }

  /** Gives up the mutex and sleeps, as one step. False if the time ran out. */
  [[nodiscard]] bool condition_wait(std::uintptr_t at, std::uintptr_t mutex, bool may_time_out,
                                    std::uint64_t nanoseconds) {
    point();
    unlock_now(mutex, false);
    const bool woken = sleep(at, may_time_out, nanoseconds);
    while (!take(mutex, false, false)) {
      (void)sleep(mutex, false, 0);
    }
    return woken;
  }

  /** Moves only when a wait times out. */
  [[nodiscard]] std::uint64_t now() const noexcept { return now_; }

private:
  // --- threads
  // --------------------------------------------------------------------------------------------------------

  void work(std::size_t self) {
    for (;;) {
      job j;
      {
        std::unique_lock held(m_);
        turn_[self].wait(held, [&] { return stop_ || (!over_ && current_ == self); });
        if (stop_) {
          return;
        }
        j = jobs_[self];
      }
      note(action::start, 0, {}, std::memory_order_relaxed, 0);
      j();
      tick();
      note(action::finish, 0, {}, std::memory_order_relaxed, 0);
      threads_[self].now = state::finished;
      if (self == 0) {
        const std::unique_lock held(m_);
        over_ = true;
        current_ = max_threads;
        done_.notify_one();
        continue;
      }
      if (--joined_ == 0) {
        threads_[0].now = state::ready;
      }
      const std::size_t next = pick(true);
      const std::unique_lock held(m_);
      current_ = next;
      turn_[next].notify_one();
    }
  }

  [[nodiscard]] std::size_t live() const noexcept {
    std::size_t n = 0;
    for (const thread_record &t : threads_) {
      n += t.now == state::ready || t.now == state::waiting ? 1U : 0U;
    }
    return n;
  }

  void step() {
    if (++steps_ > how_.max_steps) {
      fail(failure::livelock, "an execution did not end after " + std::to_string(how_.max_steps) + " steps");
    }
  }
  void tick() {
    knowledge &k = threads_[current_].knows;
    ++k.before[current_];
    k.visible[current_] = k.before[current_];
  }
  [[nodiscard]] std::uint32_t time() const { return threads_[current_].knows.before[current_]; }

  /** Before every step that others can see: maybe another thread goes first. */
  void point() {
    step();
    if (live() > 1) {
      for (std::size_t t = 0; t < max_threads; ++t) {
        if (t != current_) {
          threads_[t].yielded = false;
        }
      }
      if (preempted_ < how_.preemptions) {
        const std::size_t next = pick(false);
        if (next != current_) {
          ++preempted_;
          hand_over(next);
        }
      }
    }
    tick();
  }

  struct choices {
    array<std::size_t, max_threads> who{};
    std::size_t n{0};
    void add(std::size_t t) { who[n++] = t; }
  };
  /** Those that wait with a time limit, or those that can run, also if they paused. */
  void add_threads(choices &to, bool away, bool timers, bool paused) const {
    for (std::size_t t = 0; t < max_threads; ++t) {
      const thread_record &r = threads_[t];
      const bool fits =
          timers ? r.now == state::waiting && r.may_time_out : r.now == state::ready && (paused || !r.yielded);
      if ((t != current_ || away) && fits) {
        to.add(t);
      }
    }
  }

  /** The next thread. If the current one cannot go on (away), a wait only times out when nothing else can happen. */
  [[nodiscard]] std::size_t pick(bool away) {
    choices next_ones;
    if (!away) {
      next_ones.add(current_);
    }
    add_threads(next_ones, away, false, false);
    if (!away || next_ones.n == 0) {
      add_threads(next_ones, away, true, false);
    }
    if (next_ones.n == 0) { // those that paused have nobody else to wait for
      add_threads(next_ones, away, false, true);
    }
    if (next_ones.n == 0) {
      fail(failure::deadlock, "all threads wait");
    }
    const std::size_t next = next_ones.who[decide(next_ones.n)];
    if (threads_[next].now == state::waiting) {
      threads_[next].now = state::ready;
      threads_[next].reason = wake::timed_out;
      now_ = std::max(now_, threads_[next].deadline);
    }
    threads_[next].yielded = false;
    return next;
  }

  void switch_away() {
    const std::size_t next = pick(true);
    if (next != current_) {
      hand_over(next);
    }
  }
  void hand_over(std::size_t next) {
    std::unique_lock held(m_);
    const std::size_t self = current_;
    current_ = next;
    turn_[next].notify_one();
    turn_[self].wait(held, [&] { return current_ == self && !over_; });
  }

  [[nodiscard]] bool sleep(std::uintptr_t at, bool may_time_out, std::uint64_t nanoseconds) {
    const std::size_t self = current_;
    threads_[self].now = state::waiting;
    threads_[self].waits_for = at;
    threads_[self].may_time_out = may_time_out;
    threads_[self].deadline = now_ + std::min(nanoseconds, ~std::uint64_t{0} - now_);
    note(action::wait, 0, {}, std::memory_order_relaxed, 0);
    switch_away();
    tick();
    const bool woken = threads_[self].reason == wake::woken;
    if (!woken) {
      note(action::time_out, 0, {}, std::memory_order_relaxed, 0);
    }
    return woken;
  }

  // --- paths
  // ----------------------------------------------------------------------------------------------------------

  [[nodiscard]] std::size_t decide(std::size_t count) {
    if (count == 1) {
      return 0;
    }
    if (depth_ == path_.size()) {
      path_.push_back({0, static_cast<std::uint32_t>(count)});
    } else if (path_.at(depth_).count != count) {
      fail(failure::not_repeatable, "the body did something else when it ran again");
    }
    return path_.at(depth_++).chosen;
  }
  [[nodiscard]] bool next_path() {
    while (!path_.empty() && path_.at(path_.size() - 1).chosen + 1 == path_.at(path_.size() - 1).count) {
      path_.resize(path_.size() - 1);
    }
    if (path_.empty()) {
      return false;
    }
    ++path_.at(path_.size() - 1).chosen;
    return true;
  }
  void begin_execution() {
    const std::unique_lock held(m_);
    depth_ = 0;
    steps_ = 0;
    preempted_ = 0;
    names_ = 0;
    ordered_ = 0;
    now_ = 0;
    fenced_ = clock{};
    for (thread_record &t : threads_) {
      t = thread_record{};
    }
    threads_[0].knows.before[0] = 1;
    threads_[0].knows.visible[0] = 1;
    atomics_.clear();
    plains_.clear();
    locks_.clear();
    freed_.clear();
    events_.clear();
    over_ = false;
  }

  // --- memory
  // ---------------------------------------------------------------------------------------------------------

  /** The thread is about to use the atomic there, whose newest value is now. */
  void use(std::uintptr_t at, std::size_t size, const value_bytes &now) {
    check_alive(at);
    if (atomics_.count(at) == 0) { // from before the execution, or not constructed as an atomic
      location l;
      l.size = size;
      l.name = ++names_;
      l.stores.push_back(store_record{now, {}, {}, 0});
      atomics_.insert_or_assign(at, std::move(l));
    }
    if (atomics_.at(at).made > threads_[current_].knows.before[atomics_.at(at).maker]) {
      fail(failure::data_race, "thread " + std::to_string(current_) + " uses a" + std::to_string(atomics_.at(at).name) +
                                   ", with no order after its construction by thread " +
                                   std::to_string(atomics_.at(at).maker));
    }
    atomics_.at(at).used[current_] = time();
  }
  [[nodiscard]] std::size_t newest(std::uintptr_t at) const { return atomics_.at(at).stores.size() - 1; }

  /** The oldest store that a load of this thread may still return. */
  [[nodiscard]] std::size_t oldest_visible(const location &l, std::memory_order order) const {
    const knowledge &k = threads_[current_].knows;
    const bool ordered = order == std::memory_order_seq_cst;
    for (std::size_t i = l.stores.size(); i-- > 1;) {
      const store_record &s = l.stores.at(i);
      if (s.ordered != 0 && (ordered || s.ordered <= k.ordered)) {
        return i;
      }
      for (std::size_t t = 0; t < max_threads; ++t) {
        const std::uint32_t seen = s.seen[t];
        if (seen != 0 && (seen <= k.visible[t] || (ordered && seen <= fenced_[t]))) {
          return i;
        }
      }
    }
    return 0;
  }

  /** Which store a load returns, or a failing compare-exchange: then an older one is not unlike. */
  [[nodiscard]] std::size_t choose_store(std::uintptr_t at, std::memory_order order,
                                         const std::optional<value_bytes> &unlike) {
    std::vector<std::size_t> which{newest(at)};
    const std::size_t oldest = oldest_visible(atomics_.at(at), order);
    for (std::size_t i = newest(at); i-- > oldest;) {
      const store_record &s = atomics_.at(at).stores.at(i);
      // A thread that saw it and then paused gets something newer in the end, or it would wait for ever.
      const bool stale = s.seen[current_] != 0 && s.seen[current_] <= threads_[current_].last_yield;
      if (!stale && !(unlike.has_value() && s.value.is(unlike.value()))) {
        which.push_back(i);
      }
    }
    return which.at(decide(which.size()));
  }

  [[nodiscard]] value_bytes read_store(std::uintptr_t at, std::size_t from, std::memory_order order) {
    const std::uint32_t now = time();
    store_record &s = atomics_.at(at).stores.at(from);
    if (s.seen[current_] == 0) {
      s.seen[current_] = now;
    }
    if (order == std::memory_order_seq_cst && s.ordered == 0) {
      s.ordered = ++ordered_;
    }
    const knowledge released = s.released;
    const value_bytes value = s.value;
    if (acquires(order)) {
      threads_[current_].knows.join_with(released);
    } else {
      threads_[current_].pending.join_with(released);
    }
    return value;
  }

  void exchange(std::uintptr_t at, const value_bytes &value, std::memory_order order) {
    const knowledge before = atomics_.at(at).stores.at(newest(at)).released; // which goes on with this
    append(at, value, order, before);
    note_store(action::exchange, at, newest(at), order);
  }

  void append(std::uintptr_t at, const value_bytes &value, std::memory_order order, const knowledge &continued) {
    store_record s;
    s.value = value;
    s.released = releases(order) ? threads_[current_].knows : threads_[current_].at_release_fence;
    s.released.join_with(continued);
    s.seen[current_] = time();
    if (order == std::memory_order_seq_cst) {
      s.ordered = ++ordered_;
    }
    atomics_.at(at).stores.push_back(s);
  }

  void use_plain(std::uintptr_t at) {
    check_alive(at);
    if (plains_.count(at) == 0) {
      plain p;
      p.name = ++names_;
      plains_.insert_or_assign(at, p);
    }
    if (!plains_.at(at).alive) {
      fail(failure::use_after_free, "thread " + std::to_string(current_) + " uses d" +
                                        std::to_string(plains_.at(at).name) + ", whose lifetime has ended");
    }
  }
  [[nodiscard]] std::string race(const std::string &how, std::uintptr_t at) const {
    return "thread " + std::to_string(current_) + " makes a " + how + " of d" + std::to_string(plains_.at(at).name) +
           ", with no order after a use by another thread";
  }
  void check_exclusive(std::uintptr_t at) {
    const clock before = threads_[current_].knows.before;
    bool ordered = plains_.at(at).written <= before[plains_.at(at).writer];
    for (std::size_t t = 0; t < max_threads; ++t) {
      ordered = ordered && plains_.at(at).read[t] <= before[t];
    }
    if (!ordered) {
      fail(failure::data_race, race("write", at));
    }
  }

  void revive(std::uintptr_t at, std::size_t size) {
    std::erase_if(freed_, [&](const auto &block) {
      return block.first < saturating_sum(at, size) && at < saturating_sum(block.first, block.second);
    });
  }
  template <typename Map> static void forget(Map &m, std::uintptr_t at, std::size_t size) {
    std::erase_if(m, [&](const auto &entry) { return entry.first >= at && entry.first - at < size; });
  }

  // --- locks
  // ----------------------------------------------------------------------------------------------------------

  void use_lock(std::uintptr_t at) {
    check_alive(at);
    if (locks_.count(at) == 0) {
      lock_record l;
      l.name = ++names_;
      locks_.insert_or_assign(at, l);
    }
  }
  [[nodiscard]] bool take(std::uintptr_t at, bool shared, bool recursive) {
    use_lock(at);
    lock_record l = locks_.at(at);
    const bool mine = l.held != 0 && l.owner == current_;
    if (shared ? l.held != 0 : (l.readers != 0 || (l.held != 0 && !(recursive && mine)))) {
      return false;
    }
    if (shared) {
      ++l.readers;
    } else {
      l.owner = current_;
      ++l.held;
    }
    threads_[current_].knows.join_with(l.released);
    note(action::lock, l.name, {}, std::memory_order_acquire, 0);
    locks_.at(at) = l;
    return true;
  }
  void unlock_now(std::uintptr_t at, bool shared) {
    use_lock(at);
    lock_record l = locks_.at(at);
    if (shared ? l.readers == 0 : (l.held == 0 || l.owner != current_)) {
      fail(failure::assertion, "thread " + std::to_string(current_) + " unlocks a lock that it does not hold");
    }
    --(shared ? l.readers : l.held);
    l.released.join_with(threads_[current_].knows);
    locks_.at(at) = l;
    note(action::unlock, l.name, {}, std::memory_order_release, 0);
    if (l.held == 0 && l.readers == 0) {
      for (thread_record &t : threads_) { // they all try again; the scheduler picks who gets it
        if (t.now == state::waiting && t.waits_for == at) {
          t.now = state::ready;
          t.reason = wake::woken;
        }
      }
    }
  }

  // --- the trace
  // ------------------------------------------------------------------------------------------------------

  void note(action what, unsigned name, const value_bytes &value, std::memory_order order, std::size_t behind) {
    std::uint64_t shown = 0;
    RELOCO_UNSAFE("copies the first 8 of the 16 bytes") { std::memcpy(&shown, value.bytes.data(), sizeof(shown)); }
    events_.push_back({what, static_cast<std::uint8_t>(current_), order, name, shown, behind});
  }

  void note_store(action what, std::uintptr_t at, std::size_t which, std::memory_order order) {
    const location &l = atomics_.at(at);
    const unsigned name = l.name;
    const std::size_t behind = l.stores.size() - 1 - which;
    const value_bytes value = l.stores.at(which).value;
    note(what, name, value, order, behind);
  }
  [[nodiscard]] static std::string name_of(std::memory_order o) {
    switch (o) {
    case std::memory_order_relaxed:
      return "relaxed";
    case std::memory_order_acquire:
      return "acquire";
    case std::memory_order_release:
      return "release";
    case std::memory_order_acq_rel:
      return "acq_rel";
    case std::memory_order_seq_cst:
      return "seq_cst";
    default:
      return "consume";
    }
  }
  [[nodiscard]] static std::string name_of(action a) {
    switch (a) {
    case action::load:
      return "load";
    case action::store:
      return "store";
    case action::exchange:
      return "exchange";
    case action::cas_failed:
      return "compare fails";
    case action::fence:
      return "fence";
    case action::read:
      return "reads";
    case action::write:
      return "writes";
    case action::lock:
      return "locks";
    case action::unlock:
      return "unlocks";
    case action::wait:
      return "waits";
    case action::wake:
      return "wakes";
    case action::time_out:
      return "times out";
    case action::yield:
      return "yields";
    case action::start:
      return "starts";
    case action::finish:
      return "ends";
    }
    return {};
  }
  [[nodiscard]] static std::string described(const event &e) {
    std::string out = std::string(e.thread * std::size_t{4}, ' ') + std::to_string(e.thread) + ": ";
    RELOCO_UNSAFE("string literals, by the values of the two enums") {
      out += name_of(e.what);
      switch (e.what) {
      case action::load:
      case action::store:
      case action::exchange:
      case action::cas_failed:
        out += " a" + std::to_string(e.name) + " = " + std::to_string(e.value) + " " + name_of(e.order);
        if (e.behind != 0) {
          out += ", " + std::to_string(e.behind) + " behind the newest";
        }
        break;
      case action::fence:
        out += " " + name_of(e.order);
        break;
      case action::lock:
      case action::unlock:
        out += " l" + std::to_string(e.name);
        break;
      case action::read:
      case action::write:
        out += " d" + std::to_string(e.name);
        break;
      default:
        break;
      }
    }
    return out;
  }

  options how_;
  std::vector<std::thread> workers_;
  std::mutex m_;
  array<std::condition_variable, max_threads> turn_;
  std::condition_variable done_;
  std::size_t current_{max_threads}; // whose turn it is; changed under m_, by the thread whose turn it was
  bool over_{true};
  bool stop_{false};
  array<job, max_threads> jobs_{};
  std::size_t joined_{0};

  std::vector<decision> path_;
  std::size_t depth_{0};
  std::uint32_t steps_{0};
  unsigned preempted_{0};
  std::uint64_t executions_{0};
  bool complete_{false};
  failure what_{failure::none};
  std::string message_;

  array<thread_record, max_threads> threads_{};
  std::map<std::uintptr_t, location> atomics_;
  std::map<std::uintptr_t, plain> plains_;
  std::map<std::uintptr_t, lock_record> locks_;
  std::map<std::uintptr_t, std::size_t> freed_;
  std::vector<event> events_;
  clock fenced_{};
  std::uint32_t ordered_{0};
  std::uint64_t now_{0};
  unsigned names_{0};
};

/** The engine whose threads run now, or null: then atomics and locks are ordinary ones. */
RELOCO_UNSAFE("null, or the engine of the explore() that is running, which outlives its threads")
inline std::atomic<engine *> active{nullptr};

/** Calls f with the running engine, or gives otherwise(). */
template <typename F, typename G> decltype(auto) with_engine(F &&f, G &&otherwise) {
  RELOCO_UNSAFE("see active") {
    engine *const e = active.load(std::memory_order_acquire);
    if (e != nullptr) {
      return std::forward<F>(f)(*e);
    }
  }
  return std::forward<G>(otherwise)();
}

template <typename T> [[nodiscard]] std::uintptr_t address_of(const T &object) noexcept {
  RELOCO_UNSAFE("only the number is used") { return reinterpret_cast<std::uintptr_t>(std::addressof(object)); }
}

inline void memory_allocated(std::uintptr_t at, std::size_t size) {
  with_engine([&](engine &e) { e.allocated(at, size); }, [] {});
}
inline void memory_deallocated(std::uintptr_t at, std::size_t size) {
  with_engine([&](engine &e) { e.deallocated(at, size); }, [] {});
}

} // namespace detail
} // namespace reloco::model
