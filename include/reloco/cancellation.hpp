// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cancellation.hpp
 * @brief `reloco::cancellation_source` and `reloco::cancellation_token`: asking running work to stop early.
 *
 * The owner of some work keeps a `cancellation_source`; the work receives `cancellation_token`s from it. Calling
 * `cancel()` on the source is a request, not an interruption: the work checks its token at points where stopping is
 * safe (`is_cancelled()`, or `check()`, which yields `error::operation_canceled`) and returns. A token can also wait:
 * `wait_for(d)` sleeps up to `d` and returns early on cancellation, which makes a poll interval or retry delay
 * interruptible.
 *
 * Cancellation is one-way and permanent. A default-constructed token is never cancelled, for callers that do not
 * support cancellation. Tokens refer to their source, which must outlive them; the source is neither copyable nor
 * movable.
 *
 * @code
 * reloco::cancellation_source stop;
 * std::thread worker([token = stop.token()]() noexcept {
 *   while (!token.is_cancelled()) {
 *     poll_device();
 *     (void)token.wait_for(reloco::duration::from_millis(100)); // returns at once on cancel()
 *   }
 * });
 * stop.cancel();
 * worker.join();
 * @endcode
 */

#include "detail/assert.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "event.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "send_sync.hpp"
#include "value_ptr.hpp"

namespace reloco {

class cancellation_token;

/** @brief Owner side: cancels every token it handed out. */
class cancellation_source {
public:
  cancellation_source() noexcept = default;
  cancellation_source(const cancellation_source &) = delete;
  cancellation_source &operator=(const cancellation_source &) = delete;

  /** @brief Requests cancellation and wakes every token waiting on this source. Later calls do nothing. */
  void cancel() noexcept { cancelled_.set(); }

  /** @brief Whether `cancel()` was called. */
  [[nodiscard]] bool is_cancelled() const noexcept { return cancelled_.is_set(); }

  /** @brief A token observing this source. The source must outlive it. */
  [[nodiscard]] cancellation_token token() & noexcept RELOCO_LIFETIMEBOUND;

private:
  friend class cancellation_token;
  event cancelled_;
};

/** @brief Work side: a cheap, copyable view of one source, or of none. */
class RELOCO_POINTER cancellation_token {
public:
  /** @brief A token that is never cancelled. */
  constexpr cancellation_token() noexcept = default;

  /** @brief Whether this token observes a source at all. */
  [[nodiscard]] bool can_be_cancelled() const noexcept { return static_cast<bool>(source_); }

  /** @brief Whether cancellation was requested. */
  [[nodiscard]] bool is_cancelled() const noexcept {
    RELOCO_UNSAFE("source_ is null or the source that made this token, which keeps it alive while tokens exist") {
      return source_ && source_->is_cancelled();
    }
  }

  /** @brief `error::operation_canceled` once cancellation was requested; success otherwise. */
  [[nodiscard]] result<void> check() const noexcept {
    if (is_cancelled())
      return reloco::unexpected(error::operation_canceled);
    return {};
  }

  /** @brief Sleeps until cancellation. The token must be able to be cancelled, or this would never return. */
  RELOCO_MIGHT_SLEEP void wait() const noexcept {
    RELOCO_ASSERT(can_be_cancelled(), "cancellation_token::wait: a default token is never cancelled");
    RELOCO_UNSAFE("can_be_cancelled() (asserted above) means source_ is the live source that made this token") {
      source_->cancelled_.wait();
    }
  }

#if RELOCO_DETAIL_INSTANT_HAS_NOW
  /**
   * @brief Sleeps up to @p timeout, returning early on cancellation. `true` if cancelled. A token that cannot be
   * cancelled sleeps for the whole timeout.
   */
  [[nodiscard]] RELOCO_MIGHT_SLEEP bool wait_for(duration timeout) const noexcept {
    RELOCO_UNSAFE(
        "source_ is null (checked first) or the source that made this token, which keeps it alive while tokens exist") {
      if (source_)
        return source_->cancelled_.wait_for(timeout);
    }
    event never;
    return never.wait_for(timeout);
  }
#endif

private:
  friend class cancellation_source;
  explicit cancellation_token(value_ptr<cancellation_source> source RELOCO_LIFETIMEBOUND) noexcept : source_(source) {}

  value_ptr<cancellation_source> source_;
};

inline cancellation_token cancellation_source::token() & noexcept {
  return cancellation_token(value_ptr<cancellation_source>(this));
}

/** @brief A token is a shared borrow of its source (Rust's `&T`): it moves to and is shared with other threads when
 * the source is Sync. */
template <>
struct RELOCO_UNSAFE("a token only reads its source through const members, and the source's event is Sync")
    is_send<cancellation_token> : std::bool_constant<is_sync_v<cancellation_source>> {};
template <>
struct RELOCO_UNSAFE("a token only reads its source through const members, and the source's event is Sync")
    is_sync<cancellation_token> : std::bool_constant<is_sync_v<cancellation_source>> {};

} // namespace reloco
