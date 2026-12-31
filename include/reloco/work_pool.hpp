// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file work_pool.hpp
 * @brief Spreads calculations over all processors: loops, sums and sorting, after Rust's `rayon`.
 *
 * @code
 * reloco::work_pool pool;
 * (void)pool.start(7);                                      // 7 threads; the caller works too, so 8 at once
 *
 * pool.for_each(pixels, [&](pixel &p) noexcept { p = shade(p); });                  // pixels: span<pixel>
 * pool.for_chunks(image, width, [&](std::size_t y, reloco::span<pixel> line) noexcept { draw(y, line); });
 * pool.for_range(n, [&](std::size_t begin, std::size_t end) noexcept { ... });      // any loop from 0 to n
 * auto total = pool.reduce(values, 0L, [](long sum, const int &v) noexcept { return sum + v; }, std::plus<>());
 * auto [a, b] = pool.join([&]() noexcept { return left(); }, [&]() noexcept { return right(); });
 * pool.sort(keys, scratch);                                 // scratch: as long as keys
 * @endcode
 *
 * Every call returns when all of its work is done, so the work may borrow what the caller has. Several threads may use
 * one pool, and work may use the pool again: a caller works on its own loop, and never waits for work that has not
 * begun, so nothing can lock up. Without `start`, or with no processor free, the caller just does all of it.
 *
 * - Only `start` allocates.
 * - The functions are shared by the threads: they must be Sync, `noexcept`, and callable as `const`. What they change
 *   has to be atomic, locked, or the elements they are given. reloco-tidy checks this.
 * - Functions for `for_each`, `for_chunks` and `for_range` may return `result<void>`. After an error nothing more is
 *   begun, and the call returns the first error found.
 * - `grain` is how many elements are worth handing to another thread, which costs some microseconds. 0 divides the work
 *   into about 8 parts for each thread. Give a larger one if an element takes only nanoseconds.
 * - The work should calculate, not wait. For work that blocks see `io/blocking_pool.hpp`.
 */

#include "allocator.hpp"
#include "array.hpp"
#include "condvar.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "guarded_mutex.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "send_sync.hpp"
#include "span.hpp"
#include "sync_atomic.hpp"
#include "thread.hpp"
#include "value_ptr.hpp"
#include "vector.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <functional>
#include <type_traits>
#include <utility>

namespace reloco {

class work_pool;

namespace detail {

/** @brief A number of tasks that threads draw one after the other. It lives in the call that waits for them. */
class RELOCO_PIN_LINK work_region {
public:
  work_region(const work_region &) = delete;
  work_region &operator=(const work_region &) = delete;

protected:
  using run_fn = void (*)(const work_region &, std::size_t) noexcept;
  work_region(run_fn run, std::size_t tasks) noexcept : run_(run), tasks_(tasks) {}
  ~work_region() { RELOCO_ASSERT(!linked_ && inside_ == 0, "work_pool: a loop ended before its work"); }

  /** @brief Nothing more is begun. */
  void stop() const noexcept { next_.store(tasks_, std::memory_order_relaxed); }

private:
  friend class reloco::work_pool;
  void work() const noexcept {
    for (;;) {
      const std::size_t task = next_.fetch_add(1, std::memory_order_relaxed);
      if (task >= tasks_) {
        return;
      }
      run_(*this, task);
    }
  }

  run_fn run_;
  std::size_t tasks_;
  mutable sync_atomic<std::size_t> next_{0}; // each thread goes past the end once
  work_region *newer_{nullptr};              // the rest under the pool's lock
  work_region *older_{nullptr};
  std::size_t inside_{0}; // threads of the pool in work()
  bool linked_{false};
};

template <typename F> class RELOCO_POINTER work_region_of final : public work_region {
public:
  work_region_of(const F &f RELOCO_LIFETIMEBOUND, std::size_t tasks) noexcept
      : work_region(&work_region_of::run, tasks), f_(f) {}

private:
  static void run(const work_region &base, std::size_t task) noexcept {
    RELOCO_UNSAFE("the pool calls the run_ of an object with that object, which is a work_region_of<F>") {
      const auto &self = static_cast<const work_region_of &>(base);
      if (!self.f_(task)) {
        self.stop();
      }
    }
  }
  const F &f_; // whether to go on
};

template <typename R> struct is_void_result : std::false_type {};
template <> struct is_void_result<result<void>> : std::true_type {};

} // namespace detail

/** @brief Threads that work on loops together with whoever begins one; see the file comment. */
class work_pool {
public:
  work_pool() noexcept = default;
  /** @brief Ends the threads and waits for them. */
  ~work_pool() { stop(); }
  work_pool(const work_pool &) = delete;
  work_pool &operator=(const work_pool &) = delete;

  /** @brief Starts @p threads more threads; the only allocation. `available_parallelism() - 1` uses all processors. If
   * one cannot be started, that error; the ones already running stay. */
  [[nodiscard]] result<void> start(std::size_t threads, allocator_ref alloc = default_allocator()) const noexcept {
    const auto running = threads_.lock();
    for (std::size_t i = 0; i < threads; ++i) {
      RELOCO_RETURN_IF_ERROR(running->try_reserve(running->size() + 1U));
      result<thread> started = spawn_worker(alloc);
      if (!started) {
        return reloco::unexpected(started.error());
      }
      const auto kept = running->try_push_back(std::move(*started));
      RELOCO_ASSERT(kept.has_value(), "work_pool: no room for a thread after reserving it");
    }
    return {};
  }
  /** @brief Lends the calling thread to the pool until `stop`, for programs that make their threads themselves. */
  void serve() const noexcept {
    auto g = state_.lock();
    ++g->workers;
    while (!g->stopping) {
      if (g->newest == nullptr) {
        ++g->idle;
        g = work_.wait(std::move(g));
        --g->idle;
        continue;
      }
      RELOCO_UNSAFE("a linked region is alive: its caller unlinks it, and waits until nobody is inside, before it "
                    "goes") {
        detail::work_region &r = *g->newest;
        ++r.inside_;
        drop(std::move(g));
        r.work();
        g = state_.lock();
        unlink(*g, r); // nothing is left to begin
        if (--r.inside_ == 0) {
          left_.notify_all(g);
        }
      }
    }
    --g->workers;
  }
  /** @brief Ends the threads and waits for them; loops go on without them. Not from work of the pool. */
  void stop() const noexcept {
    {
      const auto g = state_.lock();
      g->stopping = true;
      work_.notify_all(g);
    }
    vector<thread> ending = std::exchange(*threads_.lock(), vector<thread>());
    for (thread &t : ending) {
      t.join();
    }
  }
  /** @brief How many threads can work at once, with the caller. */
  [[nodiscard]] std::size_t parallelism() const noexcept { return state_.lock()->workers + 1U; }

  /** @brief Calls `f(begin, end)` for parts of the numbers from 0 to @p n that together are all of them. */
  template <typename F>
  auto for_range(std::size_t n, const F &f RELOCO_REQUIRE_SYNC, std::size_t grain = 0) const noexcept {
    const std::size_t part = part_of(n, grain);
    return run_all(n / part + (n % part != 0 ? 1U : 0U), [&f, n, part](std::size_t task) noexcept {
      const std::size_t begin = saturating_product(task, part); // below n
      return f(begin, n - begin < part ? n : begin + part);
    });
  }
  /** @brief Calls `f(T &)` for each element. */
  template <typename T, typename F>
  auto for_each(span<T> all, const F &f RELOCO_REQUIRE_SYNC, std::size_t grain = 0) const noexcept {
    using returned = std::invoke_result_t<const F &, T &>;
    const auto part = [&f](std::size_t, span<T> some) noexcept -> returned {
      for (T &one : some) {
        if constexpr (std::is_void_v<returned>) {
          f(one);
        } else {
          RELOCO_RETURN_IF_ERROR(f(one));
        }
      }
      if constexpr (!std::is_void_v<returned>) {
        return {};
      }
    };
    return for_chunks(all, part_of(all.size(), grain), part);
  }
  /** @brief Calls `f(index, span<T>)` for each @p size elements; the last chunk may be shorter. */
  template <typename T, typename F>
  auto for_chunks(span<T> all, std::size_t size, const F &f RELOCO_REQUIRE_SYNC) const noexcept {
    static_assert(is_send_v<T>, "work_pool: other threads get the elements, so T must be Send (see send_sync.hpp)");
    static_assert(!std::is_const_v<T> || is_sync_v<std::remove_const_t<T>>,
                  "work_pool: threads share constant elements, so T must be Sync (see send_sync.hpp)");
    RELOCO_ASSERT(size != 0, "work_pool: a chunk must have elements");
    const std::size_t n = all.size();
    const auto one = [&f, all, size, n](std::size_t task) noexcept {
      const std::size_t begin = saturating_product(task, size);                // below n
      return f(task, all.subspan(begin, n - begin < size ? n - begin : size)); // each chunk goes to one thread only
    };
    return run_all(n / size + (n % size != 0 ? 1U : 0U), one);
  }

  /** @brief Calls both, at the same time if a thread is free, and returns what they return, as a pair; nothing if both
   * return nothing. */
  template <typename A, typename B> auto join(A &&a RELOCO_REQUIRE_SEND, B &&b RELOCO_REQUIRE_SEND) const noexcept {
    using from_a = std::invoke_result_t<A &>;
    using from_b = std::invoke_result_t<B &>;
    static_assert(is_send_v<std::decay_t<A>> && is_send_v<std::decay_t<B>>,
                  "work_pool::join: the functions may run on another thread, so they must be Send (see send_sync.hpp)");
    static_assert(std::is_void_v<from_a> == std::is_void_v<from_b>,
                  "work_pool::join: both functions must return a value, or neither");
    if constexpr (std::is_void_v<from_a>) {
      const once_cell_of<A> first{a};
      const once_cell_of<B> second{b};
      run_all(2, [&first, &second](std::size_t task) noexcept { task == 0 ? first.run() : second.run(); });
    } else {
      static_assert(is_send_v<from_a> && is_send_v<from_b>, "work_pool::join: the results must be Send");
      const kept_cell_of<A, from_a> first{a, {}};
      const kept_cell_of<B, from_b> second{b, {}};
      run_all(2, [&first, &second](std::size_t task) noexcept { task == 0 ? first.run() : second.run(); });
      return std::pair<from_a, from_b>(first.take(), second.take());
    }
  }

  /**
   * @brief `fold(R, const T &)` for all elements from @p start on, in up to 32 parts, whose results `combine(R, R)`
   * joins in order. @p start must be neutral: `combine(start, x)` is x. How the parts are made depends only on the size
   * and
   * @p grain, so that the result is always the same, also if `combine` is not quite associative.
   */
  template <typename T, typename R, typename Fold, typename Combine>
  [[nodiscard]] R reduce(span<T> all, R start, const Fold &fold RELOCO_REQUIRE_SYNC, const Combine &combine,
                         std::size_t grain = 1) const noexcept {
    static_assert(std::is_nothrow_copy_constructible_v<R> && is_send_v<R> && is_sync_v<R>,
                  "work_pool::reduce: each part begins with a copy of start, so R must be Send and Sync");
    static_assert(is_sync_v<std::remove_const_t<T>>, "work_pool::reduce: threads share the elements (T: Sync)");
    const std::size_t n = all.size();
    const std::size_t least = n / most_parts + (n % most_parts != 0 ? 1U : 0U);
    const std::size_t part = std::max(std::max(least, grain), std::size_t{1});
    array<optional<R>, most_parts> made{};
    for_chunks(made.as_span().first(n / part + (n % part != 0 ? 1U : 0U)), 1,
               [&all, &start, &fold, part, n](std::size_t index, span<optional<R>> to) noexcept {
                 const std::size_t begin = saturating_product(index, part); // below n
                 R sum = start;
                 for (const T &one : all.subspan(begin, n - begin < part ? n - begin : part)) {
                   sum = fold(std::move(sum), one);
                 }
                 to[0].emplace(std::move(sum));
               });
    R sum = std::move(start);
    for (optional<R> &one : made) {
      if (one.has_value()) {
        sum = combine(std::move(sum), std::move(*one));
      }
    }
    return sum;
  }

  /** @brief Sorts, and keeps the order of equal elements. @p scratch must have as many elements, which are swapped with
   * the others and are then in any order.
   */
  template <typename T, typename Less = std::less<>>
  void sort(span<T> all, span<T> scratch, const Less &less = Less()) const noexcept {
    static_assert(std::is_nothrow_swappable_v<T>, "work_pool::sort: T must be nothrow swappable");
    static_assert(is_send_v<T> && is_sync_v<T>, "work_pool::sort: threads compare and move the elements");
    RELOCO_ASSERT(scratch.size() >= all.size(), "work_pool::sort: scratch is too short");
    const std::size_t n = all.size();
    const std::size_t wanted = std::min(most_runs, saturating_product(parallelism(), std::size_t{2}));
    const std::size_t run = std::max(least_run, n / wanted + (n % wanted != 0 ? 1U : 0U));
    span<T> from = all;
    span<T> to = scratch.first(n);
    bool moved = false; // from is scratch
    for_chunks(all, run, [&less, to, run](std::size_t index, span<T> part) noexcept {
      sort_run(part, to.subspan(saturating_product(index, run), part.size()), less);
    });
    // Each round merges pairs of runs. Where each part of the result begins in them is found first: later the elements
    // are moved, and no longer to be compared by others.
    array<std::size_t, most_runs> cuts{};
    for (std::size_t width = run; width < n; width = width <= n / 2 ? width * 2 : n) {
      const std::size_t parts = n / run + (n % run != 0 ? 1U : 0U);
      for_chunks(cuts.as_span().first(parts), 1, [&](std::size_t index, span<std::size_t> cut) noexcept {
        const std::size_t at = saturating_product(index, run); // below n
        const pair_of_runs p = pair_at(at, width, n);
        cut[0] = cut_of<T>(from.subspan(p.begin, p.middle - p.begin), from.subspan(p.middle, p.end - p.middle),
                           at - p.begin, less);
      });
      for_chunks(to, run, [&](std::size_t index, span<T> out) noexcept {
        const std::size_t at = saturating_product(index, run); // below n
        const pair_of_runs p = pair_at(at, width, n);
        const std::size_t end = at + out.size();
        const span<T> a = from.subspan(p.begin, p.middle - p.begin);
        const span<T> b = from.subspan(p.middle, p.end - p.middle);
        const std::size_t of_a = cuts[index];
        const std::size_t more = (end == p.end ? a.size() : cuts[index + 1]) - of_a;
        merge(a.subspan(of_a, more), b.subspan(at - p.begin - of_a, out.size() - more), out, less);
      });
      std::swap(from, to);
      moved = !moved;
    }
    if (moved) {
      for_chunks(all, run, [&](std::size_t index, span<T> out) noexcept {
        move_to(from.subspan(saturating_product(index, run), out.size()), out);
      });
    }
  }

private:
  static constexpr std::size_t most_parts = 32; // of reduce
  static constexpr std::size_t most_runs = 64;  // of sort
  static constexpr std::size_t least_run = 1024;

  struct pool_state {
    detail::work_region *newest{nullptr}; // null or a live region, which its caller unlinks before it goes
    std::size_t workers{0};
    std::size_t idle{0};
    bool stopping{false};
  };
  using guard = typename guarded_mutex<pool_state>::guard;

  // A function that one thread calls, once, and what it returned.
  template <typename F> struct once_cell_of {
    F &f;
    void run() const noexcept { f(); }
  };
  template <typename F, typename R> struct kept_cell_of {
    F &f;
    RELOCO_UNSAFE("written by the one thread that draws this task, and read once the region has ended")
    mutable optional<R> made;
    void run() const noexcept { made.emplace(f()); }
    [[nodiscard]] R take() const noexcept { return std::move(made.take()).value(); }
  };

  static void drop(guard) noexcept {} // unlocks

  [[nodiscard]] result<thread> spawn_worker(allocator_ref alloc) const noexcept {
    RELOCO_UNSAFE("the pool does not move, and stop(), which its destructor calls, joins the thread, so the thread "
                  "never uses a dead pool; what the pool shares with it is behind its lock") {
      const value_ptr<const work_pool> self(this);
      auto entry = function<void()>::try_allocate(alloc, [self]() noexcept { self->serve(); });
      if (!entry) {
        return reloco::unexpected(entry.error());
      }
      return thread::try_spawn(std::move(*entry), alloc);
    }
  }

  [[nodiscard]] std::size_t part_of(std::size_t n, std::size_t grain) const noexcept {
    if (grain != 0) {
      return grain;
    }
    const std::size_t parts = saturating_product(parallelism(), std::size_t{8});
    return n / parts + 1U;
  }

  /** @brief Runs `f(task)` for all numbers below @p tasks. */
  template <typename F> auto run_all(std::size_t tasks, const F &f) const noexcept {
    using returned = std::invoke_result_t<const F &, std::size_t>;
    static_assert(std::is_nothrow_invocable_v<const F &, std::size_t>, "work_pool: the functions must be noexcept");
    if constexpr (detail::is_void_result<returned>::value) {
      const guarded_mutex<optional<error>> failed;
      run_until(tasks, [&f, &failed](std::size_t task) noexcept {
        const result<void> r = f(task);
        if (!r) {
          const auto first = failed.lock();
          if (!first->has_value()) {
            *first = r.error();
          }
        }
        return r.has_value();
      });
      const auto first = failed.lock();
      return first->has_value() ? result<void>(reloco::unexpected(**first)) : result<void>();
    } else {
      static_assert(std::is_void_v<returned>, "work_pool: the functions return nothing or result<void>");
      run_until(tasks, [&f](std::size_t task) noexcept {
        f(task);
        return true;
      });
    }
  }
  /** @brief Runs `f(task)` for all numbers below @p tasks, unless one says false. */
  template <typename F> void run_until(std::size_t tasks, const F &f) const noexcept {
    detail::work_region_of<F> region(f, tasks);
    if (tasks > 1) {
      publish(region, tasks - 1);
    }
    region.work();
    if (tasks > 1) {
      auto g = state_.lock();
      RELOCO_UNSAFE("region was published above, and the lock is held") { unlink(*g, region); }
      while (region.inside_ != 0) {
        g = left_.wait(std::move(g));
      }
    }
  }
  void publish(detail::work_region &r, std::size_t helpers) const noexcept {
    const auto g = state_.lock();
    if (g->workers == 0 || g->stopping) {
      return;
    }
    RELOCO_UNSAFE("r does not move, and run_until unlinks it and waits for the threads inside before it dies") {
      r.older_ = g->newest;
      if (r.older_ != nullptr) {
        r.older_->newer_ = &r;
      }
      g->newest = &r;
      r.linked_ = true;
    }
    for (std::size_t i = std::min(g->idle, helpers); i != 0; --i) {
      work_.notify_one(g);
    }
  }
  /** @brief Takes @p r off the list, if nobody did so before. */
  RELOCO_UNSAFE("callers hold the lock of s, and r is alive")
  static void unlink(pool_state &s, detail::work_region &r) noexcept {
    if (!r.linked_) {
      return;
    }
    RELOCO_UNSAFE("r is on the list, so its neighbours are live regions") {
      (r.newer_ != nullptr ? r.newer_->older_ : s.newest) = r.older_;
      if (r.older_ != nullptr) {
        r.older_->newer_ = r.newer_;
      }
    }
    r.linked_ = false;
  }

  // ---- sorting ----

  /** @brief Sorts @p all with one thread. */
  template <typename T, typename Less> static void sort_run(span<T> all, span<T> scratch, const Less &less) noexcept {
    constexpr std::size_t least = 16;
    const std::size_t n = all.size();
    for (std::size_t at = 0; at < n; at += std::min(least, n - at)) { // by insertion
      const span<T> few = all.subspan(at, std::min(least, n - at));
      for (std::size_t i = 1; i < few.size(); ++i) {
        for (std::size_t k = i; k != 0 && less(few[k], few[k - 1]); --k) {
          few.swap_at(k, k - 1);
        }
      }
    }
    span<T> from = all;
    span<T> to = scratch;
    bool moved = false; // from is scratch
    for (std::size_t width = least; width < n; width = width <= n / 2 ? width * 2 : n) {
      for (std::size_t at = 0; at < n;) {
        const pair_of_runs p = pair_at(at, width, n);
        merge(from.subspan(p.begin, p.middle - p.begin), from.subspan(p.middle, p.end - p.middle),
              to.subspan(p.begin, p.end - p.begin), less);
        at = p.end;
      }
      std::swap(from, to);
      moved = !moved;
    }
    if (moved) {
      move_to(from, to);
    }
  }

  // Two runs that are merged, the second maybe empty: from begin to middle, and from there to end.
  struct pair_of_runs {
    std::size_t begin;
    std::size_t middle;
    std::size_t end;
  };
  [[nodiscard]] static pair_of_runs pair_at(std::size_t at, std::size_t width, std::size_t n) noexcept {
    const std::size_t begin = at - at % width - (at / width % 2 != 0 ? width : 0);
    const std::size_t middle = n - begin < width ? n : begin + width;
    return {begin, middle, n - middle < width ? n : middle + width};
  }
  /** @brief How many of the first @p count merged elements come from @p a. */
  template <typename T, typename Less>
  [[nodiscard]] static std::size_t cut_of(span<const T> a, span<const T> b, std::size_t count,
                                          const Less &less) noexcept {
    std::size_t low = count > b.size() ? count - b.size() : 0;
    std::size_t high = std::min(count, a.size());
    while (low < high) {
      const std::size_t middle = low + (high - low) / 2;
      if (less(b[count - middle - 1], a[middle])) {
        high = middle;
      } else {
        low = middle + 1;
      }
    }
    return low;
  }
  template <typename T, typename Less> static void merge(span<T> a, span<T> b, span<T> out, const Less &less) noexcept {
    std::size_t i = 0;
    std::size_t k = 0;
    for (T &to : out) {
      if (k == b.size() || (i != a.size() && !less(b[k], a[i]))) {
        std::swap(to, a[i++]);
      } else {
        std::swap(to, b[k++]);
      }
    }
  }
  template <typename T> static void move_to(span<T> from, span<T> to) noexcept {
    std::size_t i = 0;
    for (T &one : to) {
      std::swap(one, from[i++]);
    }
  }

  guarded_mutex<pool_state> state_{};
  condvar work_{};
  condvar left_{};
  guarded_mutex<vector<thread>> threads_{};
};

template <>
struct RELOCO_UNSAFE("its list of regions and its threads are behind locks, and a region is only worked on by calling "
                     "a function that is Sync") is_sync<work_pool> : std::true_type {};
template <> struct is_send<work_pool> : std::false_type {}; // its threads know where it is

} // namespace reloco
