// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file child.hpp
 * @brief Waits for a `posix::child` to end without blocking a thread: `async_wait_child` with a handler (C++17) or
 * awaited in a coroutine (C++20).
 *
 * @code
 * auto child = reloco::posix::command::create("make")->spawn();
 *
 * io::wait_child_operation<reactor> op(r);
 * io::async_wait_child(op, *child, [](reloco::result<reloco::posix::exit_status> s) noexcept { ... });
 *
 * auto status = co_await io::async_wait_child(r, *child, stop);
 * @endcode
 *
 * It waits on a descriptor for that one process: a pidfd on Linux (5.3 or later), a kqueue holding an `EVFILT_PROC` on
 * the BSDs and macOS. So it works on every platform that watches descriptors, needs no `SIGCHLD` handler, and leaves
 * the other children of the program alone.
 *
 * - Where there is neither, it ends with `unsupported_operation`. Wait on a thread instead:
 *   `run_blocking(r, pool, [&child]() noexcept { return child.wait(); })` (`blocking_pool.hpp`).
 * - Cancelling ends the wait, not the child: `kill` it, and wait again.
 * - Unlike `child::wait`, it leaves the input pipe alone. Close it (`take_input`) if the child reads to its end.
 * - For the output, make the end that `take_output` gives non-blocking and read it with `fd_ops.hpp` or `async_fd.hpp`.
 *
 * The child must outlive the wait. Nothing is allocated. On Windows use `handle_wait.hpp`.
 *
 * Empty unless `RELOCO_IO_HAS_POSIX` and `RELOCO_HAS_POSIX_OS`.
 */

#include "../posix/process.hpp"
#include "fd_ops.hpp"

#if RELOCO_IO_HAS_POSIX && RELOCO_HAS_POSIX_OS

#include "../c_fd.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../value_ptr.hpp"

#include <memory>
#include <utility>

namespace reloco::io {

namespace detail::fd {

/** @brief A descriptor that becomes readable when the process ends. `no_child_process` if it is gone already;
 * `unsupported_operation` where the system has no such descriptor. */
[[nodiscard]] RELOCO_API result<owned_c_fd> open_process(pid_t pid) noexcept;

class RELOCO_POINTER wait_child_op {
public:
  using value_type = reloco::posix::exit_status;
  static constexpr io_events wanted = io_events::readable();
  static constexpr bool owns_fd = true;

  explicit wait_child_op(reloco::posix::child &c RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : child_(std::addressof(c)) {}

  /** @brief Only after an attempt that would block. */
  [[nodiscard]] int fd() const noexcept { return process_.has_value() ? process_->borrow().as_raw() : -1; }

  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    if (auto ended = ask(); ended.has_value()) {
      return ended;
    }
    if (process_.has_value()) {
      return nullopt; // woken for nothing
    }
    RELOCO_UNSAFE("child_ is the child the operation was made for, captured, so it outlives the operation") {
      result<owned_c_fd> opened = open_process(child_->id());
      if (!opened) {
        if (opened.error() == error::no_child_process) {
          // It has ended since the first look, or is on its way out: the BSDs and macOS stop knowing a process before
          // it can be waited for. It runs no code any more, so this returns at once.
          return child_->wait();
        }
        return result<value_type>(reloco::unexpected(opened.error()));
      }
      process_.emplace(std::move(*opened));
    }
    return nullopt; // readable at once if it has ended meanwhile
  }

private:
  [[nodiscard]] optional<result<value_type>> ask() noexcept {
    RELOCO_UNSAFE("child_ is the child the operation was made for, captured, so it outlives the operation") {
      const result<optional<value_type>> status = child_->try_wait();
      if (!status) {
        return result<value_type>(reloco::unexpected(status.error()));
      }
      if (status->has_value()) {
        return result<value_type>(**status);
      }
    }
    return nullopt;
  }

  value_ptr<reloco::posix::child> child_;
  optional<owned_c_fd> process_{};
};

} // namespace detail::fd

/** @brief Runs `async_wait_child`. */
template <typename Reactor> using wait_child_operation = fd_operation<Reactor, detail::fd::wait_child_op>;

/** @brief Waits until @p c ends; the handler gets its `posix::exit_status`, on the reactor. */
template <typename Reactor, typename Handler>
void async_wait_child(wait_child_operation<Reactor> &op, reloco::posix::child &c RELOCO_LIFETIME_CAPTURE_BY(op),
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::wait_child_op(c), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_wait_child(wait_child_operation<Reactor> &op, reloco::posix::child &c RELOCO_LIFETIME_CAPTURE_BY(op),
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                      const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::wait_child_op(c), std::forward<Handler>(handler), std::addressof(cancel));
}

} // namespace reloco::io

#include "async_fd.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief `co_await`: waits until @p c ends. Yields its `posix::exit_status`. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::wait_child_op> async_wait_child(const Reactor &r RELOCO_LIFETIMEBOUND,
                                                                reloco::posix::child &c RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::wait_child_op(c), nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::wait_child_op>
async_wait_child(const Reactor &r RELOCO_LIFETIMEBOUND, reloco::posix::child &c RELOCO_LIFETIMEBOUND,
                 const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::wait_child_op(c), std::addressof(cancel)};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "child.ipp"
#endif

#endif // RELOCO_IO_HAS_POSIX && RELOCO_HAS_POSIX_OS
