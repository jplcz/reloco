// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file uring_platform.hpp
 * @brief `reloco::io::uring_platform`: a reactor platform on Linux `io_uring` (kernel 5.13 or later). A source is a
 * file descriptor, watched for readiness as on every other platform, or a `uring_request`: a whole operation (read,
 * write, send, receive, accept, fsync) that the kernel carries out and reports when it is done.
 *
 * Requests are what the ring adds: they work on regular files, which readiness cannot express, and need no second
 * system call once the descriptor is ready. Start them with `io_op` or, in a coroutine, `submit` (`op.hpp`).
 *
 * All three triggers work. `oneshot` and `level` are one-shot polls (`level` polls again after each callback), `edge`
 * is a multishot poll, which may report an edge twice. Watches may share a descriptor. What `arm` asks for is handed
 * to the kernel with the reactor's next wait, many at a time, so a descriptor that cannot be polled is reported to
 * the callback (`error`) rather than by `arm`.
 *
 * ## Buffers
 *
 * The kernel uses a request's buffer until the request finishes. Cancelling or destroying the watch, `io_op` or
 * awaiter of a request still in the kernel cancels it there and waits until the kernel has let go of it, so the
 * buffer only has to outlive that object. Sockets and pipes let go at once; a disk read already started finishes
 * first, which blocks the caller for that long.
 *
 * `open` fails with the kernel's error where `io_uring` is missing or disabled (containers often forbid it), and with
 * `unsupported_operation` on a kernel that is too old; fall back to `epoll_platform`, or choose it to begin with.
 * `io::reactor` stays on epoll unless `RELOCO_IO_BACKEND_URING` is defined.
 *
 * With `multi_threaded`, arming and cancelling get the waiting thread out of the kernel first, as with poll: one ring
 * per thread, each with a single-threaded reactor, scales better.
 *
 * `basic_uring_platform<Entries>` has a submission queue of `Entries` (a power of two); a full queue is submitted
 * early.
 */

#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "posix.hpp"
#include "reactor.hpp"

#if RELOCO_IO_HAS_POSIX && defined(__linux__) && RELOCO_HAS_INCLUDE("linux/io_uring.h")
#include <linux/io_uring.h>
#include <sys/syscall.h>
#endif

// The macros, not the kernel version: the headers may be older than the kernel.
#if defined(IORING_POLL_ADD_MULTI) && defined(IORING_ENTER_EXT_ARG) && defined(__NR_io_uring_setup)
#define RELOCO_IO_HAS_URING 1

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#ifndef RELOCO_IO_URING_ENTRIES
/** @brief Submission queue entries of an `io_uring` reactor. */
#define RELOCO_IO_URING_ENTRIES 128
#endif

namespace reloco::io {

template <unsigned Entries> struct basic_uring_platform;

/**
 * @brief One operation for the kernel to carry out, and its outcome. Make one with the named functions, then hand it
 * to `io_op` or `submit`; it is used once. Buffers are borrowed until it finishes or its owner is destroyed.
 */
class RELOCO_POINTER uring_request {
public:
  /** @brief Reads up to `buf.size()` bytes at @p offset, or at the descriptor's own position (sockets, pipes). */
  [[nodiscard]] static uring_request read(int fd, span<std::byte> buf RELOCO_LIFETIMEBOUND,
                                          optional<std::uint64_t> offset = nullopt) noexcept {
    return uring_request(IORING_OP_READ, fd, buf.data(), clamp(buf.size()), position(offset), 0);
  }
  /** @brief Writes up to `buf.size()` bytes at @p offset, or at the descriptor's own position. */
  [[nodiscard]] static uring_request write(int fd, span<const std::byte> buf RELOCO_LIFETIMEBOUND,
                                           optional<std::uint64_t> offset = nullopt) noexcept {
    return uring_request(IORING_OP_WRITE, fd, buf.data(), clamp(buf.size()), position(offset), 0);
  }
  /** @brief Receives up to `buf.size()` bytes from a socket; @p flags as for `recv(2)`. */
  [[nodiscard]] static uring_request recv(int fd, span<std::byte> buf RELOCO_LIFETIMEBOUND, int flags = 0) noexcept {
    return uring_request(IORING_OP_RECV, fd, buf.data(), clamp(buf.size()), 0, static_cast<std::uint32_t>(flags));
  }
  /** @brief Sends up to `buf.size()` bytes on a socket. `MSG_NOSIGNAL` is always added: a closed peer gives
   * `broken_pipe`, never `SIGPIPE`. */
  [[nodiscard]] RELOCO_API static uring_request send(int fd, span<const std::byte> buf RELOCO_LIFETIMEBOUND,
                                                     int flags = 0) noexcept;
  /** @brief Accepts a connection. The outcome is its descriptor: non-blocking, close-on-exec, and the caller's to
   * close. One that nobody takes is closed with the request. */
  [[nodiscard]] RELOCO_API static uring_request accept(int fd) noexcept;
  /** @brief Writes the file's data and metadata to the disk (`fsync`). */
  [[nodiscard]] static uring_request sync_all(int fd) noexcept {
    return uring_request(IORING_OP_FSYNC, fd, nullptr, 0, 0, 0);
  }
  /** @brief Writes the file's data to the disk (`fdatasync`). */
  [[nodiscard]] static uring_request sync_data(int fd) noexcept {
    return uring_request(IORING_OP_FSYNC, fd, nullptr, 0, 0, IORING_FSYNC_DATASYNC);
  }

  uring_request(const uring_request &) = delete;
  uring_request &operator=(const uring_request &) = delete;
  uring_request &operator=(uring_request &&) = delete;
  /** @brief Only before it is started: the kernel keeps its address. */
  uring_request(uring_request &&other) noexcept
      : data_(other.data_), offset_(other.offset_), fd_(other.fd_), length_(other.length_), flags_(other.flags_),
        result_(other.result_), op_(other.op_), stage_(other.stage_) {
    RELOCO_ASSERT(stage_ != stage::started, "io: uring_request moved while the kernel uses it");
    other.stage_ = stage::taken;
  }
  RELOCO_API ~uring_request();

  /**
   * @brief The outcome, once finished: the bytes moved, or the accepted descriptor. Taken once.
   * `operation_canceled` if it was cancelled first, `invalid_state` if it has not finished or was taken before.
   */
  [[nodiscard]] RELOCO_API result<std::size_t> take_outcome() noexcept;

private:
  template <unsigned> friend struct basic_uring_platform;
  enum class stage : std::uint8_t { fresh, started, finished, taken };

  uring_request(std::uint8_t op, int fd, const std::byte *data RELOCO_LIFETIMEBOUND, std::uint32_t length,
                std::uint64_t offset, std::uint32_t flags) noexcept
      : data_(data), offset_(offset), fd_(fd), length_(length), flags_(flags), op_(op) {}

  // The kernel moves at most this much in one call; more would not fit the 32-bit length.
  [[nodiscard]] static constexpr std::uint32_t clamp(std::size_t n) noexcept {
    return n > 0x7FFFF000U ? 0x7FFFF000U : static_cast<std::uint32_t>(n);
  }
  [[nodiscard]] static constexpr std::uint64_t position(const optional<std::uint64_t> &offset) noexcept {
    return offset.has_value() ? *offset : ~std::uint64_t{0};
  }

  void finish(std::int32_t r) noexcept {
    result_ = r;
    stage_ = stage::finished;
  }
  RELOCO_API void prepare(io_uring_sqe &sqe) noexcept;

  value_ptr<const std::byte> data_; // the kernel writes through it for a read, whose span is mutable
  std::uint64_t offset_;
  int fd_;
  std::uint32_t length_;
  std::uint32_t flags_;
  std::int32_t result_{0};
  std::uint8_t op_;
  stage stage_{stage::fresh};
};

/** @brief What a watch on `uring_platform` watches: a descriptor's readiness, or a request. */
class RELOCO_POINTER uring_source {
public:
  // Implicit, so that code written for descriptors (`w.arm(r, fd, ...)`) works on this platform unchanged.
  uring_source(int fd) noexcept : fd_(fd) {} // NOLINT(google-explicit-constructor)
  /** @brief Must be armed `oneshot`; the watch reports `readable` once the request finished, however it ended. */
  explicit uring_source(uring_request &request RELOCO_LIFETIMEBOUND) noexcept : request_(request) {}

  [[nodiscard]] int fd() const noexcept { return fd_; }
  [[nodiscard]] optional<uring_request &> request() const noexcept { return request_; }

private:
  int fd_{-1};
  optional<uring_request &> request_{};
};

namespace detail {

/** @brief What the ring says of a finished operation (`io_uring_cqe` without its optional tail). */
struct uring_completion {
  std::uint64_t user_data;
  std::int32_t res;
  std::uint32_t flags;
};

/**
 * @brief The rings shared with the kernel. `push`, `unsubmitted` and `submit` belong to whoever may submit (the
 * platform's lock), `pop` to the one thread that collects.
 */
class uring_ring {
public:
  uring_ring() noexcept = default;
  uring_ring(const uring_ring &) = delete;
  uring_ring &operator=(const uring_ring &) = delete;
  ~uring_ring() { close(); }

  RELOCO_API result<void> open(unsigned entries) noexcept;
  RELOCO_API void close() noexcept;

  /** @brief Queues a copy of @p sqe, submitting what is queued first if the queue is full. */
  RELOCO_API result<void> push(const io_uring_sqe &sqe) noexcept;
  /** @brief Queued and not yet taken by the kernel. */
  [[nodiscard]] RELOCO_API unsigned unsubmitted() const noexcept;
  /** @brief Submits @p count entries, then waits for @p min_complete completions until @p deadline. An interrupted,
   * timed out or momentarily refused call is a success: the caller looks again. */
  RELOCO_API result<void> enter(unsigned count, unsigned min_complete,
                                const optional<reloco::instant> &deadline) noexcept;
  /** @brief The oldest completion not yet collected, if any. */
  [[nodiscard]] RELOCO_API optional<uring_completion> pop() noexcept;
  [[nodiscard]] RELOCO_API bool has_completions() const noexcept;

private:
  // Pointers into the mapping, valid while map_ is set.
  std::atomic<unsigned> *sq_head_{nullptr};
  std::atomic<unsigned> *sq_tail_{nullptr};
  std::atomic<unsigned> *cq_head_{nullptr};
  std::atomic<unsigned> *cq_tail_{nullptr};
  io_uring_sqe *sqes_{nullptr};
  io_uring_cqe *cqes_{nullptr};
  void *map_{nullptr};
  std::size_t map_size_{0};
  std::size_t sqes_size_{0};
  unsigned sq_mask_{0};
  unsigned cq_mask_{0};
  int fd_{-1};
};

/** @brief The readiness `poll(2)` bits for an interest, and back. */
[[nodiscard]] RELOCO_API std::uint32_t uring_poll_mask(interest what) noexcept;
[[nodiscard]] RELOCO_API io_events uring_poll_events(std::int32_t res) noexcept;

} // namespace detail

template <unsigned Entries = RELOCO_IO_URING_ENTRIES> struct basic_uring_platform {
  static_assert(Entries >= 2 && Entries <= 32768 && (Entries & (Entries - 1U)) == 0,
                "io: Entries must be a power of two between 2 and 32768");

  using source_type = uring_source;
  /** @brief The operation type `io_op` and `submit` take. */
  using request_type = uring_request;
  /** @brief Locks for `basic_reactor<..., multi_threaded>`. */
  using sync = posix_sync;
  /** @brief `wait` delivers readiness itself (so `cancel` lets a wait in progress finish first). */
  static constexpr bool delivers_in_wait = true;
  /** @brief One thread at a time collects completions, and `detach` has to collect them. */
  static constexpr bool concurrent_control = false;

  struct backend_type {
    detail::uring_ring ring{};
    posix_wakeup wakeup{};
    // Submission only: repoll() may queue a poll while another thread sleeps in wait().
    posix_sync::mutex submit_lock{};
    bool sleeping{false}; // under submit_lock: a thread is in the kernel, so submit at once
    bool woken{false};    // detach() collected the wakeup: the next wait must not sleep
  };

  struct watch_data {
    value_ptr<const watch_base> owner{};
    optional<uring_request &> request{};
    int fd{-1};
    interest wanted{};
    trigger how{trigger::level};
    bool in_kernel{false}; // the kernel holds this address, and the request's buffer
    bool cancelling{false};
  };

  static result<void> open(backend_type &b) noexcept {
    RELOCO_RETURN_IF_ERROR(b.ring.open(Entries));
    if (auto r = b.wakeup.open(); !r) {
      b.ring.close();
      return r;
    }
    b.woken = false;
    if (auto r = watch_wakeup(b); !r) {
      close(b);
      return r;
    }
    return {};
  }
  static void close(backend_type &b) noexcept {
    b.ring.close();
    b.wakeup.close();
  }
  static reloco::instant now(backend_type &) noexcept { return reloco::instant::now(); }

  template <typename Watch>
  static result<void> attach(backend_type &b, Watch &w, source_type source RELOCO_LIFETIME_CAPTURE_BY(w), interest what,
                             trigger how) noexcept {
    if (!source.request().has_value() && source.fd() < 0) {
      return reloco::unexpected(error::bad_file_descriptor);
    }
    if (source.request().has_value() && how != trigger::oneshot) {
      return reloco::unexpected(error::unsupported_operation); // a request finishes once
    }
    RELOCO_UNSAFE("the watch's data is part of w, which does not move: the link back to it dies with it") {
      const watch_base *const self = std::addressof(static_cast<const watch_base &>(w));
      w.platform_data().owner = self;
    }
    watch_data &d = w.platform_data();
    d.request = source.request();
    d.fd = source.fd();
    return start(b, d, what, how);
  }

  template <typename Watch> static result<void> modify(backend_type &b, Watch &w, interest what, trigger how) noexcept {
    watch_data &d = w.platform_data();
    if (d.in_kernel && d.wanted == what && d.how == how && how != trigger::edge) {
      return {}; // an edge watch starts again, to report what is ready now
    }
    if (d.request.has_value()) {
      return reloco::unexpected(error::unsupported_operation); // a request is used once
    }
    withdraw(b, d);
    return start(b, d, what, how);
  }

  template <typename Watch> static void detach(backend_type &b, Watch &w) noexcept {
    watch_data &d = w.platform_data();
    withdraw(b, d);
    d.request = nullopt;
    d.fd = -1;
  }

  template <typename Watch> static void repoll(backend_type &b, Watch &w) noexcept {
    watch_data &d = w.platform_data();
    if (d.in_kernel) {
      return;
    }
    if (auto r = start(b, d, d.wanted, d.how); !r) {
      w.notify(io_events::error()); // the callback has to hear that the watch is no longer watching
    }
  }

  static result<void> wait(backend_type &b, const optional<reloco::instant> &deadline) noexcept {
    unsigned count = 0;
    bool look_now = false;
    {
      const submit_guard g(b.submit_lock);
      count = b.ring.unsubmitted();
      b.sleeping = true;
    }
    if (std::exchange(b.woken, false)) {
      b.wakeup.drain();
      look_now = true;
    }
    const bool look_only =
        look_now || b.ring.has_completions() || (deadline.has_value() && !(reloco::instant::now() < *deadline));
    auto entered = b.ring.enter(count, look_only ? 0U : 1U, look_only ? optional<reloco::instant>() : deadline);
    {
      const submit_guard g(b.submit_lock);
      b.sleeping = false;
    }
    RELOCO_RETURN_IF_ERROR(entered);
    collect(b, true);
    return {};
  }

  static void interrupt(backend_type &b) noexcept { b.wakeup.signal(); }

private:
  // A completion's user_data: one of these, or the address of a watch_data (never this small).
  static constexpr std::uint64_t wakeup_tag = 1;
  static constexpr std::uint64_t ignored_tag = 2;

  using submit_guard = detail::lock_holder<posix_sync::mutex>;

  static std::uint64_t tag_of(watch_data &d) noexcept {
    RELOCO_UNSAFE("the address goes to the kernel as a number, and comes back only while in_kernel is set") {
      return reinterpret_cast<std::uintptr_t>(std::addressof(d));
    }
  }

  static result<void> push(backend_type &b, const io_uring_sqe &sqe) noexcept {
    const submit_guard g(b.submit_lock);
    RELOCO_RETURN_IF_ERROR(b.ring.push(sqe));
    if (b.sleeping) { // the thread in wait() has submitted already
      (void)b.ring.enter(b.ring.unsubmitted(), 0, nullopt);
      if (b.ring.unsubmitted() != 0) {
        b.wakeup.signal(); // refused for now: it submits when it waits again
      }
    }
    return {};
  }

  static result<void> watch_wakeup(backend_type &b) noexcept {
    io_uring_sqe sqe{};
    sqe.opcode = IORING_OP_POLL_ADD;
    sqe.fd = b.wakeup.fd();
    sqe.len = IORING_POLL_ADD_MULTI;
    set_poll_mask(sqe, io_events::readable());
    sqe.user_data = wakeup_tag;
    return push(b, sqe);
  }

  static void set_poll_mask(io_uring_sqe &sqe, interest what) noexcept {
    std::uint32_t mask = detail::uring_poll_mask(what);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    mask = (mask << 16U) | (mask >> 16U); // the kernel's layout: two 16-bit halves, the low one first
#endif
    RELOCO_UNSAFE("poll32_events is the union member IORING_OP_POLL_ADD reads") { sqe.poll32_events = mask; }
  }

  static result<void> start(backend_type &b, watch_data &d, interest what, trigger how) noexcept {
    io_uring_sqe sqe{};
    d.wanted = what;
    d.how = how;
    if (d.request.has_value()) {
      if (d.request->stage_ != uring_request::stage::fresh) {
        return reloco::unexpected(error::invalid_state); // used before
      }
      d.request->prepare(sqe);
    } else {
      sqe.opcode = IORING_OP_POLL_ADD;
      sqe.fd = d.fd;
      sqe.len = how == trigger::edge ? IORING_POLL_ADD_MULTI : 0U;
      set_poll_mask(sqe, what);
    }
    sqe.user_data = tag_of(d);
    d.in_kernel = true;
    if (auto r = push(b, sqe); !r) {
      d.in_kernel = false;
      if (d.request.has_value()) {
        d.request->stage_ = uring_request::stage::fresh;
      }
      return r;
    }
    return {};
  }

  // Takes a poll or a request back from the kernel: once it returns, the kernel uses neither d nor the buffer. No
  // other thread is in wait() (concurrent_control is false), so this one may collect completions.
  static void withdraw(backend_type &b, watch_data &d) noexcept {
    if (!d.in_kernel) {
      return;
    }
    d.cancelling = true;
    io_uring_sqe sqe{};
    sqe.opcode = IORING_OP_ASYNC_CANCEL;
    sqe.fd = -1;
    RELOCO_UNSAFE("addr is the union member IORING_OP_ASYNC_CANCEL reads") { sqe.addr = tag_of(d); }
    sqe.user_data = ignored_tag;
    auto queued = push(b, sqe);
    while (!queued && queued.error() == error::try_again) {
      collect(b, false); // makes room for the kernel to take what is queued
      queued = push(b, sqe);
    }
    RELOCO_ASSERT(queued.has_value(), "io: io_uring refused to cancel an operation whose memory it holds");
    while (d.in_kernel) {
      auto r = b.ring.enter(b.ring.unsubmitted(), b.ring.has_completions() ? 0U : 1U, nullopt);
      RELOCO_ASSERT(r.has_value(), "io: io_uring failed while it holds an operation's memory");
      collect(b, false);
    }
    d.cancelling = false;
  }

  // Under submit_lock: what the submitting thread wrote before it queued an entry happens before its completion.
  static optional<detail::uring_completion> pop(backend_type &b) noexcept {
    const submit_guard g(b.submit_lock);
    return b.ring.pop();
  }

  static void collect(backend_type &b, bool in_wait) noexcept {
    for (auto cqe = pop(b); cqe.has_value(); cqe = pop(b)) {
      if (cqe->user_data == wakeup_tag) {
        if (in_wait) {
          b.wakeup.drain();
        } else {
          b.woken = true; // left readable: the next wait drains it
        }
        if ((cqe->flags & IORING_CQE_F_MORE) == 0U) {
          auto r = watch_wakeup(b);
          RELOCO_ASSERT(r.has_value(), "io: io_uring cannot watch the reactor's wakeup");
        }
      } else if (cqe->user_data != ignored_tag) {
        RELOCO_UNSAFE("every other tag is the address of a watch_data whose in_kernel is set; withdraw() waits for the "
                      "kernel's last completion before the watch goes away") {
          finish(b, *reinterpret_cast<watch_data *>(static_cast<std::uintptr_t>(cqe->user_data)), *cqe, in_wait);
        }
      }
    }
  }

  static void finish(backend_type &b, watch_data &d, const detail::uring_completion &cqe, bool in_wait) noexcept {
    const bool last = (cqe.flags & IORING_CQE_F_MORE) == 0U;
    if (last) {
      d.in_kernel = false;
    }
    // Ended without withdraw() asking: a thread that submitted it has exited (the kernel drops a thread's requests
    // with it), or the completion queue was full (a multishot poll stops). Nothing was done, so start it again.
    const bool dropped = cqe.res == -ECANCELED || (cqe.res == -EINTR && d.request.has_value());
    const bool resume = last && !d.cancelling && (dropped || (d.how == trigger::edge && cqe.res >= 0));
    if (d.request.has_value() && !resume) {
      d.request->finish(cqe.res);
    }
    io_events events = d.request.has_value() ? io_events::readable() : detail::uring_poll_events(cqe.res);
    if (resume) {
      if (d.request.has_value()) {
        d.request->stage_ = uring_request::stage::fresh;
      }
      if (auto r = start(b, d, d.wanted, d.how); r) {
        if (dropped) {
          return;
        }
      } else {
        if (d.request.has_value()) {
          d.request->finish(cqe.res);
        }
        events |= io_events::error();
      }
    }
    if (d.cancelling) {
      return;
    }
    const value_ptr<const watch_base> owner = d.owner;
    RELOCO_UNSAFE("owner is the watch d is part of, alive as d is; nothing of d is touched after it is told") {
      if (in_wait) {
        owner->deliver(events);
      } else {
        owner->notify(events); // collected outside wait(): the reactor has to look again
      }
    }
  }
};

using uring_platform = basic_uring_platform<>;

} // namespace reloco::io

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "uring_platform.ipp"
#endif

#else
#define RELOCO_IO_HAS_URING 0
#endif
