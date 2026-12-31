// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file linearizable.hpp
 * @brief Whether what several threads got from a shared object can be explained by one thread doing the same calls one
 * after the other (Go's `porcupine`, Jepsen's Knossos).
 *
 * @code
 * enum class op { push, pop };                    // what can be done, with its arguments
 * struct queue_model {                            // what it should do, for one thread
 *   reloco::inline_vec_deque<int, 8> items;
 *   bool step(const call_of &c, const reloco::optional<int> &got) noexcept; // false: `got` cannot come of it here
 *   friend bool operator==(const queue_model &, const queue_model &) noexcept;
 *   reloco::result<queue_model> try_clone() const noexcept; // unless it can be copied
 * };
 *
 * reloco::linearizable::history<call_of, int, 2, 8> h; // two threads with up to 8 calls each
 * auto threads = h.threads();
 * run_on_two_threads([&] { threads[0].run(push(1), [&] { return queue.push(1); }); },
 *                    [&] { threads[1].run(pop(), [&] { return queue.pop(); }); });
 * const auto r = h.check(queue_model{}, alloc);
 * EXPECT_TRUE(r && r->good()) << r->ordered;
 * @endcode
 *
 * Each call takes effect at one moment between its beginning and its end; if one ended before another began, it comes
 * first. `check` looks for an order of the calls that keeps to this and in which the model gives the same results. A
 * container that has one for each history is linearizable: it can be used as if it had a lock around it.
 *
 * - A call that never returned may have had its effect, or not. The model gets no result for it.
 * - The search (Wing and Gong, with Lowe's memory of what was tried) can take very long: it is exponential in the
 *   number of calls that overlap. Up to 64 calls in all; many short histories find more than one long one. Check each
 *   key of a map by itself.
 * - With `RELOCO_MODEL_CHECK`, it works in a body of `model::explore` (see `model.hpp`): then all histories of a small
 *   test are checked. The clock orders nothing there, so that no missing `acquire` stays hidden.
 * - On real threads the clock is a full barrier around each call. That hides some mistakes in the memory order, but
 *   never reports one that is none.
 */

#include "allocator.hpp"
#include "array.hpp"
#include "construction_helpers.hpp"
#include "detail/assert.hpp"
#include "expected.hpp"
#include "flat_hash_map.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "sync_atomic.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::linearizable {

/** @brief The greatest number of calls in one history. */
inline constexpr std::size_t most_calls = 64;

/** @brief One call as a thread saw it. Times are those of the history's clock, from 1. */
template <typename Op, typename Result> struct call {
  Op op{};
  optional<Result> result{};              ///< Nothing: it has not returned.
  std::uint64_t begun{0};                 ///< 0: no call.
  std::uint64_t ended{~std::uint64_t{0}}; ///< The greatest number: it has not returned.
};

/** @brief Counts the beginnings and ends of the calls of all threads. */
class RELOCO_OWNER clock {
public:
  /** @brief The time before a call: nothing of the call comes before it. */
  [[nodiscard]] std::uint64_t before() const noexcept {
#if defined(RELOCO_MODEL_CHECK)
    return now_.fetch_add(1, std::memory_order_relaxed);
#else
    const std::uint64_t t = now_.fetch_add(1, std::memory_order_seq_cst);
    sync_fence(std::memory_order_seq_cst);
    return t;
#endif
  }
  /** @brief The time after a call: nothing of the call comes after it. */
  [[nodiscard]] std::uint64_t after() const noexcept {
#if defined(RELOCO_MODEL_CHECK)
    return now_.fetch_add(1, std::memory_order_relaxed);
#else
    sync_fence(std::memory_order_seq_cst);
    return now_.fetch_add(1, std::memory_order_seq_cst);
#endif
  }

private:
  mutable sync_atomic<std::uint64_t> now_{1};
};

/** @brief The part of a history that one thread writes. */
template <typename Op, typename Result> class RELOCO_POINTER recorder {
public:
  using call_type = call<Op, Result>;
  recorder() noexcept = default;
  recorder(span<call_type> room RELOCO_LIFETIMEBOUND, const clock &time RELOCO_LIFETIMEBOUND) noexcept
      : room_(room), time_(time) {}

  /** @brief Notes that this thread calls @p f, which does @p op, and what it gives. There must be room for it. */
  template <typename F> Result run(Op op, F &&f) noexcept {
    RELOCO_ASSERT(time_.has_value() && used_ < room_.size(), "linearizable: more calls than the history has room for");
    const std::size_t at = used_++;
    room_[at].op = std::move(op);
    room_[at].begun = time_->before();
    Result got = std::forward<F>(f)();
    room_[at].ended = time_->after();
    room_[at].result = got;
    return got;
  }

private:
  span<call_type> room_{};
  optional<const clock &> time_{};
  std::size_t used_{0};
};

/** @brief What `check` found. */
enum class outcome : std::uint8_t {
  good,    ///< There is an order that explains all results.
  bad,     ///< There is none.
  unknown, ///< There were too many to try.
};

struct verdict {
  outcome what{outcome::unknown};
  std::uint64_t steps{0};                  ///< How often the model was asked.
  std::size_t ordered{0};                  ///< How many calls the best order explains.
  array<std::uint8_t, most_calls> order{}; ///< Their numbers: `calls` times the thread, plus the call.

  [[nodiscard]] constexpr bool good() const noexcept { return what == outcome::good; }
};

/** @brief Looks for an order of @p calls (those with a `begun` of 0 are none) that explains their results, beginning
 * with the state @p initial. @p most: how often the model may be asked. An error: no memory. */
template <typename Model, typename Op, typename Result>
[[nodiscard]] result<verdict> check(const Model &initial, span<const call<Op, Result>> calls, allocator_ref alloc,
                                    std::uint64_t most = 10'000'000) noexcept {
  RELOCO_ASSERT(calls.size() <= most_calls, "linearizable: at most 64 calls");
  constexpr std::uint8_t none = 0xFF;
  struct frame {
    Model state;
    std::uint64_t done;
    std::uint8_t next; // the first call that was not tried from here
    std::uint8_t by;   // the call that led here
  };
  struct tried {
    Model state;
    std::size_t older; // the one before it with the same calls done, plus 1
  };
  std::uint64_t all = 0;
  std::uint64_t returned = 0;
  for (std::size_t i = 0; i < calls.size(); ++i) {
    all |= calls[i].begun != 0 ? std::uint64_t{1} << i : 0;
    returned |= calls[i].begun != 0 && calls[i].result.has_value() ? std::uint64_t{1} << i : 0;
  }
  verdict v;
  vector<frame> path(alloc);
  vector<tried> known(alloc);
  flat_hash_map<std::uint64_t, std::size_t> last(alloc);
  RELOCO_ASSIGN_OR_RETURN(auto start, construction_helpers::try_clone<Model>(alloc, initial));
  RELOCO_RETURN_IF_ERROR(path.try_push_back(frame{std::move(start), 0, 0, none}));
  while (!path.empty()) {
    const std::uint64_t done = path.back().done;
    if (path.size() - 1U > v.ordered || (done & returned) == returned) {
      v.ordered = path.size() - 1U;
      for (std::size_t i = 1; i < path.size(); ++i) {
        v.order[i - 1U] = path[i].by;
      }
    }
    if ((done & returned) == returned) {
      v.what = outcome::good;
      return v;
    }
    // The next one has to begin before any of those that are left has ended.
    std::uint64_t first_end = ~std::uint64_t{0};
    for (std::size_t i = 0; i < calls.size(); ++i) {
      if ((all & ~done) >> i & 1U) {
        first_end = calls[i].ended < first_end ? calls[i].ended : first_end;
      }
    }
    std::size_t i = path.back().next;
    while (i < calls.size() && (((all & ~done) >> i & 1U) == 0 || calls[i].begun > first_end)) {
      ++i;
    }
    if (i == calls.size()) {
      (void)path.pop_back();
      continue;
    }
    path.back().next = static_cast<std::uint8_t>(i + 1U);
    if (v.steps == most) {
      return v;
    }
    ++v.steps;
    RELOCO_ASSIGN_OR_RETURN(Model state, construction_helpers::try_clone<Model>(alloc, path.back().state));
    if (!state.step(calls[i].op, calls[i].result)) {
      continue;
    }
    const std::uint64_t then = done | std::uint64_t{1} << i;
    std::size_t older = 0;
    if (const auto found = last.try_at(then)) {
      older = *found;
    }
    bool again = false;
    for (std::size_t k = older; k != 0 && !again; k = known[k - 1U].older) {
      again = known[k - 1U].state == state;
    }
    if (again) {
      continue;
    }
    RELOCO_ASSIGN_OR_RETURN(Model kept, construction_helpers::try_clone<Model>(alloc, state));
    RELOCO_RETURN_IF_ERROR(known.try_push_back(tried{std::move(kept), older}));
    if (auto found = last.try_at(then)) {
      *found = known.size();
    } else {
      RELOCO_RETURN_IF_ERROR(last.try_insert(then, known.size()));
    }
    RELOCO_RETURN_IF_ERROR(path.try_push_back(frame{std::move(state), then, 0, static_cast<std::uint8_t>(i)}));
  }
  v.what = outcome::bad;
  return v;
}

/** @brief The calls of @p Threads threads, each with room for @p Calls. */
template <typename Op, typename Result, std::size_t Threads, std::size_t Calls> class RELOCO_OWNER history {
  static_assert(Threads != 0 && Calls != 0 && Threads * Calls <= most_calls, "linearizable: at most 64 calls");

public:
  using call_type = call<Op, Result>;
  history() noexcept = default;
  history(const history &) = delete;
  history &operator=(const history &) = delete;

  /** @brief A recorder for each thread. Only once: they begin with an empty history. */
  [[nodiscard]] array<recorder<Op, Result>, Threads> threads() noexcept RELOCO_LIFETIMEBOUND {
    array<recorder<Op, Result>, Threads> all{};
    span<call_type> rest = calls_.as_span();
    for (std::size_t t = 0; t < Threads; ++t) {
      auto [mine, others] = std::move(rest).split_at(Calls);
      all[t] = recorder<Op, Result>(mine, time_);
      rest = others;
    }
    return all;
  }
  /** @brief Call number `thread * Calls + n`. */
  [[nodiscard]] span<const call_type> calls() const noexcept RELOCO_LIFETIMEBOUND { return calls_.as_span(); }
  /** @brief See the free function `check`. When all threads have ended. */
  template <typename Model>
  [[nodiscard]] result<verdict> check(const Model &initial, allocator_ref alloc,
                                      std::uint64_t most = 10'000'000) const noexcept {
    return linearizable::check(initial, calls(), alloc, most);
  }

private:
  array<call_type, Threads * Calls> calls_{};
  clock time_;
};

} // namespace reloco::linearizable
