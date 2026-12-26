// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "../error_errno.hpp"
#include "uring_platform.hpp"

#include <cerrno>
#include <csignal>
#include <cstring>

#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

namespace reloco::io {

// ---- uring_request ----

RELOCO_API uring_request uring_request::send(uring_fd fd, span<const std::byte> buf, int flags) noexcept {
  return uring_request(IORING_OP_SEND, fd, buf.data(), clamp(buf.size()), 0,
                       static_cast<std::uint32_t>(flags | MSG_NOSIGNAL));
}

#if RELOCO_IO_HAS_URING_STREAMS
RELOCO_API uring_request uring_request::send_zero_copy(uring_fd fd, span<const std::byte> buf, int flags) noexcept {
  return uring_request(IORING_OP_SEND_ZC, fd, buf.data(), clamp(buf.size()), 0,
                       static_cast<std::uint32_t>(flags | MSG_NOSIGNAL));
}
#endif

RELOCO_API uring_request uring_request::accept(uring_fd fd) noexcept {
  return uring_request(IORING_OP_ACCEPT, fd, nullptr, 0, 0, static_cast<std::uint32_t>(SOCK_NONBLOCK | SOCK_CLOEXEC));
}

RELOCO_API uring_request::~uring_request() {
  RELOCO_ASSERT(stage_ != stage::started, "io: uring_request destroyed while the kernel uses it");
  if (stage_ == stage::finished && op_ == IORING_OP_ACCEPT && result_ >= 0) {
    (void)::close(result_); // a connection nobody took
  }
}

RELOCO_API result<std::size_t> uring_request::take_outcome() noexcept {
  if (stage_ != stage::finished) {
    return reloco::unexpected(error::invalid_state);
  }
  stage_ = stage::taken;
  if (result_ < 0) {
    return reloco::unexpected(from_errno(-result_));
  }
  return static_cast<std::size_t>(result_);
}

RELOCO_API void uring_request::prepare(io_uring_sqe &sqe) noexcept {
  stage_ = stage::started;
  paused_ = false;
  sqe.opcode = op_;
  sqe.fd = fd_.number();
  sqe.flags = static_cast<decltype(sqe.flags)>(extras_.entry_flags | (fd_.is_registered() ? IOSQE_FIXED_FILE : 0U));
  sqe.ioprio = extras_.priority;
  sqe.len = length_;
  RELOCO_UNSAFE(
      "off, addr and the 32-bit flags are the union members these operations read; the flags of each of them "
      "share the place of rw_flags; the buffer's address goes to the kernel as a number, and the request borrows it") {
    sqe.off = offset_;
    sqe.addr = reinterpret_cast<std::uintptr_t>(data_.get());
    sqe.msg_flags = flags_;
    sqe.buf_group = extras_.buffer_group; // 0 for a request without registered buffers
  }
}

namespace detail {

// ---- uring_ring ----

RELOCO_API result<void> uring_ring::open(unsigned entries) noexcept {
  io_uring_params p{};
  p.flags = IORING_SETUP_CLAMP;
  long fd = -1;
  RELOCO_UNSAFE("p is a live local the call reads and fills") { fd = ::syscall(__NR_io_uring_setup, entries, &p); }
  if (fd < 0) {
    return reloco::unexpected(posix::last_error());
  }
  fd_ = static_cast<int>(fd);
  // RSRC_TAGS came with 5.13, as multishot polls did, which have no flag of their own.
  constexpr std::uint32_t needed =
      IORING_FEAT_SINGLE_MMAP | IORING_FEAT_NODROP | IORING_FEAT_EXT_ARG | (1U << 10U /* IORING_FEAT_RSRC_TAGS */);
  if ((p.features & needed) != needed) {
    close();
    return reloco::unexpected(error::unsupported_operation);
  }
  const std::size_t sq_size = p.sq_off.array + p.sq_entries * sizeof(unsigned);
  const std::size_t cq_size = p.cq_off.cqes + p.cq_entries * sizeof(io_uring_cqe);
  map_size_ = sq_size > cq_size ? sq_size : cq_size;
  sqes_size_ = p.sq_entries * sizeof(io_uring_sqe);
  RELOCO_UNSAFE("the kernel maps the two areas it described in p, with the offsets it gave; both stay mapped until "
                "close(), and its 32-bit indexes are lock-free atomics on both sides") {
    void *map = ::mmap(nullptr, map_size_, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd_, IORING_OFF_SQ_RING);
    if (map == MAP_FAILED) {
      const error e = posix::last_error();
      close();
      return reloco::unexpected(e);
    }
    map_ = map;
    void *sqes = ::mmap(nullptr, sqes_size_, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd_, IORING_OFF_SQES);
    if (sqes == MAP_FAILED) {
      const error e = posix::last_error();
      close();
      return reloco::unexpected(e);
    }
    static_assert(sizeof(std::atomic<unsigned>) == sizeof(unsigned) && std::atomic<unsigned>::is_always_lock_free);
    auto *base = static_cast<std::byte *>(map_);
    // Through void *: the kernel aligns what it puts at these offsets, which the compiler cannot see (-Wcast-align).
    const auto index = [base](std::uint32_t offset) noexcept {
      return static_cast<std::atomic<unsigned> *>(static_cast<void *>(base + offset));
    };
    sqes_ = static_cast<io_uring_sqe *>(sqes);
    cqes_ = static_cast<io_uring_cqe *>(static_cast<void *>(base + p.cq_off.cqes));
    sq_head_ = index(p.sq_off.head);
    sq_tail_ = index(p.sq_off.tail);
    cq_head_ = index(p.cq_off.head);
    cq_tail_ = index(p.cq_off.tail);
    sq_mask_ = index(p.sq_off.ring_mask)->load(std::memory_order_relaxed);
    cq_mask_ = index(p.cq_off.ring_mask)->load(std::memory_order_relaxed);
    // Slot i of the queue is always entry i.
    for (unsigned i = 0; i < p.sq_entries; ++i) {
      index(p.sq_off.array + i * static_cast<std::uint32_t>(sizeof(unsigned)))->store(i, std::memory_order_relaxed);
    }
  }
  return {};
}

RELOCO_API void uring_ring::close() noexcept {
  RELOCO_UNSAFE("sqes_ and map_ are null or the areas open() mapped with these sizes; nothing uses them afterwards") {
    if (sqes_ != nullptr) {
      (void)::munmap(sqes_, sqes_size_);
    }
    if (map_ != nullptr) {
      (void)::munmap(map_, map_size_);
    }
  }
  if (fd_ >= 0) {
    (void)::close(fd_);
  }
  sqes_ = nullptr;
  map_ = nullptr;
  fd_ = -1;
}

RELOCO_API unsigned uring_ring::unsubmitted() const noexcept {
  RELOCO_UNSAFE("the ring is open: its indexes are mapped") {
    return sq_tail_->load(std::memory_order_relaxed) - sq_head_->load(std::memory_order_acquire);
  }
}

RELOCO_API result<void> uring_ring::push(const io_uring_sqe &sqe) noexcept {
  for (int tries = 0; unsubmitted() > sq_mask_; ++tries) {
    if (tries == 3) {
      return reloco::unexpected(error::try_again); // the kernel is short of memory
    }
    RELOCO_RETURN_IF_ERROR(enter(unsubmitted(), 0, nullopt));
  }
  RELOCO_UNSAFE("the queue has a free slot (checked above), which the kernel reads only once the tail passes it") {
    const unsigned tail = sq_tail_->load(std::memory_order_relaxed);
    sqes_[tail & sq_mask_] = sqe;
    sq_tail_->store(tail + 1U, std::memory_order_release);
  }
  return {};
}

RELOCO_API result<void> uring_ring::enter(unsigned count, unsigned min_complete,
                                          const optional<reloco::instant> &deadline) noexcept {
  __kernel_timespec ts{};
  io_uring_getevents_arg arg{};
  arg.sigmask_sz = _NSIG / 8;
  if (min_complete != 0) {
    if (const optional<duration> left = posix::remaining(reloco::instant::now(), deadline); left.has_value()) {
      const std::uint64_t nanos = left->as_nanos(); // up to 584 years, so the seconds fit
      ts.tv_sec = static_cast<decltype(ts.tv_sec)>(nanos / 1'000'000'000U);
      ts.tv_nsec = static_cast<decltype(ts.tv_nsec)>(nanos % 1'000'000'000U);
      RELOCO_UNSAFE("ts lives until the call below returns") { arg.ts = reinterpret_cast<std::uintptr_t>(&ts); }
    }
  }
  long rc = 0;
  RELOCO_UNSAFE("arg and ts are live locals the call only reads; the entries it takes were filled by push()") {
    rc = ::syscall(__NR_io_uring_enter, fd_, count, min_complete, IORING_ENTER_GETEVENTS | IORING_ENTER_EXT_ARG, &arg,
                   sizeof(arg));
  }
  if (rc < 0 && errno != ETIME && errno != EINTR && errno != EAGAIN && errno != EBUSY) {
    return reloco::unexpected(posix::last_error());
  }
  return {};
}

RELOCO_API result<void> uring_ring::enroll(unsigned what, const void *arg, unsigned count) const noexcept {
  long rc = 0;
  RELOCO_UNSAFE("arg is what the operation reads (the function's contract), which outlives the call") {
    rc = ::syscall(__NR_io_uring_register, fd_, what, arg, count);
  }
  if (rc < 0) {
    return reloco::unexpected(posix::last_error());
  }
  return {};
}

RELOCO_API bool uring_ring::has_completions() const noexcept {
  RELOCO_UNSAFE("the ring is open: its indexes are mapped") {
    return cq_head_->load(std::memory_order_relaxed) != cq_tail_->load(std::memory_order_acquire);
  }
}

RELOCO_API optional<uring_completion> uring_ring::pop() noexcept {
  if (!has_completions()) {
    return nullopt;
  }
  RELOCO_UNSAFE(
      "the entry at the head was filled by the kernel before it moved the tail past it, and the kernel reuses "
      "it only once the head has moved on") {
    const unsigned head = cq_head_->load(std::memory_order_relaxed);
    const io_uring_cqe &cqe = cqes_[head & cq_mask_];
    const uring_completion c{cqe.user_data, cqe.res, cqe.flags};
    cq_head_->store(head + 1U, std::memory_order_release);
    return optional<uring_completion>(c);
  }
}

// ---- readiness ----

RELOCO_API std::uint32_t uring_poll_mask(interest what) noexcept {
  std::uint32_t e = 0;
  if (what.any_of(io_events::readable())) {
    e |= POLLIN;
  }
  if (what.any_of(io_events::writable())) {
    e |= POLLOUT;
  }
  if (what.any_of(io_events::priority())) {
    e |= POLLPRI;
  }
  return e;
}

RELOCO_API io_events uring_poll_events(std::int32_t res) noexcept {
  if (res < 0) {
    return io_events::error(); // a descriptor that cannot be polled
  }
  const auto e = static_cast<std::uint32_t>(res);
  io_events r;
  if ((e & POLLIN) != 0U) {
    r |= io_events::readable();
  }
  if ((e & POLLOUT) != 0U) {
    r |= io_events::writable();
  }
  if ((e & POLLPRI) != 0U) {
    r |= io_events::priority();
  }
  if ((e & (POLLERR | POLLNVAL)) != 0U) {
    r |= io_events::error();
  }
  if ((e & POLLHUP) != 0U) {
    r |= io_events::hangup();
  }
  return r;
}

} // namespace detail

} // namespace reloco::io
