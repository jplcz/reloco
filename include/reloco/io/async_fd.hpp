// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file async_fd.hpp
 * @brief Non-blocking file descriptor and socket operations as `co_await`-able reactor waits (C++20):
 * `async_read_some`, `async_read`, `async_write_some`, `async_write`, `async_accept`, `async_connect`.
 *
 * @code
 * reloco::task<void> echo(reactor &r, int fd, reactor::cancel_signal &stop) {
 *   reloco::array<std::byte, 4096> buf{};
 *   for (;;) {
 *     auto n = co_await reloco::io::async_read_some(r, fd, reloco::span<std::byte>(buf), stop);
 *     const std::size_t got = co_await std::move(n); // an error, or operation_canceled, ends echo()
 *     if (got == 0) co_return {};                     // end of file
 *     auto w = co_await reloco::io::async_write(r, fd, reloco::span<const std::byte>(buf).first(got), stop);
 *     co_await std::move(w);
 *   }
 * }
 * @endcode
 *
 * Each operation first tries the system call. Only if it would block does it arm a oneshot watch and suspend;
 * when the descriptor becomes ready it tries again on the reactor, rearming after a spurious wakeup or partial
 * progress. So a descriptor that is already ready costs no reactor round trip, and the watch, like every reactor
 * object, lives inside the awaiter, in the coroutine frame: nothing is allocated.
 *
 * The descriptor must be non-blocking (`async_accept` returns non-blocking, close-on-exec descriptors). Run one read
 * and one write at a time per descriptor: two operations waiting for the same readiness on one descriptor would
 * each register a watch for it, which epoll rejects.
 *
 * With a `cancel_signal`, an operation ends with `operation_canceled` once the signal is emitted and nothing has
 * completed yet. An operation that had already transferred data when the signal came completes normally instead, so
 * no data read from the descriptor is lost. `async_read` and `async_write` may have transferred part of the buffer
 * before an error or cancellation; use the `_some` forms to account for every byte.
 *
 * Writes to sockets use `MSG_NOSIGNAL` where it exists, so a closed peer gives `broken_pipe` rather than `SIGPIPE`.
 * Elsewhere (macOS), and for pipes, ignore `SIGPIPE` or set `SO_NOSIGPIPE`.
 *
 * For C++17 and callback-driven code, `fd_ops.hpp` has the same operations with completion handlers.
 *
 * On Windows, with `iocp_platform`, the four that read and write work on sockets, as `fd_ops.hpp` tells.
 *
 * Empty unless `RELOCO_HAS_COROUTINES` and `RELOCO_IO_HAS_FD_OPS`.
 */

#include "coroutine.hpp"
#include "fd_ops.hpp"

#if RELOCO_HAS_COROUTINES && RELOCO_IO_HAS_FD_OPS

#include "../error_errno.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"

#include <atomic>
#include <coroutine>
#include <cstddef>
#include <cstring>
#include <type_traits>
#include <utility>

namespace reloco::io {

#if RELOCO_IO_HAS_POSIX

/**
 * @brief Awaitable of the `async_*` operations: tries @p Op, and while it would block, waits for the descriptor on
 * a oneshot watch and tries again from the reactor callback.
 *
 * The outcome is decided once. `state_` tells who decides: the callback trying the operation (`attempting`), or
 * nobody yet (`idle`), or it is decided (`done`). A cancellation that finds the callback attempting only leaves a
 * flag; the callback then completes with what the attempt gave, or with `operation_canceled` if it would block, so
 * bytes the attempt already moved are never thrown away. The watch's callbacks never overlap (the reactor
 * serializes them), so rearming from inside the callback cannot lose a readiness report.
 */
template <typename Reactor, typename Op> class [[nodiscard]] RELOCO_POINTER fd_awaiter {
public:
  using value_type = typename Op::value_type;

  fd_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, Op op,
             value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), op_(std::move(op)), cancel_(cancel) {}
  fd_awaiter(const fd_awaiter &) = delete;
  fd_awaiter &operator=(const fd_awaiter &) = delete;
  fd_awaiter(fd_awaiter &&) = delete;
  fd_awaiter &operator=(fd_awaiter &&) = delete;
  ~fd_awaiter() = default;

  [[nodiscard]] bool await_ready() noexcept {
    RELOCO_UNSAFE("cancel_ is null or the signal the async_* function took by lifetimebound reference, which outlives "
                  "this awaiter") {
      if (cancel_ && cancel_->emitted()) {
        outcome_.emplace(reloco::unexpected(error::operation_canceled));
        return true;
      }
    }
    if (auto r = op_.attempt(); r.has_value()) {
      outcome_.emplace(std::move(*r));
      return true;
    }
    return false;
  }

  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    // The handlers reach this awaiter through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this awaiter does not move while suspended (its coroutine frame holds it), and what holds its handlers dies "
        "with it, so they never run on a dead awaiter") {
      const io::detail::pinned_self<fd_awaiter> self(this);
      watch_.on_ready([self](io_events) noexcept { self->on_ready(); });
      if (cancel_) {
        slot_.on_cancel([self]() noexcept { self->on_cancel(); });
      }
    }
    if (cancel_) {
      RELOCO_UNSAFE("cancel_ is not null (checked above) and outlives this awaiter; the slot disconnects when the "
                    "awaiter settles or dies") {
        slot_.connect(*cancel_);
      }
    }
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which is lifetimebound to this awaiter") {
      if (auto armed = watch_.arm(*reactor_, op_.fd(), Op::wanted, trigger::oneshot); !armed && decide()) {
        outcome_.emplace(reloco::unexpected(armed.error()));
        (void)slot_.disconnect();
        return false; // never suspended, and nobody else will complete
      }
    }
    return sync_.finish_setup(); // nothing of *this after this line
  }

  [[nodiscard]] result<value_type> await_resume() noexcept {
    RELOCO_ASSERT(outcome_.has_value(), "io: descriptor operation resumed without an outcome");
    optional<result<value_type>> outcome = std::exchange(outcome_, nullopt);
    return std::move(*outcome);
  }

private:
  enum : int { idle, attempting, done };

  /** @brief Takes the decision from `idle`. */
  [[nodiscard]] bool decide() noexcept {
    int expected = idle;
    return state_.compare_exchange_strong(expected, done, std::memory_order_acq_rel);
  }

  void finish(result<value_type> &&outcome) noexcept {
    outcome_.emplace(std::move(outcome));
    sync_.complete(); // may resume, and so destroy, *this
  }

  void on_ready() noexcept {
    int expected = idle;
    if (!state_.compare_exchange_strong(expected, attempting, std::memory_order_acq_rel)) {
      return; // already decided
    }
    if (auto r = op_.attempt(); r.has_value()) {
      state_.store(done, std::memory_order_release);
      (void)slot_.disconnect();
      finish(std::move(*r));
      return;
    }
    if (cancel_requested_.load(std::memory_order_acquire)) {
      state_.store(done, std::memory_order_release);
      finish(reloco::unexpected(error::operation_canceled));
      return;
    }
    if (auto again = watch_.rearm(Op::wanted, trigger::oneshot); !again) {
      state_.store(done, std::memory_order_release);
      (void)slot_.disconnect();
      finish(reloco::unexpected(again.error()));
      return;
    }
    state_.store(idle, std::memory_order_release);
    // A cancellation that came during the attempt found it `attempting` and left only the flag.
    if (cancel_requested_.load(std::memory_order_acquire) && decide()) {
      (void)watch_.cancel();
      finish(reloco::unexpected(error::operation_canceled));
    }
  }

  void on_cancel() noexcept {
    cancel_requested_.store(true, std::memory_order_release);
    if (decide()) {
      (void)watch_.cancel();
      finish(reloco::unexpected(error::operation_canceled));
    }
  }

  // Everything the callbacks touch is declared before watch_ and slot_, so it outlives their destructors (which
  // wait for a callback still running on another thread).
  value_ptr<const Reactor> reactor_;
  Op op_;
  value_ptr<const typename Reactor::cancel_signal> cancel_;
  optional<result<value_type>> outcome_{};
  detail::wait_sync sync_{};
  std::atomic<int> state_{idle};
  std::atomic<bool> cancel_requested_{false};
  typename Reactor::watch watch_{};
  typename Reactor::cancel_slot slot_{};
};

#else

/** @brief Awaitable of the `async_*` operations: runs @p Op with an `fd_operation`, unless it is done at once. */
template <typename Reactor, typename Op> class [[nodiscard]] RELOCO_POINTER fd_awaiter {
public:
  using value_type = typename Op::value_type;

  fd_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, Op op,
             value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : op_(std::move(op)), cancel_(cancel), operation_(r) {}
  fd_awaiter(const fd_awaiter &) = delete;
  fd_awaiter &operator=(const fd_awaiter &) = delete;
  ~fd_awaiter() = default;

  [[nodiscard]] bool await_ready() noexcept {
    RELOCO_UNSAFE("cancel_ is null or the signal the async_* function took by lifetimebound reference, which outlives "
                  "this awaiter") {
      if (cancel_ && cancel_->emitted()) {
        outcome_.emplace(reloco::unexpected(error::operation_canceled));
        return true;
      }
    }
    if (auto r = op_.advance(nullopt); r.has_value()) {
      outcome_.emplace(std::move(*r));
      return true;
    }
    return false;
  }

  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    // The handler reaches this awaiter through a raw pointer, as operation_ holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this awaiter does not move while suspended (its coroutine frame holds it), and operation_, destroyed "
        "first, drops the handler, so it never runs on a dead awaiter; cancel_ outlives it") {
      const io::detail::pinned_self<fd_awaiter> self(this);
      operation_.start(std::move(op_), [self](result<value_type> v) noexcept { self->finish(std::move(v)); }, cancel_);
    }
    return sync_.finish_setup(); // nothing of *this after this line
  }

  [[nodiscard]] result<value_type> await_resume() noexcept {
    RELOCO_ASSERT(outcome_.has_value(), "io: socket operation resumed without an outcome");
    optional<result<value_type>> outcome = std::exchange(outcome_, nullopt);
    return std::move(*outcome);
  }

private:
  void finish(result<value_type> &&outcome) noexcept {
    outcome_.emplace(std::move(outcome));
    sync_.complete(); // may resume, and so destroy, *this
  }

  Op op_;
  value_ptr<const typename Reactor::cancel_signal> cancel_;
  optional<result<value_type>> outcome_{};
  detail::wait_sync sync_{};
  fd_operation<Reactor, Op> operation_; // destroyed first
};

#endif // RELOCO_IO_HAS_POSIX

// ---- the operations ---------------------------------------------------------------------------------------------
// Each takes an optional cancel_signal as its last argument.

/** @brief Reads what is available, at most `buf.size()` bytes, waiting until something is. Yields the count; 0 means
 * end of file (or an empty @p buf). */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_some_step>>
async_read_some(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, span<std::byte> buf RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::read_some_step(buf)), nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_some_step>>
async_read_some(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, span<std::byte> buf RELOCO_LIFETIMEBOUND,
                const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::read_some_step(buf)), std::addressof(cancel)};
}

/** @brief Reads until @p buf is full or the end of file. Yields the count: less than `buf.size()` only at the end
 * of file. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_all_step>>
async_read(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, span<std::byte> buf RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::read_all_step(buf)), nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_all_step>>
async_read(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, span<std::byte> buf RELOCO_LIFETIMEBOUND,
           const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::read_all_step(buf)), std::addressof(cancel)};
}

/** @brief Writes as much of @p data as fits now, waiting until something does. Yields the count. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::write_some_step>>
async_write_some(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd,
                 span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::write_some_step(data)), nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::write_some_step>>
async_write_some(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, span<const std::byte> data RELOCO_LIFETIMEBOUND,
                 const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::write_some_step(data)), std::addressof(cancel)};
}

/** @brief Writes all of @p data. Yields `data.size()`. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::write_all_step>>
async_write(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd,
            span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::write_all_step(data)), nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::write_all_step>>
async_write(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, span<const std::byte> data RELOCO_LIFETIMEBOUND,
            const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::write_all_step(data)), std::addressof(cancel)};
}

#if RELOCO_IO_HAS_POSIX
/** @brief Accepts a connection on the listening socket @p fd. Yields the new descriptor (non-blocking,
 * close-on-exec), which the caller closes. Use `getpeername` for the peer's address. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::accept_op> async_accept(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::accept_op(fd), nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::accept_op>
async_accept(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd,
             const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::accept_op(fd), std::addressof(cancel)};
}

/** @brief Connects the non-blocking socket @p fd to @p addr (a `sockaddr_in`, `sockaddr_in6`, `sockaddr_un`, ...;
 * copied, so it may be a temporary). Ends when the connection is established, or with its error. */
template <typename Reactor, typename SockAddr>
fd_awaiter<Reactor, detail::fd::connect_op> async_connect(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd,
                                                          const SockAddr &addr) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::connect_op(fd, detail::fd::to_storage(addr), sizeof(SockAddr)), nullptr};
}
template <typename Reactor, typename SockAddr>
fd_awaiter<Reactor, detail::fd::connect_op>
async_connect(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, const SockAddr &addr,
              const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::connect_op(fd, detail::fd::to_storage(addr), sizeof(SockAddr)), std::addressof(cancel)};
}

#endif // RELOCO_IO_HAS_POSIX

} // namespace reloco::io

namespace reloco {

template <typename Platform, typename Op>
struct RELOCO_UNSAFE(
    "under a multi-threaded reactor the awaiter's callbacks run on whichever thread drives it, one at "
    "a time: state_ and wait_sync's countdown decide which side touches the plain fields, and the "
    "borrowed reactor and cancel signal are Sync and outlive the awaiter; the coroutine it resumes was "
    "checked Send where it suspended (await_suspend requires it, rule T4)")
    is_send<io::fd_awaiter<io::basic_reactor<Platform, io::multi_threaded>, Op>> : std::true_type {};
template <typename Platform, typename Op>
struct RELOCO_UNSAFE(
    "under a multi-threaded reactor the awaiter's callbacks run on whichever thread drives it, one at "
    "a time: state_ and wait_sync's countdown decide which side touches the plain fields, and the "
    "borrowed reactor and cancel signal are Sync and outlive the awaiter; the coroutine it resumes was "
    "checked Send where it suspended (await_suspend requires it, rule T4)")
    is_sync<io::fd_awaiter<io::basic_reactor<Platform, io::multi_threaded>, Op>> : std::true_type {};

} // namespace reloco

#endif // RELOCO_HAS_COROUTINES && RELOCO_IO_HAS_FD_OPS
