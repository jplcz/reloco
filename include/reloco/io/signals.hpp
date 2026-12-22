// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file signals.hpp
 * @brief `io::signal_set<Reactor>`: POSIX signals delivered on a reactor, through a completion handler (C++17) or
 * `co_await io::wait_signal(set)` (C++20).
 *
 * @code
 * io::signal_set<reactor> sigs(r);
 * (void)sigs.add(SIGINT);
 * (void)sigs.add(SIGTERM);
 * sigs.async_wait([&r](reloco::result<int> signo) noexcept {
 *   if (signo) r.stop(); // runs on the reactor, not in the signal handler
 * });
 * (void)r.run();
 * @endcode
 *
 * reloco changes a signal's action only for a signal you `add` here; it never installs, ignores or blocks one by
 * itself (not even `SIGPIPE`).
 *
 * `add(signo)` installs a handler for the signal (the first set to add it saves the previous action; the last to
 * remove it restores that action). The handler does only async-signal-safe things: it counts the signal for every
 * set that has added it, and wakes each such set's descriptor (`posix_wakeup`, an eventfd or a pipe). Waiting is a
 * descriptor operation like those in `fd_ops.hpp`, so it works on every platform: epoll, kqueue, poll and select.
 *
 * - **Nothing is lost while nobody waits.** Signals that arrive between waits are counted and handed out by the next
 *   waits, one per occurrence. (The kernel itself merges a standard signal that arrives again while still pending, so
 *   two quick `kill`s may be one signal.)
 * - One `async_wait` (or `wait_signal`) at a time per set. The handler runs exactly once per wait, always from the
 *   reactor, never inside `async_wait`. Only a pending wait keeps `run()` going.
 * - `cancel()`, or a `cancel_signal` passed to the wait, ends a pending wait with `operation_canceled`.
 * - Several sets, on one reactor or on several, may add the same signal: each gets every occurrence.
 * - At most `RELOCO_IO_MAX_SIGNAL_SETS` sets (default 16) have signals at a time, and only signals below 64.
 *   `SIGKILL` and `SIGSTOP` cannot be caught.
 * - Signals are a process-wide resource: do not change the action of a signal a set has added (with `sigaction` or
 *   `signal`) until it is removed again. Threads should not block the signal, or it is delivered to none of them.
 *
 * Empty unless `RELOCO_IO_HAS_POSIX`. User space only.
 */

#include "../coroutine.hpp"
#include "fd_ops.hpp"

#if RELOCO_IO_HAS_POSIX

#include "../optional.hpp"
#include "../value_ptr.hpp"
#include "posix.hpp"
#include "reactor.hpp"

#include <cstddef>
#include <utility>

#ifndef RELOCO_IO_MAX_SIGNAL_SETS
#define RELOCO_IO_MAX_SIGNAL_SETS 16
#endif

namespace reloco::io {

template <typename Reactor> class signal_set;
namespace detail {
template <typename Reactor> struct sig_access;
}

namespace detail::sig {

/** @brief Signals are numbered below this (one bit each in a 64-bit mask). */
inline constexpr int max_signal = 64;
inline constexpr std::size_t no_slot = ~std::size_t{0};

/** @brief Takes a registry slot for @p wake, which `wake.signal()` is called on when one of the slot's signals
 * arrives. `capacity_exceeded` when all `RELOCO_IO_MAX_SIGNAL_SETS` slots are taken. */
[[nodiscard]] RELOCO_UNSAFE("callers detach the slot before wake is destroyed or moved: the registry keeps its address")
    RELOCO_API result<std::size_t> attach(posix_wakeup &wake) noexcept;
/** @brief Removes every signal of @p slot and frees it; returns once no signal handler still uses it. */
RELOCO_API void detach(std::size_t slot) noexcept;
/** @brief Adds @p signo to @p slot, installing the process-wide handler for it if no slot had it. */
[[nodiscard]] RELOCO_API result<void> add(std::size_t slot, int signo) noexcept;
/** @brief Removes @p signo from @p slot (dropping its pending occurrences), restoring the signal's previous action
 * when no slot has it any more. `not_found` if the slot did not have it. */
[[nodiscard]] RELOCO_API result<void> remove(std::size_t slot, int signo) noexcept;
/** @brief One pending occurrence of a signal of @p slot, or nothing. */
[[nodiscard]] RELOCO_API optional<int> take(std::size_t slot) noexcept;

/** @brief The descriptor operation of a signal wait: drain the wakeup, then take an occurrence. */
class RELOCO_POINTER wait_op {
public:
  using value_type = int;
  static constexpr io_events wanted = io_events::readable();

  wait_op(posix_wakeup &wake RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS, std::size_t slot) noexcept
      : wake_(&wake), slot_(slot) {}

  [[nodiscard]] int fd() const noexcept {
    RELOCO_UNSAFE("wake_ was captured from a live wakeup that outlives this operation (capture_by_this)") {
      return wake_->fd();
    }
  }

  [[nodiscard]] optional<result<int>> attempt() noexcept {
    // Drain first, then look: a signal counted after the look also wakes the descriptor after the drain.
    RELOCO_UNSAFE("wake_ was captured from a live wakeup that outlives this operation (capture_by_this)") {
      wake_->drain();
    }
    if (auto signo = take(slot_); signo.has_value()) {
      return result<int>(*signo);
    }
    return nullopt;
  }

private:
  value_ptr<posix_wakeup> wake_;
  std::size_t slot_{no_slot};
};

} // namespace detail::sig

/**
 * @brief A set of POSIX signals delivered on @p Reactor. See the file comment.
 */
template <typename Reactor> class signal_set {
public:
  using handler_type = typename fd_operation<Reactor, detail::sig::wait_op>::handler_type;

  explicit signal_set(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(std::addressof(r)), op_(r) {}
  /** @brief Handlers run on @p s. */
  signal_set(const Reactor &r RELOCO_LIFETIMEBOUND, const typename Reactor::strand &s RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), op_(r, s) {}
  signal_set(const signal_set &) = delete;
  signal_set &operator=(const signal_set &) = delete;
  signal_set(signal_set &&) = delete;
  signal_set &operator=(signal_set &&) = delete;
  /** @brief Removes every signal (restoring their actions when no other set has them) and drops a pending wait. */
  ~signal_set() { clear(); }

  /** @brief Starts catching @p signo. `invalid_argument` for a signal that cannot be caught or is not below 64,
   * `capacity_exceeded` when too many sets have signals; adding a signal twice does nothing. */
  [[nodiscard]] result<void> add(int signo) noexcept {
    if (slot_ == detail::sig::no_slot) {
      if (auto opened = wake_.open(); !opened) {
        return opened;
      }
      result<std::size_t> slot = reloco::unexpected(error::invalid_state);
      RELOCO_UNSAFE("wake_ is a member of this set, which cannot move and detaches the slot in clear() before it "
                    "is destroyed") {
        slot = detail::sig::attach(wake_);
      }
      if (!slot) {
        wake_.close();
        return reloco::unexpected(slot.error());
      }
      slot_ = slot.value();
    }
    return detail::sig::add(slot_, signo);
  }

  /** @brief Stops catching @p signo, dropping its occurrences not yet handed out. `not_found` if not added. */
  [[nodiscard]] result<void> remove(int signo) noexcept {
    if (slot_ == detail::sig::no_slot) {
      return reloco::unexpected(error::not_found);
    }
    return detail::sig::remove(slot_, signo);
  }

  /** @brief Removes every signal. A pending wait stays pending (and is woken by nothing) until cancelled. */
  void clear() noexcept {
    if (slot_ != detail::sig::no_slot) {
      detail::sig::detach(slot_);
      slot_ = detail::sig::no_slot;
    }
  }

  /** @brief Waits for the next signal: @p handler gets its number, on the reactor. Add a signal first
   * (`invalid_state` otherwise). */
  template <typename Handler>
  void async_wait(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    start(std::forward<Handler>(handler), nullptr);
  }
  /** @brief `async_wait` that ends with `operation_canceled` when @p cancel is emitted. */
  template <typename Handler>
  void async_wait(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                  const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    start(std::forward<Handler>(handler), std::addressof(cancel));
  }

  /** @brief Ends a pending wait with `operation_canceled`. Any thread. */
  void cancel() noexcept { op_.cancel(); }
  /** @brief Whether a wait is pending. */
  [[nodiscard]] bool busy() const noexcept { return op_.busy(); }

  [[nodiscard]] const Reactor &reactor() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which is lifetimebound to this set") {
      return *reactor_;
    }
  }
  const Reactor &reactor() const && = delete;

private:
  template <typename> friend struct detail::sig_access;

  template <typename Handler>
  void start(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             value_ptr<const typename Reactor::cancel_signal> cancel) noexcept {
    if (slot_ == detail::sig::no_slot) {
      op_.fail(std::forward<Handler>(handler), error::invalid_state); // nothing to wait for
      return;
    }
    op_.start(detail::sig::wait_op(wake_, slot_), std::forward<Handler>(handler), cancel);
  }

  // wake_ outlives op_ (whose watch is on wake_'s descriptor) and the registry slot (released in ~signal_set()).
  value_ptr<const Reactor> reactor_;
  posix_wakeup wake_{};
  std::size_t slot_{detail::sig::no_slot};
  fd_operation<Reactor, detail::sig::wait_op> op_;
};

#if RELOCO_HAS_COROUTINES
template <typename Reactor, typename Op> class fd_awaiter; // async_fd.hpp
#endif

namespace detail {
/** @brief What `wait_signal` needs from a set. */
template <typename Reactor> struct sig_access {
  static posix_wakeup &wake(signal_set<Reactor> &s RELOCO_LIFETIMEBOUND) noexcept { return s.wake_; }
#if RELOCO_HAS_COROUTINES
  /** @brief The awaiter of the set's next signal, built from its fields at once (Rust: a split borrow of disjoint
   * fields). */
  static fd_awaiter<Reactor, sig::wait_op> wait(signal_set<Reactor> &s RELOCO_LIFETIMEBOUND,
                                                const typename Reactor::cancel_signal *cancel) noexcept {
    posix_wakeup &wake = s.wake_;
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which is lifetimebound to the set") {
      return {*s.reactor_, wake.fd(), sig::wait_op(wake, s.slot_), cancel};
    }
  }
#endif
};
} // namespace detail

} // namespace reloco::io

namespace reloco {

template <typename Platform>
struct RELOCO_UNSAFE("a set is descriptors, a registry index and a multi-threaded fd_operation, whose callbacks run "
                     "on whichever thread drives the reactor anyway; reactor_ borrows the Sync reactor, which "
                     "outlives the set")
    is_send<io::signal_set<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("every member that changes a set is non-const; shared access only reads busy() (an atomic of "
                     "the multi-threaded fd_operation) and reactor_, a borrow of the Sync reactor")
    is_sync<io::signal_set<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};

} // namespace reloco

#if RELOCO_HAS_COROUTINES

#include "async_fd.hpp"

namespace reloco::io {

/** @brief `co_await`: the next signal of @p set (C++20). Yields its number, or `operation_canceled`. One wait at a
 * time per set; add a signal first. */
template <typename Reactor>
fd_awaiter<Reactor, detail::sig::wait_op> wait_signal(signal_set<Reactor> &set RELOCO_LIFETIMEBOUND) noexcept {
  return detail::sig_access<Reactor>::wait(set, nullptr);
}
template <typename Reactor>
fd_awaiter<Reactor, detail::sig::wait_op>
wait_signal(signal_set<Reactor> &set RELOCO_LIFETIMEBOUND,
            const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return detail::sig_access<Reactor>::wait(set, std::addressof(cancel));
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "signals.ipp"
#endif

#endif // RELOCO_IO_HAS_POSIX
