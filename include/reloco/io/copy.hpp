// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file copy.hpp
 * @brief Moving bytes from one stream to another, or both ways, as a proxy does (tokio's `copy` and
 * `copy_bidirectional`), and sending a file.
 *
 * @code
 * auto n = co_await io::copy(r, from, to, buffer);                    // to the end of `from`: result<std::uint64_t>
 * auto both = co_await io::copy_both(r, client, server, up, down);    // result<copy_totals>
 * auto sent = co_await io::send_file(r, peer, file, 0, size);         // the kernel reads the file itself
 * @endcode
 *
 * In C++17: `async_copy`, `async_copy_both` and `async_send_file`, each run by an operation object.
 *
 * The buffer is the caller's; its size is the most that is moved at a time. On Linux a `splice_pipe` can stand in for
 * it: the bytes then stay in the kernel, which pays off for large streams.
 *
 * Splicing, and `send_file` on systems other than Windows, cannot turn off `SIGPIPE`: ignore it in a program that uses
 * them, or a peer that closes its connection ends the program.
 *
 * Empty unless `RELOCO_IO_HAS_FD_OPS`.
 */

#include "fd_ops.hpp"

#if RELOCO_IO_HAS_FD_OPS

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../net/address.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "detail/post_operation.hpp"
#include "detail/stream_step.hpp"
#include "stream.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

#if RELOCO_IO_HAS_POSIX
#if defined(__linux__)
#include "../c_fd.hpp"
#include <fcntl.h>
#include <sys/sendfile.h>
#elif defined(__FreeBSD__) || defined(__APPLE__)
#include <sys/types.h>
#include <sys/uio.h>
#endif
#endif

/** @brief Whether `splice_pipe` exists. */
#if RELOCO_IO_HAS_POSIX && defined(__linux__) && RELOCO_HAS_POSIX_FD && defined(SPLICE_F_MOVE)
#define RELOCO_IO_HAS_SPLICE 1
#else
#define RELOCO_IO_HAS_SPLICE 0
#endif

namespace reloco::io {

// ---- what the bytes go through ----------------------------------------------------------------------------------

namespace detail {

/** @brief Copies through a buffer. */
class RELOCO_POINTER buffer_relay {
public:
  using read_op = fd::stream_op<fd::read_some_step>;
  using write_op = fd::stream_op<fd::write_all_step>;

  explicit buffer_relay(span<std::byte> buffer RELOCO_LIFETIMEBOUND) noexcept : buffer_(buffer) {}
  [[nodiscard]] result<void> ready() const noexcept {
    if (buffer_.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    return {};
  }
  [[nodiscard]] read_op read(fd_arg from) const noexcept { return read_op(from, fd::read_some_step(buffer_)); }
  [[nodiscard]] span<std::byte> buffer() const noexcept { return buffer_; }
  [[nodiscard]] write_op write(fd_arg to, std::size_t n) const noexcept {
    return write_op(to, fd::write_all_step(buffer_.first(n)));
  }

private:
  span<std::byte> buffer_;
};

} // namespace detail

#if RELOCO_IO_HAS_SPLICE

/** @brief A pipe inside the kernel that `copy` moves bytes through without reading them. For one copy at a time. */
class splice_pipe {
public:
  [[nodiscard]] static result<splice_pipe> create() noexcept {
    array<int, 2> ends{};
    RELOCO_UNSAFE("pipe2 fills ends with two new descriptors, each owned once here") {
      if (::pipe2(ends.data(), O_NONBLOCK | O_CLOEXEC) != 0) {
        return reloco::unexpected(detail::posix::last_error());
      }
      return splice_pipe(owned_c_fd::from_raw(ends[0]), owned_c_fd::from_raw(ends[1]));
    }
  }
  splice_pipe(splice_pipe &&) noexcept = default;
  splice_pipe &operator=(splice_pipe &&) noexcept = default;
  splice_pipe(const splice_pipe &) = delete;
  splice_pipe &operator=(const splice_pipe &) = delete;
  ~splice_pipe() = default;

  /** @brief Bytes left in it by a copy that failed or was cancelled. It cannot be used again then. */
  [[nodiscard]] std::size_t held() const noexcept { return held_; }

private:
  friend class pipe_relay;
  splice_pipe(owned_c_fd out, owned_c_fd in) noexcept : out_(std::move(out)), in_(std::move(in)) {}
  owned_c_fd out_;
  owned_c_fd in_;
  std::size_t held_{0};
};

/** @brief Copies through a `splice_pipe`; `copy` makes it. */
class RELOCO_POINTER pipe_relay {
  /** @brief Moves bytes until the pipe has some, or until it has none. */
  class RELOCO_POINTER splice_op {
  public:
    using value_type = std::size_t;

    [[nodiscard]] optional<result<std::size_t>> run(int from, int to) noexcept {
      for (;;) {
        ssize_t n = 0;
        RELOCO_UNSAFE("splice without offsets takes no pointers") {
          n = ::splice(from, nullptr, to, nullptr, left_, SPLICE_F_MOVE | SPLICE_F_NONBLOCK);
        }
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (n < 0) {
          return detail::fd::would_block(errno)
                     ? optional<result<std::size_t>>()
                     : optional<result<std::size_t>>(reloco::unexpected(detail::posix::last_error()));
        }
        return optional<result<std::size_t>>(detail::fd::to_count(n));
      }
    }

  protected:
    splice_op(splice_pipe &through RELOCO_LIFETIMEBOUND, int peer, std::size_t left) noexcept
        : through_(std::addressof(through)), peer_(peer), left_(left) {}
    ~splice_op() = default;
    splice_op(const splice_op &) = default;
    splice_op &operator=(const splice_op &) = default;

    value_ptr<splice_pipe> through_;
    int peer_;
    std::size_t left_;
  };

public:
  class RELOCO_POINTER read_op : public splice_op {
  public:
    static constexpr io_events wanted = io_events::readable();
    read_op(splice_pipe &through RELOCO_LIFETIMEBOUND, int from) noexcept
        : splice_op(through, from, std::size_t{1} << 20U) {} // as much as the pipe takes: it is empty
    [[nodiscard]] int fd() const noexcept { return peer_; }
    [[nodiscard]] optional<result<std::size_t>> attempt() noexcept {
      RELOCO_UNSAFE("through_ is the caller's pipe, borrowed for the copy") {
        auto n = run(peer_, through_->in_.borrow().as_raw());
        if (n.has_value() && *n) {
          through_->held_ += **n;
        }
        return n;
      }
    }
  };
  class RELOCO_POINTER write_op : public splice_op {
  public:
    static constexpr io_events wanted = io_events::writable();
    write_op(splice_pipe &through RELOCO_LIFETIMEBOUND, int to, std::size_t n) noexcept
        : splice_op(through, to, n), total_(n) {}
    [[nodiscard]] int fd() const noexcept { return peer_; }
    [[nodiscard]] optional<result<std::size_t>> attempt() noexcept {
      RELOCO_UNSAFE("through_ is the caller's pipe, borrowed for the copy") {
        while (left_ != 0) {
          auto n = run(through_->out_.borrow().as_raw(), peer_);
          if (!n.has_value() || !*n) {
            return n;
          }
          left_ -= **n;
          through_->held_ -= **n;
        }
      }
      return optional<result<std::size_t>>(total_);
    }

  private:
    std::size_t total_;
  };

  explicit pipe_relay(splice_pipe &through RELOCO_LIFETIMEBOUND) noexcept : through_(std::addressof(through)) {}
  [[nodiscard]] result<void> ready() const noexcept {
    RELOCO_UNSAFE("through_ is the caller's pipe, borrowed for the copy") {
      if (through_->held() != 0) {
        return reloco::unexpected(error::invalid_state);
      }
    }
    return {};
  }
  [[nodiscard]] read_op read(fd_arg from) const noexcept {
    RELOCO_UNSAFE("through_ is the caller's pipe, borrowed for the copy") { return read_op(*through_, from); }
  }
  [[nodiscard]] write_op write(fd_arg to, std::size_t n) const noexcept {
    RELOCO_UNSAFE("through_ is the caller's pipe, borrowed for the copy") { return write_op(*through_, to, n); }
  }

private:
  value_ptr<splice_pipe> through_;
};

#endif // RELOCO_IO_HAS_SPLICE

// ---- one way ----------------------------------------------------------------------------------------------------

namespace detail {

/** @brief One side of a copy: a descriptor, or a stream. */
template <typename Reactor, typename Relay, typename End> class RELOCO_POINTER copy_end {
public:
  using read_operation = typename End::read_operation;
  using write_operation = stream_write_operation<End>;

  copy_end(const End &s RELOCO_LIFETIMEBOUND) noexcept : stream_(std::addressof(s)) {}
  template <typename Handler>
  void read(read_operation &op, const Relay &through, Handler handler,
            const typename Reactor::cancel_signal &stop) const noexcept {
    RELOCO_UNSAFE("stream_ is the caller's stream, borrowed for the copy") {
      stream_->start_read(op, through.buffer(), handler, stop);
    }
  }
  template <typename Handler>
  void write(write_operation &op, const Relay &through, std::size_t n, Handler handler,
             const typename Reactor::cancel_signal &stop) const noexcept {
    RELOCO_UNSAFE("stream_ is the caller's stream, borrowed for the copy") {
      op.start({*stream_, fd::write_all_step(through.buffer().first(n))}, handler, std::addressof(stop));
    }
  }

private:
  value_ptr<const End> stream_;
};

template <typename Reactor, typename Relay> class RELOCO_POINTER copy_end<Reactor, Relay, fd_arg> {
public:
  using read_operation = fd_operation<Reactor, typename Relay::read_op>;
  using write_operation = fd_operation<Reactor, typename Relay::write_op>;

  copy_end(fd_arg fd RELOCO_LIFETIMEBOUND) noexcept : fd_(fd) {}
  template <typename Handler>
  void read(read_operation &op, const Relay &through, Handler handler,
            const typename Reactor::cancel_signal &stop) const noexcept {
    op.start(through.read(fd_), handler, std::addressof(stop));
  }
  template <typename Handler>
  void write(write_operation &op, const Relay &through, std::size_t n, Handler handler,
             const typename Reactor::cancel_signal &stop) const noexcept {
    op.start(through.write(fd_, n), handler, std::addressof(stop));
  }

private:
  fd_arg fd_;
};

/** @brief How a copy takes a @p Stream: as it is, or if it is not one (`stream.hpp`), by its descriptor. */
template <typename Stream>
using copy_side = std::conditional_t<is_async_reader_v<Stream> || is_async_writer_v<Stream>, Stream, fd_arg>;
/** @brief `copy_side`, as a parameter. */
template <typename Side> using side_param = std::conditional_t<std::is_same_v<Side, fd_arg>, fd_arg, const Side &>;
/** @brief Whether the overloads for streams are meant: one of the two is a stream. */
template <typename From, typename To>
inline constexpr bool any_stream = is_async_reader_v<From> || is_async_writer_v<To>;

/** @brief The operation that finishes a @p Stream. A socket needs none. */
struct no_finish {
  template <typename Reactor, typename Strand> no_finish(const Reactor &, const Strand &) noexcept {}
};
template <typename Reactor, typename Stream, typename = void> struct finish_of {
  using type = no_finish;
};
template <typename Reactor, typename Stream>
struct finish_of<Reactor, Stream, std::enable_if_t<is_async_writer_v<Stream>>> {
  using type = typename Stream::finish_operation;
};

} // namespace detail

/** @brief Copies one stream to another, one at a time. @p Relay is what the bytes go through. @p From and @p To are the
 * types of streams (`stream.hpp`), or `fd_arg` for descriptors. */
template <typename Reactor, typename Relay = detail::buffer_relay, typename From = fd_arg, typename To = fd_arg>
class copy_operation {
  using source = detail::copy_end<Reactor, Relay, From>;
  using target = detail::copy_end<Reactor, Relay, To>;

public:
  using value_type = std::uint64_t;
  using handler_type = inplace_function<void(result<value_type>), RELOCO_IO_HANDLER_CAPACITY>;
  using cancel_signal = typename Reactor::cancel_signal;

  explicit copy_operation(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : stop_(r), in_(r), out_(r), refused_(r) {
    init();
  }
  /** @brief The handler, and the operation's own steps, run on @p s. */
  copy_operation(const Reactor &r RELOCO_LIFETIMEBOUND, const typename Reactor::strand &s RELOCO_LIFETIMEBOUND) noexcept
      : stop_(r), in_(r, s), out_(r, s), refused_(r, s) {
    slot_.set_strand(s);
    init();
  }
  copy_operation(const copy_operation &) = delete;
  copy_operation &operator=(const copy_operation &) = delete;
  ~copy_operation() = default;

  /** @brief Copies @p from to @p to, until its end; `async_copy` calls this. */
  template <typename Handler>
  void start(detail::side_param<From> from RELOCO_LIFETIME_CAPTURE_BY_THIS,
             detail::side_param<To> to RELOCO_LIFETIME_CAPTURE_BY_THIS, Relay through RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             value_ptr<const cancel_signal> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<value_type>>,
                  "io: the handler must be callable noexcept with result<std::uint64_t>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    stop_.reset();
    handler_ = std::forward<Handler>(handler);
    from_.emplace(from);
    to_.emplace(to);
    relay_.emplace(std::move(through));
    copied_.store(0, std::memory_order_relaxed);
    busy_.store(true, std::memory_order_release);
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null (checked above) and is the signal the caller passed, which outlives the "
                    "operation; the slot disconnects when the operation ends or dies") {
        slot_.connect(*cancel);
      }
    }
    if (auto ok = relay_->ready(); !ok) {
      RELOCO_UNSAFE("as in read()") {
        const detail::pinned_self<copy_operation> self(this);
        refused_.start(ok, [self](result<void> r) noexcept { self->finish(r.error()); });
      }
      return;
    }
    read();
  }

  /** @brief Ends the copy with `operation_canceled`. Any thread. */
  void cancel() noexcept {
    if (busy()) {
      (void)stop_.emit();
    }
  }
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }
  /** @brief The bytes written so far, or by the last copy, also if it failed. */
  [[nodiscard]] std::uint64_t copied() const noexcept { return copied_.load(std::memory_order_relaxed); }

private:
  void init() noexcept {
    // The handler reaches this operation through a raw pointer, as its member holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE("this operation does not move, and slot_ dies with it, so its handler never runs on a dead one") {
      const detail::pinned_self<copy_operation> self(this);
      slot_.on_cancel([self]() noexcept { (void)self->stop_.emit(); });
    }
  }

  // Nothing of *this is touched after either of these has started its operation.

  void read() noexcept {
    RELOCO_UNSAFE("this operation does not move, and in_ and out_ drop their handlers when they die with it") {
      const detail::pinned_self<copy_operation> self(this);
      from_->read(in_, *relay_, [self](result<std::size_t> n) noexcept { self->have_read(n); }, stop_);
    }
  }
  void have_read(const result<std::size_t> &n) noexcept {
    if (!n || *n == 0) {
      finish(n ? optional<error>() : optional<error>(n.error()));
      return;
    }
    RELOCO_UNSAFE("as in read()") {
      const detail::pinned_self<copy_operation> self(this);
      to_->write(out_, *relay_, *n, [self](result<std::size_t> w) noexcept { self->have_written(w); }, stop_);
    }
  }
  void have_written(const result<std::size_t> &n) noexcept {
    if (!n) {
      finish(n.error());
      return;
    }
    copied_.fetch_add(*n, std::memory_order_relaxed);
    read();
  }

  /** @brief On the reactor already. The handler may destroy this. */
  void finish(optional<error> failure) noexcept {
    (void)slot_.disconnect();
    handler_type handler = std::exchange(handler_, handler_type{});
    const std::uint64_t n = copied();
    busy_.store(false, std::memory_order_release);
    handler(failure.has_value() ? result<value_type>(reloco::unexpected(*failure)) : result<value_type>(n));
  }

  optional<source> from_{};
  optional<target> to_{};
  optional<Relay> relay_{};
  handler_type handler_{};
  std::atomic<std::uint64_t> copied_{0};
  std::atomic<bool> busy_{false};
  cancel_signal stop_; // what cancels in_ and out_: cancel(), or the caller's signal through slot_
  typename source::read_operation in_;
  typename target::write_operation out_;
  detail::post_operation<Reactor> refused_;
  typename Reactor::cancel_slot slot_{};
};

/** @brief Copies @p from to @p to through @p buffer until the end of @p from; the handler gets the number of bytes. It
 * closes and shuts down nothing. */
template <typename Reactor, typename Handler>
void async_copy(copy_operation<Reactor> &op, fd_arg from RELOCO_LIFETIME_CAPTURE_BY(op),
                fd_arg to RELOCO_LIFETIME_CAPTURE_BY(op), span<std::byte> buffer RELOCO_LIFETIME_CAPTURE_BY(op),
                Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  op.start(from, to, detail::buffer_relay(buffer), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_copy(copy_operation<Reactor> &op, fd_arg from RELOCO_LIFETIME_CAPTURE_BY(op),
                fd_arg to RELOCO_LIFETIME_CAPTURE_BY(op), span<std::byte> buffer RELOCO_LIFETIME_CAPTURE_BY(op),
                Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  op.start(from, to, detail::buffer_relay(buffer), std::forward<Handler>(handler), std::addressof(cancel));
}
#if RELOCO_IO_HAS_SPLICE
/** @brief `async_copy` through @p pipe, inside the kernel. One of the two must be a socket or a pipe that supports it;
 * `invalid_argument` if they do not. */
template <typename Reactor, typename Handler>
void async_copy(copy_operation<Reactor, pipe_relay> &op, fd_arg from RELOCO_LIFETIME_CAPTURE_BY(op),
                fd_arg to RELOCO_LIFETIME_CAPTURE_BY(op), splice_pipe &pipe RELOCO_LIFETIME_CAPTURE_BY(op),
                Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  op.start(from, to, pipe_relay(pipe), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_copy(copy_operation<Reactor, pipe_relay> &op, fd_arg from RELOCO_LIFETIME_CAPTURE_BY(op),
                fd_arg to RELOCO_LIFETIME_CAPTURE_BY(op), splice_pipe &pipe RELOCO_LIFETIME_CAPTURE_BY(op),
                Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  op.start(from, to, pipe_relay(pipe), std::forward<Handler>(handler), std::addressof(cancel));
}
#endif

// ---- both ways --------------------------------------------------------------------------------------------------

/** @brief `async_copy` from or to a stream (`stream.hpp`); the other side may be a descriptor. */
template <typename Reactor, typename From, typename To, typename Handler,
          std::enable_if_t<detail::any_stream<From, To>, int> = 0>
void async_copy(
    copy_operation<Reactor, detail::buffer_relay, detail::copy_side<From>, detail::copy_side<To>> &op,
    const From &from RELOCO_LIFETIME_CAPTURE_BY(op), const To &to RELOCO_LIFETIME_CAPTURE_BY(op),
    span<std::byte> buffer RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start(from, to, detail::buffer_relay(buffer), std::forward<Handler>(handler), cancel.as_ptr());
}
/** @brief Runs `async_copy` between @p From and @p To, of which at least one is a stream. */
template <typename Reactor, typename From, typename To>
using stream_copy_operation =
    copy_operation<Reactor, detail::buffer_relay, detail::copy_side<From>, detail::copy_side<To>>;

/** @brief What `copy_both` moved in each direction. */
struct copy_totals {
  std::uint64_t a_to_b;
  std::uint64_t b_to_a;
};

/**
 * @brief Copies two connected sockets, or streams (`stream.hpp`), to each other. When one side has finished writing,
 * the other is told so (`shutdown`, or the stream's `start_finish`), and the opposite direction goes on. Ends when both
 * directions have, or at the first error.
 */
template <typename Reactor, typename StreamA, typename StreamB = StreamA, typename Relay = detail::buffer_relay>
class copy_both_operation {
public:
  using value_type = copy_totals;
  using handler_type = inplace_function<void(result<value_type>), RELOCO_IO_HANDLER_CAPACITY>;
  using cancel_signal = typename Reactor::cancel_signal;

  explicit copy_both_operation(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept
      : stop_(r), strand_(r), up_(r, strand_), down_(r, strand_), end_a_(r, strand_), end_b_(r, strand_), done_(r) {
    // The handlers reach this operation through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this operation does not move, and done_ and slot_ die with it, so their handlers never run on a dead "
        "one") {
      const detail::pinned_self<copy_both_operation> self(this);
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { (void)self->stop_.emit(); });
    }
  }
  copy_both_operation(const copy_both_operation &) = delete;
  copy_both_operation &operator=(const copy_both_operation &) = delete;
  ~copy_both_operation() = default;

  /** @brief `async_copy_both` calls this. */
  template <typename Handler>
  void start(const StreamA &a RELOCO_LIFETIME_CAPTURE_BY_THIS, const StreamB &b RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Relay up RELOCO_LIFETIME_CAPTURE_BY_THIS, Relay down RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             value_ptr<const cancel_signal> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<value_type>>,
                  "io: the handler must be callable noexcept with result<copy_totals>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    stop_.reset();
    handler_ = std::forward<Handler>(handler);
    a_ = std::addressof(a);
    b_ = std::addressof(b);
    failure_ = nullopt;
    running_.store(2, std::memory_order_relaxed);
    busy_.store(true, std::memory_order_release);
    RELOCO_UNSAFE(
        "this operation does not move, and up_ and down_ drop their handlers when they die with it; cancel is "
        "null or the signal the caller passed, which outlives the operation") {
      if (cancel) {
        slot_.connect(*cancel);
      }
      const detail::pinned_self<copy_both_operation> self(this);
      up_.start(
          a, b, std::move(up), [self](result<std::uint64_t> n) noexcept { self->ended(n, *self->b_, self->end_b_); },
          std::addressof(stop_));
      down_.start(
          b, a, std::move(down), [self](result<std::uint64_t> n) noexcept { self->ended(n, *self->a_, self->end_a_); },
          std::addressof(stop_));
    }
  }

  /** @brief Ends it with `operation_canceled`. Any thread. */
  void cancel() noexcept {
    if (busy()) {
      (void)stop_.emit();
    }
  }
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }
  /** @brief The bytes moved so far, or by the last run, also if it failed. */
  [[nodiscard]] copy_totals copied() const noexcept { return {up_.copied(), down_.copied()}; }

private:
  /** @brief On the strand. */
  template <typename To, typename Finish>
  void ended(const result<std::uint64_t> &n, const To &to, Finish &finish) noexcept {
    // Finishing fails if `to` is gone: the other direction will tell.
    if (!n) {
      if (!failure_.has_value()) {
        failure_ = n.error();
      }
      (void)stop_.emit();
    } else if constexpr (is_async_writer_v<To>) {
      RELOCO_UNSAFE("this operation does not move, and finish drops its handler when it dies with it") {
        const detail::pinned_self<copy_both_operation> self(this);
        to.start_finish(finish, [self](result<void>) noexcept { self->one_done(); }, stop_);
      }
      return;
    } else {
      (void)to.shutdown(reloco::net::shutdown_mode::write);
    }
    one_done();
  }
  void one_done() noexcept {
    if (running_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      (void)done_.post(); // nothing of *this after this line
    }
  }

  /** @brief Not on the strand, so that the handler may destroy this. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    handler_type handler = std::exchange(handler_, handler_type{});
    const optional<error> failure = failure_;
    const copy_totals totals = copied();
    busy_.store(false, std::memory_order_release);
    handler(failure.has_value() ? result<value_type>(reloco::unexpected(*failure)) : result<value_type>(totals));
  }

  value_ptr<const StreamA> a_{};
  value_ptr<const StreamB> b_{};
  handler_type handler_{};
  optional<error> failure_{};
  std::atomic<int> running_{0};
  std::atomic<bool> busy_{false};
  cancel_signal stop_;
  typename Reactor::strand strand_; // destroyed after everything that runs on it
  copy_operation<Reactor, Relay, detail::copy_side<StreamA>, detail::copy_side<StreamB>> up_;
  copy_operation<Reactor, Relay, detail::copy_side<StreamB>, detail::copy_side<StreamA>> down_;
  typename detail::finish_of<Reactor, StreamA>::type end_a_;
  typename detail::finish_of<Reactor, StreamB>::type end_b_;
  typename Reactor::completion done_;
  typename Reactor::cancel_slot slot_{};
};

/** @brief Copies @p a and @p b to each other through a buffer for each direction; the handler gets `copy_totals`. */
template <typename Reactor, typename StreamA, typename StreamB, typename Handler>
void async_copy_both(copy_both_operation<Reactor, StreamA, StreamB> &op,
                     const StreamA &a RELOCO_LIFETIME_CAPTURE_BY(op), const StreamB &b RELOCO_LIFETIME_CAPTURE_BY(op),
                     span<std::byte> a_to_b RELOCO_LIFETIME_CAPTURE_BY(op),
                     span<std::byte> b_to_a RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  op.start(a, b, detail::buffer_relay(a_to_b), detail::buffer_relay(b_to_a), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename StreamA, typename StreamB, typename Handler>
void async_copy_both(copy_both_operation<Reactor, StreamA, StreamB> &op,
                     const StreamA &a RELOCO_LIFETIME_CAPTURE_BY(op), const StreamB &b RELOCO_LIFETIME_CAPTURE_BY(op),
                     span<std::byte> a_to_b RELOCO_LIFETIME_CAPTURE_BY(op),
                     span<std::byte> b_to_a RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                     const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  op.start(a, b, detail::buffer_relay(a_to_b), detail::buffer_relay(b_to_a), std::forward<Handler>(handler),
           std::addressof(cancel));
}

// ---- files ------------------------------------------------------------------------------------------------------

#if RELOCO_IO_HAS_POSIX
/** @brief What `send_file` takes: a descriptor or anything that has one, such as an `owned_c_fd`. */
using file_arg = fd_arg;
#else
/** @brief What `send_file` takes: the handle of a file. */
using file_arg = HANDLE;
#endif

namespace detail::fd {

class RELOCO_POINTER send_file_op {
public:
  using value_type = std::uint64_t;

  send_file_op(fd_arg to RELOCO_LIFETIMEBOUND, file_arg file RELOCO_LIFETIMEBOUND, std::uint64_t offset,
               std::uint64_t length) noexcept
      : to_(to), file_(file), offset_(offset), left_(length) {}

#if RELOCO_IO_HAS_POSIX
  static constexpr io_events wanted = io_events::writable();
  [[nodiscard]] int fd() const noexcept { return to_; }

  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    while (left_ != 0) {
      const ssize_t n = send(static_cast<std::size_t>(std::min(left_, most)));
      if (n > 0) {
        const auto count = static_cast<std::uint64_t>(n);
        offset_ += count;
        left_ -= count;
        sent_ += count;
      } else if (n == 0) {
        break; // the file ends here
      } else if (would_block(errno)) {
        return nullopt;
      } else if (errno != EINTR) {
        return optional<result<value_type>>(reloco::unexpected(io::detail::posix::last_error()));
      }
    }
    return optional<result<value_type>>(sent_);
  }

private:
  static constexpr std::uint64_t most = 0x7FFFF000U;

  /** @brief Sends up to @p count bytes from offset_: how many, 0 at the end of the file, -1 with errno. */
  [[nodiscard]] ssize_t send(std::size_t count) noexcept {
#if defined(__linux__)
    RELOCO_UNSAFE("at is a live local that sendfile reads and advances") {
      off_t at = static_cast<off_t>(offset_);
      return ::sendfile(to_, file_, &at, count);
    }
#elif defined(__FreeBSD__)
    RELOCO_UNSAFE("n is a live local that sendfile writes; there are no headers") {
      off_t n = 0;
      const int r = ::sendfile(file_, to_, static_cast<off_t>(offset_), count, nullptr, &n, 0);
      return r == 0 || n > 0 ? static_cast<ssize_t>(n) : -1; // it may have sent some before it failed
    }
#elif defined(__APPLE__)
    RELOCO_UNSAFE("n is a live local that sendfile reads and writes; there are no headers") {
      off_t n = static_cast<off_t>(count);
      const int r = ::sendfile(file_, to_, static_cast<off_t>(offset_), &n, nullptr, 0);
      return r == 0 || n > 0 ? static_cast<ssize_t>(n) : -1;
    }
#else
    // What was read and not taken is read again: the file has it, and the operation stays small.
    ssize_t n = 0;
    RELOCO_UNSAFE("pread writes at most as many bytes into buffer_ as it holds") {
      n = ::pread(file_, buffer_.data(), std::min(count, buffer_.size()), static_cast<off_t>(offset_));
    }
    return n <= 0 ? n : writer(to_).write(span<const std::byte>(buffer_).first(static_cast<std::size_t>(n)));
#endif
  }
#if !defined(__linux__) && !defined(__FreeBSD__) && !defined(__APPLE__)
  array<std::byte, 4096> buffer_{};
#endif
#else
  [[nodiscard]] optional<result<value_type>> advance(const optional<result<std::size_t>> &last) noexcept {
    if (last.has_value()) {
      if (!*last) {
        return optional<result<value_type>>(reloco::unexpected(last->error()));
      }
      offset_ += **last;
      left_ -= std::min<std::uint64_t>(left_, **last);
      sent_ += **last;
    } else {
      RELOCO_UNSAFE("size is a live local the call fills") {
        LARGE_INTEGER size{};
        if (::GetFileSizeEx(file_, &size) == FALSE) {
          return optional<result<value_type>>(reloco::unexpected(reloco::windows::from_code(::GetLastError())));
        }
        const auto end = static_cast<std::uint64_t>(size.QuadPart);
        left_ = std::min(left_, end - std::min(end, offset_)); // TransmitFile fails beyond the end
      }
    }
    if (left_ == 0 || (last.has_value() && **last == 0)) {
      return optional<result<value_type>>(sent_);
    }
    return nullopt;
  }
  [[nodiscard]] iocp_request next() noexcept {
    return iocp_request::transmit(to_, file_, offset_, static_cast<std::size_t>(std::min(left_, most)));
  }

private:
  static constexpr std::uint64_t most = 0x7FFFF000U;
#endif
  fd_arg to_;
  file_arg file_;
  std::uint64_t offset_;
  std::uint64_t left_;
  std::uint64_t sent_{0};
};

} // namespace detail::fd

/** @brief Runs `async_send_file`. */
template <typename Reactor> using send_file_operation = fd_operation<Reactor, detail::fd::send_file_op>;

/**
 * @brief Sends @p length bytes of @p file, from @p offset on, to the socket @p to; the handler gets how many: fewer if
 * the file ends before. The kernel reads the file itself, which can block the reactor's thread if it is not in memory.
 * The file's own position is neither used nor changed on Unix. Windows moves that of a file opened without
 * `FILE_FLAG_OVERLAPPED`: nothing else may use such a handle until the operation ends.
 */
template <typename Reactor, typename Handler>
void async_send_file(send_file_operation<Reactor> &op, fd_arg to RELOCO_LIFETIME_CAPTURE_BY(op),
                     file_arg file RELOCO_LIFETIME_CAPTURE_BY(op), std::uint64_t offset, std::uint64_t length,
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::send_file_op(to, file, offset, length), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_send_file(send_file_operation<Reactor> &op, fd_arg to RELOCO_LIFETIME_CAPTURE_BY(op),
                     file_arg file RELOCO_LIFETIME_CAPTURE_BY(op), std::uint64_t offset, std::uint64_t length,
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                     const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::send_file_op(to, file, offset, length), std::forward<Handler>(handler), std::addressof(cancel));
}

} // namespace reloco::io

namespace reloco {
template <typename Platform, typename Relay, typename From, typename To>
struct RELOCO_UNSAFE(
    "under a multi-threaded reactor its steps run one after another, each begun by the one before; the "
    "handler is Send (start requires it), and what it borrows is used by one step at a time")
    is_send<io::copy_operation<io::basic_reactor<Platform, io::multi_threaded>, Relay, From, To>> : std::true_type {};
template <typename Platform, typename Relay, typename From, typename To>
struct RELOCO_UNSAFE("shared access only reads busy() and copied(), which are atomics")
    is_sync<io::copy_operation<io::basic_reactor<Platform, io::multi_threaded>, Relay, From, To>> : std::true_type {};
template <typename Platform, typename StreamA, typename StreamB, typename Relay>
struct RELOCO_UNSAFE("under a multi-threaded reactor its steps run on its strand, which running_ and done_ order with "
                     "its owner; the handler is Send (start requires it), and the sockets are Sync and outlive it")
    is_send<io::copy_both_operation<io::basic_reactor<Platform, io::multi_threaded>, StreamA, StreamB, Relay>>
    : std::true_type {};
template <typename Platform, typename StreamA, typename StreamB, typename Relay>
struct RELOCO_UNSAFE("shared access only reads busy() and copied(), which are atomics")
    is_sync<io::copy_both_operation<io::basic_reactor<Platform, io::multi_threaded>, StreamA, StreamB, Relay>>
    : std::true_type {};
} // namespace reloco

#include "async_fd.hpp"
#include "detail/operation_awaiter.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

namespace detail {
template <typename Relay> struct RELOCO_POINTER start_copy {
  fd_arg from;
  fd_arg to;
  Relay through;
  template <typename Operation, typename Handler, typename Cancel>
  void operator()(Operation &op, Handler handler, Cancel cancel) const noexcept {
    op.start(from, to, through, handler, cancel);
  }
};
template <typename StreamA, typename StreamB, typename Relay> struct RELOCO_POINTER start_copy_both {
  value_ptr<const StreamA> a;
  value_ptr<const StreamB> b;
  Relay up;
  Relay down;
  template <typename Operation, typename Handler, typename Cancel>
  void operator()(Operation &op, Handler handler, Cancel cancel) const noexcept {
    RELOCO_UNSAFE("the sockets copy_both() took by lifetimebound reference, which outlive the awaiter") {
      op.start(*a, *b, up, down, handler, cancel);
    }
  }
};
template <typename From, typename To> struct RELOCO_POINTER start_stream_copy {
  value_ptr<const From> from;
  value_ptr<const To> to;
  buffer_relay through;
  template <typename Operation, typename Handler, typename Cancel>
  void operator()(Operation &op, Handler handler, Cancel cancel) const noexcept {
    RELOCO_UNSAFE("what copy() took by lifetimebound reference, which outlives the awaiter") {
      op.start(*from, *to, through, handler, cancel);
    }
  }
};
template <typename Reactor, typename Relay>
using copy_awaiter = operation_awaiter<Reactor, copy_operation<Reactor, Relay>, start_copy<Relay>>;
template <typename Reactor, typename StreamA, typename StreamB>
using copy_both_awaiter = operation_awaiter<Reactor, copy_both_operation<Reactor, StreamA, StreamB>,
                                            start_copy_both<StreamA, StreamB, buffer_relay>>;
} // namespace detail

/** @brief `co_await`: copies @p from to @p to through @p buffer until the end of @p from. Yields the number of bytes.
 */
template <typename Reactor>
detail::copy_awaiter<Reactor, detail::buffer_relay>
copy(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg from RELOCO_LIFETIMEBOUND, fd_arg to RELOCO_LIFETIMEBOUND,
     span<std::byte> buffer RELOCO_LIFETIMEBOUND) noexcept {
  return {r, {from, to, detail::buffer_relay(buffer)}, nullptr};
}
template <typename Reactor>
detail::copy_awaiter<Reactor, detail::buffer_relay>
copy(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg from RELOCO_LIFETIMEBOUND, fd_arg to RELOCO_LIFETIMEBOUND,
     span<std::byte> buffer RELOCO_LIFETIMEBOUND,
     const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return {r, {from, to, detail::buffer_relay(buffer)}, std::addressof(cancel)};
}
/** @brief `copy` from or to a stream (`stream.hpp`); the other side may be a descriptor. */
template <typename Reactor, typename From, typename To, std::enable_if_t<detail::any_stream<From, To>, int> = 0>
detail::operation_awaiter<Reactor, stream_copy_operation<Reactor, From, To>, detail::start_stream_copy<From, To>>
copy(const Reactor &r RELOCO_LIFETIMEBOUND, const From &from RELOCO_LIFETIMEBOUND, const To &to RELOCO_LIFETIMEBOUND,
     span<std::byte> buffer RELOCO_LIFETIMEBOUND,
     optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {std::addressof(from), std::addressof(to), detail::buffer_relay(buffer)}, cancel.as_ptr()};
}
#if RELOCO_IO_HAS_SPLICE
/** @brief `copy` through @p pipe, inside the kernel. */
template <typename Reactor>
detail::copy_awaiter<Reactor, pipe_relay> copy(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg from RELOCO_LIFETIMEBOUND,
                                               fd_arg to RELOCO_LIFETIMEBOUND,
                                               splice_pipe &pipe RELOCO_LIFETIMEBOUND) noexcept {
  return {r, {from, to, pipe_relay(pipe)}, nullptr};
}
template <typename Reactor>
detail::copy_awaiter<Reactor, pipe_relay>
copy(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg from RELOCO_LIFETIMEBOUND, fd_arg to RELOCO_LIFETIMEBOUND,
     splice_pipe &pipe RELOCO_LIFETIMEBOUND,
     const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return {r, {from, to, pipe_relay(pipe)}, std::addressof(cancel)};
}
#endif

/** @brief `co_await`: copies @p a and @p b to each other (see `copy_both_operation`). Yields `copy_totals`. */
template <typename Reactor, typename StreamA, typename StreamB>
detail::copy_both_awaiter<Reactor, StreamA, StreamB>
copy_both(const Reactor &r RELOCO_LIFETIMEBOUND, const StreamA &a RELOCO_LIFETIMEBOUND,
          const StreamB &b RELOCO_LIFETIMEBOUND, span<std::byte> a_to_b RELOCO_LIFETIMEBOUND,
          span<std::byte> b_to_a RELOCO_LIFETIMEBOUND) noexcept {
  return {
      r, {std::addressof(a), std::addressof(b), detail::buffer_relay(a_to_b), detail::buffer_relay(b_to_a)}, nullptr};
}
template <typename Reactor, typename StreamA, typename StreamB>
detail::copy_both_awaiter<Reactor, StreamA, StreamB>
copy_both(const Reactor &r RELOCO_LIFETIMEBOUND, const StreamA &a RELOCO_LIFETIMEBOUND,
          const StreamB &b RELOCO_LIFETIMEBOUND, span<std::byte> a_to_b RELOCO_LIFETIMEBOUND,
          span<std::byte> b_to_a RELOCO_LIFETIMEBOUND,
          const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return {r,
          {std::addressof(a), std::addressof(b), detail::buffer_relay(a_to_b), detail::buffer_relay(b_to_a)},
          std::addressof(cancel)};
}

/** @brief `co_await`: sends part of a file (see `async_send_file`). Yields the number of bytes. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::send_file_op>
send_file(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg to RELOCO_LIFETIMEBOUND, file_arg file RELOCO_LIFETIMEBOUND,
          std::uint64_t offset, std::uint64_t length) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::send_file_op(to, file, offset, length), nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::send_file_op>
send_file(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg to RELOCO_LIFETIMEBOUND, file_arg file RELOCO_LIFETIMEBOUND,
          std::uint64_t offset, std::uint64_t length,
          const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::send_file_op(to, file, offset, length), std::addressof(cancel)};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_FD_OPS
