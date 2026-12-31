// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once
// std-interop-file: only for tests on a hosted system, and reloco's own types are what it tests

/** @file model.hpp
 * @brief Runs a small test of threads in every order that matters, instead of the one that happens to come (Rust's
 * `loom`).
 *
 * @code
 * #define RELOCO_MODEL_CHECK // for the whole program: best in CMake
 * #include <reloco/model.hpp>
 * #include <reloco/mpmc_queue.hpp>
 *
 * const auto report = reloco::model::explore([] {
 *   reloco::inline_mpmc_queue<reloco::model::tracked<int>, 2> queue; // new for each execution
 *   reloco::model::run_threads([&] { (void)queue.try_push(1); },
 *                              [&] { if (auto v = queue.try_pop()) { RELOCO_ASSERT(v->get() == 1, "torn"); } });
 * });
 * EXPECT_TRUE(report) << report.text();
 * @endcode
 *
 * It finds failed `RELOCO_ASSERT`s (in the library too), data races, deadlocks and lost wake-ups, endless loops, and
 * the use of freed memory. A load returns every store that the memory model of C++20 allows, so a missing `acquire` or
 * `release` shows on any processor. After a failure, the text has every step that led to it.
 *
 * What it sees:
 * - `sync_atomic`, `sync_fence`, reloco's locks, futexes, events and pauses, and what is made of them;
 * - `tracked` values, and memory of an `allocator_ref`.
 * What it does not see: `std::atomic`, `std::mutex`, plain variables, and threads that `run_threads` did not start.
 *
 * The number of executions grows quickly. Use two or three threads and a few operations in each. By default only
 * executions with at most two preemptions are tried (`options::preemptions`): complete for that limit, no proof
 * beyond. All stores to one atomic are ordered as they were run, so what needs another order is not found either.
 *
 * The body runs many times, and must do the same each time: no random numbers, no time (`instant::now` moves only when
 * a wait times out), and no state from before, except what no thread changes.
 *
 * It needs C++20 and a system with threads, uses the heap, and explores one body at a time. After a failure its
 * threads stay where they are until the program ends.
 */

#include "detail/assert.hpp"
#include "detail/model/engine.hpp"
#include "lifetime.hpp"
#include "send_sync.hpp"
#include "sync_atomic.hpp"

#include <functional>
#include <utility>

namespace reloco::model {

/** @brief What `explore` found. True if nothing. */
class report {
public:
  report(failure what, std::string message, std::string trace, std::uint64_t executions, bool complete)
      : what_(what), executions_(executions), complete_(complete), message_(std::move(message)),
        trace_(std::move(trace)) {}

  explicit operator bool() const noexcept { return what_ == failure::none; }
  [[nodiscard]] failure what() const noexcept { return what_; }
  /** @brief How many orders were run. */
  [[nodiscard]] std::uint64_t executions() const noexcept { return executions_; }
  /** @brief Whether these were all, within the preemptions allowed. */
  [[nodiscard]] bool complete() const noexcept { return complete_; }
  /** @brief What went wrong, and every step of the execution where it did. Atomics are a1, a2, ..., tracked values d1,
   * locks l1, numbered as they appear. */
  [[nodiscard]] std::string text() const {
    return what_ == failure::none ? std::string()
                                  : message_ + " (execution " + std::to_string(executions_) + ")\n" + trace_;
  }

private:
  failure what_;
  std::uint64_t executions_;
  bool complete_;
  std::string message_;
  std::string trace_;
};

namespace detail {

inline void on_assert(const char *expression, const char *file, int line, const char *message) {
  RELOCO_UNSAFE("string literals of the assertion that failed") {
    with_engine(
        [&](engine &e) {
          e.fail(failure::assertion,
                 std::string(message) + ": " + expression + " at " + file + ":" + std::to_string(line));
        },
        [&] { reloco::detail::default_assert_handler(expression, file, line, message); });
  }
}

} // namespace detail

/** @brief Runs @p body again and again, until every order of its threads was tried or one failed. */
template <typename F> [[nodiscard]] report explore(const options &how, F &&body) {
  const detail::job run([&body] { std::invoke(body); });
  auto owner = std::make_unique<detail::engine>(how);
  const auto handler = reloco::detail::get_handler_ptr();
  set_assert_handler(detail::on_assert);
  RELOCO_UNSAFE("the engine outlives the exploration, and for ever if threads are left in it") {
    detail::engine *none = nullptr;
    RELOCO_ASSERT(detail::active.compare_exchange_strong(none, owner.get()), "model::explore: one at a time");
  }
  bool good = false;
  report out(failure::none, {}, {}, 0, false);
  RELOCO_UNSAFE("make_unique never gives null") {
    detail::engine &e = *owner;
    good = e.run(run);
    out = report(e.what(), e.message(), good ? std::string() : e.trace(), e.executions(), e.complete());
  }
  detail::active.store(nullptr);
  set_assert_handler(handler);
  if (!good) {
    RELOCO_UNSAFE("the threads of a failed execution wait in it for ever") { (void)owner.release(); }
  }
  return out;
}
/** @brief With the default `options`. */
template <typename F> [[nodiscard]] report explore(F &&body) { return explore(options{}, std::forward<F>(body)); }

/** @brief In a body: calls each of @p fs on a thread of its own, and returns when all have ended. At most 7. */
template <typename... F> void run_threads(F &&...fs) {
  const array<detail::job, sizeof...(F)> jobs{detail::job([&fs] { std::invoke(fs); })...};
  detail::with_engine([&](detail::engine &e) { e.run_threads(jobs); },
                      [] { RELOCO_ASSERT(false, "model::run_threads: only in a body that model::explore runs"); });
}

/** @brief Lets others go first. In a loop that waits, so that it ends (`hint::spin_loop` and `this_thread::yield` do
 * it too). */
inline void yield() noexcept {
  detail::with_engine([](detail::engine &e) { e.yield(); }, [] { std::this_thread::yield(); });
}

/** @brief A value whose every use is checked: two threads may use it at once only to read it. Also reports a use after
 * its end. As threads share it to be checked, `set` is `const` (Rust: loom's `UnsafeCell`), and `get` gives a copy. */
template <typename T> class RELOCO_OWNER tracked : private reloco::detail::requires_explicit_send_sync {
public:
  tracked() noexcept : tracked(T{}) {}
  tracked(T value) noexcept : value_(std::move(value)) { made(); } // implicit: a stand-in for a T
  tracked(const tracked &other) noexcept : value_(other.get()) { made(); }
  tracked(tracked &&other) noexcept : value_(std::move(other).take()) { made(); }
  tracked &operator=(const tracked &other) noexcept {
    set(other.get());
    return *this;
  }
  tracked &operator=(tracked &&other) noexcept {
    set(std::move(other).take());
    return *this;
  }
  ~tracked() {
    detail::with_engine([&](detail::engine &e) { e.plain_ended(detail::address_of(*this)); }, [] {});
  }

  [[nodiscard]] T get() const noexcept {
    detail::with_engine([&](detail::engine &e) { e.plain_read(detail::address_of(*this)); }, [] {});
    RELOCO_UNSAFE("the engine runs one thread at a time, and reports a write that is not ordered with this read") {
      return value_;
    }
  }
  void set(T value) const noexcept {
    written();
    RELOCO_UNSAFE("the engine runs one thread at a time, and nothing refers to the old value: `get` copies") {
      value_ = std::move(value);
    }
  }
  friend bool operator==(const tracked &a, const tracked &b) noexcept { return a.get() == b.get(); }

private:
  T take() && noexcept {
    written();
    return std::move(value_);
  }
  void made() noexcept {
    detail::with_engine([&](detail::engine &e) { e.plain_made(detail::address_of(*this)); }, [] {});
  }
  void written() const noexcept {
    detail::with_engine([&](detail::engine &e) { e.plain_write(detail::address_of(*this)); }, [] {});
  }

  RELOCO_UNSAFE("only used while the engine lets no other thread run; get and set check that the uses are ordered")
  mutable T value_;
};

} // namespace reloco::model

namespace reloco {
template <typename T> struct RELOCO_UNSAFE("it owns its T and nothing else") is_send<model::tracked<T>> : is_send<T> {};
template <typename T>
struct RELOCO_UNSAFE("shared access only reads the T, and the engine is told in the turn of the thread")
    is_sync<model::tracked<T>> : is_sync<T> {};
} // namespace reloco
