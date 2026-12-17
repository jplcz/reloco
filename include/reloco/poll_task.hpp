// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file poll_task.hpp
 * @brief `poll_task<T>`: drives a `task<T>` as a future (C++20 coroutines).
 *
 * `task<T>` is driven with `resume()`/`done()`. A scheduler that works in
 * terms of `poll(context&)` needs an adapter, and this is it: each `poll`
 * resumes the coroutine once and reports `ready(result<T>)` if it finished
 * or `pending` if it suspended.
 *
 * How does a suspended coroutine get resumed later? A leaf awaiter (the
 * thing at the bottom of a `co_await` chain, e.g. a timer or a device
 * request) needs the waker. Construct the `poll_task` with a `waker_slot`
 * that your awaiters also reference: each `poll` stores the context's
 * current waker into the slot, so an awaiter can copy `slot.current` when
 * it suspends and call `wake()` when its event happens. After the wake the
 * scheduler polls again, which resumes the coroutine.
 */

#include "coroutine.hpp"

#if RELOCO_HAS_COROUTINES

#include "detail/assert.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "poll.hpp"
#include "value_ptr.hpp"
#include "waker.hpp"

#include <utility>

namespace reloco {

/** @brief Shared place where `poll_task` publishes the waker of the poll in progress. */
struct RELOCO_POINTER waker_slot {
  waker current;
};

template <typename T> class RELOCO_OWNER poll_task {
public:
  explicit poll_task(task<T> t, value_ptr<waker_slot> slot = nullptr) noexcept : task_(std::move(t)), slot_(slot) {}

  poll_task(const poll_task &) = delete;
  poll_task &operator=(const poll_task &) = delete;
  poll_task(poll_task &&) = default;
  poll_task &operator=(poll_task &&) = default;

  /** @brief Resumes the task once. Polling a task that already delivered its result is a checked failure. */
  [[nodiscard]] reloco::poll<result<T>> poll(context &cx) noexcept {
    RELOCO_ASSERT(!delivered_, "poll_task::poll: polled again after the result was delivered");
    RELOCO_UNSAFE("@@REASON@@") {
      if (slot_)
        slot_->current = cx.get_waker();
    }
    task_.resume();
    if (!task_.done())
      return reloco::poll<result<T>>::pending();
    delivered_ = true;
    return reloco::poll<result<T>>::ready(task_.take());
  }

private:
  task<T> task_;
  value_ptr<waker_slot> slot_;
  bool delivered_ = false;
};

} // namespace reloco

#endif
