// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file fd_ops.hpp
 * @brief Non-blocking file descriptor and socket operations with completion handlers (C++17, POSIX):
 * `async_read_some`, `async_read`, `async_write_some`, `async_write`, `async_accept`, `async_connect`, each run by
 * an operation object the caller owns.
 *
 * @code
 * // Echo: one read, then one write, then the next read.
 * struct session {
 *   session(reactor &r, int fd) noexcept : fd(fd), rd(r), wr(r) {}
 *   void read() noexcept {
 *     io::async_read_some(rd, fd, reloco::span<std::byte>(buf), [this](reloco::result<std::size_t> n) noexcept {
 *       if (!n || n.value() == 0) return; // error, cancelled, or end of file
 *       io::async_write(wr, fd, reloco::span<const std::byte>(buf).first(n.value()),
 *                       [this](reloco::result<std::size_t> w) noexcept { if (w) read(); });
 *     });
 *   }
 *   int fd;
 *   reloco::array<std::byte, 4096> buf{};
 *   io::read_some_operation<reactor> rd;
 *   io::write_operation<reactor> wr;
 * };
 * @endcode
 *
 * An operation object (`read_some_operation<Reactor>`, `write_operation<Reactor>`, ...) holds everything one
 * operation needs: a watch, a completion, a cancel slot and the handler (`inplace_function`,
 * `RELOCO_IO_HANDLER_CAPACITY` bytes). Starting an operation allocates nothing. Like every reactor object it must
 * outlive the operation, and destroying it drops a handler not yet run (waiting for one running on another thread).
 *
 * - **The handler runs exactly once per start, always from the reactor**, never inside the `async_*` call, even
 *   when the system call succeeds at once (the outcome is then posted). So a handler that starts the next operation
 *   does not recurse.
 * - Each operation first tries the system call; only if it would block does it wait for readiness, and it tries
 *   again from the reactor, rearming after a spurious wakeup or partial progress.
 * - Start an operation object again only from its handler or after the handler has run. Run one read and one write
 *   at a time per descriptor; the descriptor must be non-blocking.
 * - `cancel()`, or emitting the `cancel_signal` passed at the start, ends the operation with `operation_canceled`
 *   unless it has already completed: data already moved is never thrown away (the operation then completes
 *   normally). `async_read` and `async_write` may have moved part of the buffer before an error or cancellation.
 * - Writes to sockets use `MSG_NOSIGNAL` where it exists, so a closed peer gives `broken_pipe` rather than
 *   `SIGPIPE`. Elsewhere (macOS), and for pipes, ignore `SIGPIPE` or set `SO_NOSIGPIPE`.
 *
 * The same operations are `co_await`-able waits in `async_fd.hpp` (C++20).
 *
 * Empty unless `RELOCO_IO_HAS_POSIX`.
 */

#include "posix.hpp"

#if RELOCO_IO_HAS_POSIX

#include "../error_errno.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "reactor.hpp"

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <type_traits>
#include <utility>

#include <sys/socket.h>
#include <unistd.h>

namespace reloco::io {

namespace detail {
/** @brief The borrow of whatever owns a descriptor, which a number does not show (see `phantom_borrow`). */
class RELOCO_POINTER RELOCO_PHANTOM_BORROW fd_owner_borrow {
public:
  constexpr fd_owner_borrow() noexcept = default;
  template <typename Owner>
  constexpr explicit fd_owner_borrow(const Owner &owner RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    (void)owner;
  }
};
} // namespace detail

/** @brief The descriptor an operation works on: a number, a `c_fd`, or anything with `borrow()`, such as an
 * `owned_c_fd` or a socket of `posix/socket.hpp`. It is borrowed until the operation ends. */
class RELOCO_POINTER fd_arg {
public:
  constexpr fd_arg(int fd) noexcept : fd_(fd) {}
  template <typename Handle,
            std::enable_if_t<std::is_convertible_v<decltype(std::declval<const Handle &>().as_raw()), int>, int> = 0>
  fd_arg(const Handle &handle RELOCO_LIFETIMEBOUND) noexcept : fd_(handle.as_raw()), owner_(handle) {}
  template <
      typename Owner,
      std::enable_if_t<std::is_convertible_v<decltype(std::declval<const Owner &>().borrow().as_raw()), int>, long> = 0>
  fd_arg(const Owner &owner RELOCO_LIFETIMEBOUND) noexcept : fd_(owner.borrow().as_raw()), owner_(owner) {}

  [[nodiscard]] constexpr operator int() const noexcept { return fd_; }

private:
  int fd_;
  [[maybe_unused]] RELOCO_NO_UNIQUE_ADDRESS detail::fd_owner_borrow owner_{};
};

namespace detail::fd {

[[nodiscard]] inline bool would_block(int e) noexcept {
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
  return e == EAGAIN || e == EWOULDBLOCK;
#else
  return e == EAGAIN;
#endif
}

/** @brief A byte count from a system call that succeeded (`n >= 0`). */
[[nodiscard]] inline std::size_t to_count(ssize_t n) noexcept {
  RELOCO_DEBUG_ASSERT(n >= 0, "io: negative byte count");
  // Only called for n >= 0 (asserted above).
  return static_cast<std::size_t>(n);
}

/**
 * @brief One operation, tried again until it completes. `attempt()` returns the outcome, or nothing when the
 * descriptor would block: the caller then waits for `wanted` readiness and calls it again. An operation keeps its
 * own progress between attempts.
 */
class RELOCO_POINTER read_some_op {
public:
  using value_type = std::size_t;
  static constexpr io_events wanted = io_events::readable();

  [[nodiscard]] int fd() const noexcept { return fd_; }

  read_some_op(int fd, span<std::byte> buf RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : fd_(fd), buf_(buf) {}

  [[nodiscard]] optional<result<std::size_t>> attempt() noexcept {
    for (;;) {
      ssize_t n = 0;
      // read writes at most buf_.size() bytes into buf_
      RELOCO_UNSAFE(
          "buf_ is the caller's span, borrowed for the operation, and read writes at most buf_.size() bytes into it") {
        n = ::read(fd_, buf_.data(), buf_.size());
      }
      if (n >= 0) {
        return result<std::size_t>(to_count(n));
      }
      if (errno == EINTR) {
        continue;
      }
      if (would_block(errno)) {
        return nullopt;
      }
      return result<std::size_t>(reloco::unexpected(detail::posix::last_error()));
    }
  }

private:
  int fd_{-1};
  span<std::byte> buf_;
};

/** @brief Reads until @p buf is full or the end of file; yields the bytes read. */
class RELOCO_POINTER read_all_op {
public:
  using value_type = std::size_t;
  static constexpr io_events wanted = io_events::readable();

  [[nodiscard]] int fd() const noexcept { return fd_; }

  read_all_op(int fd, span<std::byte> buf RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : fd_(fd), buf_(buf) {}

  [[nodiscard]] optional<result<std::size_t>> attempt() noexcept {
    while (done_ < buf_.size()) {
      const span<std::byte> rest = buf_.subspan(done_);
      ssize_t n = 0;
      // read writes at most rest.size() bytes into rest
      RELOCO_UNSAFE("rest is inside buf_, the caller's span borrowed for the operation, and read writes at most "
                    "rest.size() bytes") {
        n = ::read(fd_, rest.data(), rest.size());
      }
      if (n == 0) {
        break; // end of file: a short count
      }
      if (n > 0) {
        done_ += to_count(n);
        continue;
      }
      if (errno == EINTR) {
        continue;
      }
      if (would_block(errno)) {
        return nullopt;
      }
      return result<std::size_t>(reloco::unexpected(detail::posix::last_error()));
    }
    return result<std::size_t>(done_);
  }

private:
  int fd_{-1};
  span<std::byte> buf_;
  std::size_t done_{0};
};

/** @brief `send(MSG_NOSIGNAL)` on sockets, `write` on everything else (found out at the first `ENOTSOCK`). */
class writer {
public:
  explicit writer(int fd) noexcept : fd_(fd) {}
  [[nodiscard]] int fd() const noexcept { return fd_; }

  [[nodiscard]] ssize_t write(span<const std::byte> data) noexcept {
    ssize_t n = 0;
    bool sent = false;
    RELOCO_UNSAFE("send and write read at most data.size() bytes from data") {
#if defined(MSG_NOSIGNAL)
      if (!plain_) {
        n = ::send(fd_, data.data(), data.size(), MSG_NOSIGNAL);
        sent = n >= 0 || errno != ENOTSOCK;
        plain_ = !sent;
      }
#endif
      if (!sent) {
        n = ::write(fd_, data.data(), data.size());
      }
    }
    return n;
  }

private:
  int fd_{-1};
  bool plain_{false};
};

class RELOCO_POINTER write_some_op {
public:
  using value_type = std::size_t;
  static constexpr io_events wanted = io_events::writable();

  [[nodiscard]] int fd() const noexcept { return writer_.fd(); }

  write_some_op(int fd, span<const std::byte> data RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : writer_(fd), data_(data) {}

  [[nodiscard]] optional<result<std::size_t>> attempt() noexcept {
    for (;;) {
      const ssize_t n = writer_.write(data_);
      if (n >= 0) {
        return result<std::size_t>(to_count(n));
      }
      if (errno == EINTR) {
        continue;
      }
      if (would_block(errno)) {
        return nullopt;
      }
      return result<std::size_t>(reloco::unexpected(detail::posix::last_error()));
    }
  }

private:
  writer writer_;
  span<const std::byte> data_;
};

/** @brief Writes all of @p data; yields its size. */
class RELOCO_POINTER write_all_op {
public:
  using value_type = std::size_t;
  static constexpr io_events wanted = io_events::writable();

  [[nodiscard]] int fd() const noexcept { return writer_.fd(); }

  write_all_op(int fd, span<const std::byte> data RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : writer_(fd), data_(data) {}

  [[nodiscard]] optional<result<std::size_t>> attempt() noexcept {
    while (done_ < data_.size()) {
      const ssize_t n = writer_.write(data_.subspan(done_));
      if (n >= 0) {
        done_ += to_count(n);
        continue;
      }
      if (errno == EINTR) {
        continue;
      }
      if (would_block(errno)) {
        return nullopt;
      }
      return result<std::size_t>(reloco::unexpected(detail::posix::last_error()));
    }
    return result<std::size_t>(done_);
  }

private:
  writer writer_;
  span<const std::byte> data_;
  std::size_t done_{0};
};

/** @brief Accepts one connection; yields a non-blocking, close-on-exec descriptor the caller owns. */
class accept_op {
public:
  using value_type = int;
  static constexpr io_events wanted = io_events::readable();

  [[nodiscard]] int fd() const noexcept { return fd_; }

  explicit accept_op(int fd) noexcept : fd_(fd) {}

  [[nodiscard]] optional<result<int>> attempt() noexcept {
    for (;;) {
      int c = -1;
      RELOCO_UNSAFE("accept with null address arguments writes nothing") {
#if defined(SOCK_NONBLOCK) && defined(SOCK_CLOEXEC)
        c = ::accept4(fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
#else
        c = ::accept(fd_, nullptr, nullptr);
#endif
      }
      if (c >= 0) {
#if !(defined(SOCK_NONBLOCK) && defined(SOCK_CLOEXEC))
        if (auto set = detail::posix::make_nonblocking_cloexec(c); !set) {
          (void)::close(c);
          return result<int>(reloco::unexpected(set.error()));
        }
#endif
        return result<int>(c);
      }
      // A connection reset while queued is gone; wait for the next one.
      if (errno == EINTR || errno == ECONNABORTED) {
        continue;
      }
      if (would_block(errno)) {
        return nullopt;
      }
      return result<int>(reloco::unexpected(detail::posix::last_error()));
    }
  }

private:
  int fd_{-1};
};

/** @brief Connects @p fd to an address; finishes when the handshake does. */
class connect_op {
public:
  using value_type = void;
  static constexpr io_events wanted = io_events::writable();

  [[nodiscard]] int fd() const noexcept { return fd_; }

  connect_op(int fd, const sockaddr_storage &addr, socklen_t len) noexcept : fd_(fd), addr_(addr), len_(len) {}

  [[nodiscard]] optional<result<void>> attempt() noexcept {
    if (!started_) {
      started_ = true;
      int rc = 0;
      // addr_ holds a socket address of len_ bytes, one of the families async_connect accepts

      RELOCO_UNSAFE("addr_ holds a socket address of len_ bytes, one of the families async_connect accepts") {
        rc = ::connect(fd_, reinterpret_cast<const sockaddr *>(&addr_), len_);
      }

      if (rc == 0) {
        return result<void>();
      }
      // EINTR: the connection goes on in the background, as with EINPROGRESS.
      if (errno == EINPROGRESS || errno == EINTR) {
        return nullopt;
      }
      return result<void>(reloco::unexpected(detail::posix::last_error()));
    }
    int err = 0;
    socklen_t len = sizeof(err);
    int rc = 0;
    // err and len are live locals of the sizes getsockopt is told

    RELOCO_UNSAFE("err and len are live locals of the sizes getsockopt is told") {
      rc = ::getsockopt(fd_, SOL_SOCKET, SO_ERROR, &err, &len);
    }

    if (rc != 0) {
      return result<void>(reloco::unexpected(detail::posix::last_error()));
    }
    if (err == 0) {
      return result<void>();
    }
    if (err == EINPROGRESS || err == EALREADY) {
      return nullopt;
    }
    return result<void>(reloco::unexpected(reloco::from_errno(err)));
  }

private:
  int fd_{-1};
  sockaddr_storage addr_{};
  socklen_t len_{0};
  bool started_{false};
};

/** @brief Whether @p Op owns the descriptor it waits on (`static constexpr bool owns_fd = true`), and so closes it when
 * the operation ends. */
template <typename Op, typename = void> struct owns_fd : std::false_type {};
template <typename Op> struct owns_fd<Op, std::void_t<decltype(Op::owns_fd)>> : std::bool_constant<Op::owns_fd> {};

template <typename Reactor> constexpr void check_reactor() noexcept {
  static_assert(std::is_convertible_v<int, typename Reactor::platform_type::source_type>,
                "io: async_fd operations need a platform whose sources are file descriptors");
}

template <typename SockAddr> sockaddr_storage to_storage(const SockAddr &addr) noexcept {
  static_assert(std::is_trivially_copyable_v<SockAddr> && sizeof(SockAddr) <= sizeof(sockaddr_storage),
                "io: async_connect takes a sockaddr_in, sockaddr_in6, sockaddr_un or sockaddr_storage");
  sockaddr_storage s{};
  RELOCO_UNSAFE("SockAddr is trivially copyable and no larger than sockaddr_storage, as asserted above") {

    std::memcpy(&s, &addr, sizeof(SockAddr)); // sizeof(SockAddr) <= sizeof(s), asserted above
  }
  return s;
}

} // namespace detail::fd

/**
 * @brief Runs one kind of descriptor operation (@p Op) at a time, ending each with a call to its handler on the
 * reactor. Use the aliases (`read_some_operation<Reactor>`, ...) and the `async_*` functions.
 *
 * The outcome of one start is decided once, as in `fd_awaiter`: `state_` says whether someone is trying the
 * operation (`attempting`), nobody is (`idle`), or it is decided (`done`). A cancellation finding it `attempting`
 * leaves `cancel_requested_`, and the attempt completes with what it gave or, if it would block, with
 * `operation_canceled`.
 */
template <typename Reactor, typename Op> class RELOCO_POINTER fd_operation {
public:
  using value_type = typename Op::value_type;
  using handler_type = inplace_function<void(result<value_type>), RELOCO_IO_HANDLER_CAPACITY>;
  using cancel_signal = typename Reactor::cancel_signal;

  explicit fd_operation(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(std::addressof(r)), completion_(r) {
    init();
  }
  /** @brief The handler, and the operation's own steps, run on @p s. */
  fd_operation(const Reactor &r RELOCO_LIFETIMEBOUND, const typename Reactor::strand &s RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), completion_(r, s) {
    watch_.set_strand(s);
    slot_.set_strand(s);
    init();
  }
  fd_operation(const fd_operation &) = delete;
  fd_operation &operator=(const fd_operation &) = delete;
  fd_operation(fd_operation &&) = delete;
  fd_operation &operator=(fd_operation &&) = delete;
  ~fd_operation() = default;

  /** @brief Whether an operation was started and its handler has not run yet. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

  /** @brief Ends the operation with `operation_canceled`, unless it has completed or is completing. Any thread;
   * does nothing when no operation runs. */
  void cancel() noexcept { request_cancel(); }

  /** @brief Starts @p op; the `async_*` functions call this. @p handler gets the outcome on the reactor. */
  template <typename Handler>
  void start(Op op, Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             value_ptr<const cancel_signal> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<value_type>>,
                  "io: the handler must be callable noexcept with result<T>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    busy_.store(true, std::memory_order_release);
    handler_ = std::forward<Handler>(handler);
    if constexpr (detail::fd::owns_fd<Op>::value) {
      (void)watch_.cancel(); // before the previous operation closes the descriptor
    }
    op_.emplace(std::move(op));
    cancel_requested_.store(false, std::memory_order_relaxed);
    state_.store(attempting, std::memory_order_release); // the caller tries first
    RELOCO_UNSAFE("cancel is null or the signal the async_* caller passed by reference with capture_by_this, which "
                  "outlives the operation") {
      if (cancel && cancel->emitted()) {
        settle(reloco::unexpected(error::operation_canceled));
        return;
      }
    }
    if (auto r = op_->attempt(); r.has_value()) {
      settle(std::move(*r));
      return;
    }
    state_.store(idle, std::memory_order_release);
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null (checked above) and is the signal the async_* caller passed, which outlives "
                    "the operation; the slot disconnects when the operation settles or dies") {
        slot_.connect(*cancel);
      } // runs soon if emitted meanwhile
    }
    const int fd = op_->fd();
    const result<void> armed =
        watch_.attached() && armed_fd_ == fd ? watch_.rearm(Op::wanted, trigger::oneshot) : arm_fresh(fd);
    if (!armed) {
      if (decide()) {
        post_outcome(reloco::unexpected(armed.error()));
      }
      return;
    }
    // A cancellation decided while the watch was being armed may have cancelled it before the arm: again.
    if (state_.load(std::memory_order_acquire) == done) {
      (void)watch_.cancel();
    }
  }

  /** @brief Ends at once with @p e, through @p handler on the reactor, like any other outcome: for an operation
   * that cannot even start. */
  template <typename Handler>
  void fail(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>), error e) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<value_type>>,
                  "io: the handler must be callable noexcept with result<T>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    busy_.store(true, std::memory_order_release);
    handler_ = std::forward<Handler>(handler);
    settle(reloco::unexpected(e));
  }

private:
  enum : int { idle, attempting, done };

  void init() noexcept {
    // The handlers reach this operation through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this operation does not move once initialized, and its watch, completion and slot die with it, "
                  "so their handlers never run on a dead operation") {
      const io::detail::pinned_self<fd_operation> self(this);
      watch_.on_ready([self](io_events) noexcept { self->on_ready(); });
      completion_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->request_cancel(); });
    }
  }

  [[nodiscard]] result<void> arm_fresh(int fd) noexcept {
    if (watch_.attached()) {
      (void)watch_.cancel();
    }
    armed_fd_ = fd;
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which is lifetimebound to this operation") {
      return watch_.arm(*reactor_, fd, Op::wanted, trigger::oneshot);
    }
  }

  [[nodiscard]] bool decide() noexcept {
    int expected = idle;
    return state_.compare_exchange_strong(expected, done, std::memory_order_acq_rel);
  }

  /** @brief Decided by start(), which held `attempting`: post the outcome (the handler never runs inside start). */
  void settle(result<value_type> &&outcome) noexcept {
    state_.store(done, std::memory_order_release);
    post_outcome(std::move(outcome));
  }

  void post_outcome(result<value_type> &&outcome) noexcept {
    outcome_.emplace(std::move(outcome));
    (void)completion_.post();
  }

  /** @brief Hands the outcome to the handler, on the reactor. Nothing of *this is touched after the handler is
   * called: it may start the next operation, or destroy this one. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    RELOCO_ASSERT(outcome_.has_value(), "io: descriptor operation ended without an outcome");
    optional<result<value_type>> outcome = std::exchange(outcome_, nullopt);
    handler_type handler = std::exchange(handler_, handler_type{});
    if constexpr (detail::fd::owns_fd<Op>::value) { // close it now, not when the next operation starts
      (void)watch_.cancel();
      op_ = nullopt;
    }
    busy_.store(false, std::memory_order_release);
    if (handler) {
      handler(std::move(*outcome));
    }
  }

  void on_ready() noexcept {
    int expected = idle;
    if (!state_.compare_exchange_strong(expected, attempting, std::memory_order_acq_rel)) {
      return; // already decided
    }
    if (auto r = op_->attempt(); r.has_value()) {
      state_.store(done, std::memory_order_release);
      outcome_.emplace(std::move(*r));
      deliver(); // already on the reactor: no need to post
      return;
    }
    if (cancel_requested_.load(std::memory_order_acquire)) {
      state_.store(done, std::memory_order_release);
      outcome_.emplace(reloco::unexpected(error::operation_canceled));
      deliver();
      return;
    }
    if (auto again = watch_.rearm(Op::wanted, trigger::oneshot); !again) {
      state_.store(done, std::memory_order_release);
      outcome_.emplace(reloco::unexpected(again.error()));
      deliver();
      return;
    }
    state_.store(idle, std::memory_order_release);
    // A cancellation that came during the attempt found it `attempting` and left only the flag.
    if (cancel_requested_.load(std::memory_order_acquire) && decide()) {
      (void)watch_.cancel();
      post_outcome(reloco::unexpected(error::operation_canceled));
    }
  }

  void request_cancel() noexcept {
    cancel_requested_.store(true, std::memory_order_release);
    if (decide()) {
      (void)watch_.cancel();
      post_outcome(reloco::unexpected(error::operation_canceled));
    }
  }

  // Everything the callbacks touch comes before the reactor objects, so it outlives their destructors.
  value_ptr<const Reactor> reactor_;
  optional<Op> op_{};
  handler_type handler_{};
  optional<result<value_type>> outcome_{};
  std::atomic<int> state_{done};
  std::atomic<bool> cancel_requested_{false};
  std::atomic<bool> busy_{false};
  int armed_fd_{-1};
  typename Reactor::watch watch_{};
  typename Reactor::completion completion_;
  typename Reactor::cancel_slot slot_{};
};

/** @brief Runs `async_read_some`. */
template <typename Reactor> using read_some_operation = fd_operation<Reactor, detail::fd::read_some_op>;
/** @brief Runs `async_read`. */
template <typename Reactor> using read_operation = fd_operation<Reactor, detail::fd::read_all_op>;
/** @brief Runs `async_write_some`. */
template <typename Reactor> using write_some_operation = fd_operation<Reactor, detail::fd::write_some_op>;
/** @brief Runs `async_write`. */
template <typename Reactor> using write_operation = fd_operation<Reactor, detail::fd::write_all_op>;
/** @brief Runs `async_accept`. */
template <typename Reactor> using accept_operation = fd_operation<Reactor, detail::fd::accept_op>;
/** @brief Runs `async_connect`. */
template <typename Reactor> using connect_operation = fd_operation<Reactor, detail::fd::connect_op>;

// ---- the operations ---------------------------------------------------------------------------------------------
// The handler is `void(result<T>) noexcept`. Each takes an optional cancel_signal after the handler.

/** @brief Reads what is available, at most `buf.size()` bytes; the handler gets the count (0: end of file). */
template <typename Reactor, typename Handler>
void async_read_some(read_some_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                     span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::read_some_op(fd, buf), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_read_some(read_some_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                     span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                     const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::read_some_op(fd, buf), std::forward<Handler>(handler), std::addressof(cancel));
}

/** @brief Reads until @p buf is full or the end of file; the handler gets the count (short only at end of file). */
template <typename Reactor, typename Handler>
void async_read(read_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::read_all_op(fd, buf), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_read(read_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::read_all_op(fd, buf), std::forward<Handler>(handler), std::addressof(cancel));
}

/** @brief Writes as much of @p data as fits; the handler gets the count. */
template <typename Reactor, typename Handler>
void async_write_some(write_some_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                      span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::write_some_op(fd, data), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_write_some(write_some_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                      span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                      const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::write_some_op(fd, data), std::forward<Handler>(handler), std::addressof(cancel));
}

/** @brief Writes all of @p data; the handler gets `data.size()`. */
template <typename Reactor, typename Handler>
void async_write(write_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                 span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                 Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::write_all_op(fd, data), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_write(write_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                 span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                 Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                 const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::write_all_op(fd, data), std::forward<Handler>(handler), std::addressof(cancel));
}

/** @brief Accepts a connection on the listening socket @p fd; the handler gets the new descriptor (non-blocking,
 * close-on-exec), which it then owns. */
template <typename Reactor, typename Handler>
void async_accept(accept_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::accept_op(fd), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_accept(accept_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                  const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::accept_op(fd), std::forward<Handler>(handler), std::addressof(cancel));
}

/** @brief Connects the non-blocking socket @p fd to @p addr (a `sockaddr_in`, `sockaddr_in6`, ...; copied); the
 * handler runs when the connection is established, or with its error. */
template <typename Reactor, typename SockAddr, typename Handler>
void async_connect(connect_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op), const SockAddr &addr,
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::connect_op(fd, detail::fd::to_storage(addr), sizeof(SockAddr)), std::forward<Handler>(handler),
           nullptr);
}
template <typename Reactor, typename SockAddr, typename Handler>
void async_connect(connect_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op), const SockAddr &addr,
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                   const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::connect_op(fd, detail::fd::to_storage(addr), sizeof(SockAddr)), std::forward<Handler>(handler),
           std::addressof(cancel));
}

} // namespace reloco::io

namespace reloco {

template <typename Platform, typename Op>
struct RELOCO_UNSAFE("under a multi-threaded reactor the operation's steps run on whichever thread drives it, one at "
                     "a time: state_ decides which side touches the plain fields, the handler is Send (start and the "
                     "async_* functions require it), and reactor_ borrows the reactor, which is Sync and outlives it")
    is_send<io::fd_operation<io::basic_reactor<Platform, io::multi_threaded>, Op>> : std::true_type {};
template <typename Platform, typename Op>
struct RELOCO_UNSAFE("under a multi-threaded reactor the operation's steps run on whichever thread drives it, one at "
                     "a time: state_ decides which side touches the plain fields, the handler is Send (start and the "
                     "async_* functions require it), and reactor_ borrows the reactor, which is Sync and outlives it")
    is_sync<io::fd_operation<io::basic_reactor<Platform, io::multi_threaded>, Op>> : std::true_type {};

} // namespace reloco

#endif // RELOCO_IO_HAS_POSIX
