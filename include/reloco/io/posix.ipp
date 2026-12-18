// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "../array.hpp"
#include "../error_errno.hpp"
#include "posix.hpp"

#include <cerrno>
#include <climits>
#include <cstdint>

#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/eventfd.h>
#endif

namespace reloco::io {

namespace detail::posix {

RELOCO_API error last_error() noexcept { return from_errno(errno); }

RELOCO_API int timeout_ms(reloco::instant now, const optional<reloco::instant> &deadline) noexcept {
  const optional<duration> left = remaining(now, deadline);
  if (!left.has_value()) {
    return -1;
  }
  const std::uint64_t nanos = left->as_nanos();
  const std::uint64_t ms = nanos / 1'000'000U + (nanos % 1'000'000U != 0 ? 1U : 0U);
  if (ms > static_cast<std::uint64_t>(INT_MAX)) {
    return INT_MAX;
  }
  // Ms <= INT_MAX was checked just above.
  return static_cast<int>(ms);
}

RELOCO_API result<void> make_nonblocking_cloexec(int fd) noexcept {
  const int fl = ::fcntl(fd, F_GETFL);
  if (fl < 0 || ::fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) {
    return reloco::unexpected(last_error());
  }
  const int fdfl = ::fcntl(fd, F_GETFD);
  if (fdfl < 0 || ::fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC) < 0) {
    return reloco::unexpected(last_error());
  }
  return {};
}

} // namespace detail::posix

// ---- posix_sync ----

RELOCO_API posix_sync::mutex::mutex() noexcept {
  RELOCO_UNSAFE("m_ is this object's own storage, initialized here once before any use") {
    const int rc = ::pthread_mutex_init(&m_, nullptr);
    RELOCO_ASSERT(rc == 0, "io: pthread_mutex_init failed");
    (void)rc;
  }
}
RELOCO_API posix_sync::mutex::~mutex() {
  RELOCO_UNSAFE("m_ is this object's own mutex, initialized in the constructor and destroyed only in the destructor; "
                "no thread holds it when the object dies") {
    (void)::pthread_mutex_destroy(&m_);
  }
}
RELOCO_API void posix_sync::mutex::lock() noexcept {
  RELOCO_UNSAFE("m_ is this object's own mutex, initialized in the constructor and destroyed only in the destructor") {
    const int rc = ::pthread_mutex_lock(&m_);
    RELOCO_ASSERT(rc == 0, "io: pthread_mutex_lock failed");
    (void)rc;
  }
}
RELOCO_API void posix_sync::mutex::unlock() noexcept {
  RELOCO_UNSAFE("m_ is this object's own mutex, initialized in the constructor and destroyed only in the destructor; "
                "the reactor's Sync policy unlocks only a mutex it locked (an unchecked contract, see findings)") {
    (void)::pthread_mutex_unlock(&m_);
  }
}

RELOCO_API posix_sync::condition::condition() noexcept {
#if defined(__APPLE__)
  RELOCO_UNSAFE("c_ is this object's own storage, initialized once") {
    const int rc = ::pthread_cond_init(&c_, nullptr); // timed waits are relative there
    RELOCO_ASSERT(rc == 0, "io: pthread_cond_init failed");
    (void)rc;
  }
#else
  pthread_condattr_t attr{};
  RELOCO_UNSAFE(
      "attr is a local attribute object initialized here, and c_ is this object's own storage, initialized once") {
    (void)::pthread_condattr_init(&attr);
    (void)::pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    const int rc = ::pthread_cond_init(&c_, &attr);
    (void)::pthread_condattr_destroy(&attr);
    RELOCO_ASSERT(rc == 0, "io: pthread_cond_init failed");
    (void)rc;
  }
#endif
}
RELOCO_API posix_sync::condition::~condition() {
  RELOCO_UNSAFE("c_ is this object's own condition, initialized in the constructor and destroyed only in the "
                "destructor; nobody waits on it when the object dies") {
    (void)::pthread_cond_destroy(&c_);
  }
}

RELOCO_API void posix_sync::condition::wait(mutex &m, const optional<reloco::instant> &deadline) noexcept {
  if (!deadline.has_value()) {
    RELOCO_UNSAFE(
        "c_ is this object's own condition, initialized in the constructor and destroyed only in the destructor; the "
        "reactor's Sync policy waits only while holding m (an unchecked contract, see findings)") {
      (void)::pthread_cond_wait(&c_, &m.m_);
    }
    return;
  }
  const optional<duration> left = detail::posix::remaining(reloco::instant::now(), deadline);
  if (left->is_zero()) {
    return;
  }
  const std::uint64_t nanos = left->as_nanos();
#if defined(__APPLE__)
  timespec rel{};
  rel.tv_sec = static_cast<decltype(rel.tv_sec)>(nanos / 1'000'000'000U);
  rel.tv_nsec = static_cast<decltype(rel.tv_nsec)>(nanos % 1'000'000'000U);
  RELOCO_UNSAFE(
      "c_ is this object's own condition, initialized in the constructor and destroyed only in the destructor; the "
      "reactor's Sync policy waits only while holding m (an unchecked contract, see findings)") {
    (void)::pthread_cond_timedwait_relative_np(&c_, &m.m_, &rel);
  }
#else
  timespec at{};
  RELOCO_UNSAFE("at is a local timespec the call writes") { (void)::clock_gettime(CLOCK_MONOTONIC, &at); }
  // The monotonic clock is never negative and tv_nsec is below a second, so these conversions keep their values;
  // a deadline centuries ahead could wrap tv_sec, which only shortens the wait (callers loop on spurious wakeups).
  const std::uint64_t total = static_cast<std::uint64_t>(at.tv_nsec) + nanos % 1'000'000'000U;
  at.tv_sec = static_cast<decltype(at.tv_sec)>(static_cast<std::uint64_t>(at.tv_sec) + nanos / 1'000'000'000U +
                                               total / 1'000'000'000U);
  at.tv_nsec = static_cast<decltype(at.tv_nsec)>(total % 1'000'000'000U);
  RELOCO_UNSAFE(
      "c_ is this object's own condition, initialized in the constructor and destroyed only in the destructor; the "
      "reactor's Sync policy waits only while holding m (an unchecked contract, see findings)") {
    (void)::pthread_cond_timedwait(&c_, &m.m_, &at);
  }
#endif
}
RELOCO_API void posix_sync::condition::notify_one() noexcept {
  RELOCO_UNSAFE(
      "c_ is this object's own condition, initialized in the constructor and destroyed only in the destructor") {
    (void)::pthread_cond_signal(&c_);
  }
}
RELOCO_API void posix_sync::condition::notify_all() noexcept {
  RELOCO_UNSAFE(
      "c_ is this object's own condition, initialized in the constructor and destroyed only in the destructor") {
    (void)::pthread_cond_broadcast(&c_);
  }
}

RELOCO_API result<void> posix_wakeup::open() noexcept {
  if (read_fd_ >= 0) {
    return reloco::unexpected(error::busy);
  }
#if defined(__linux__)
  const int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (fd < 0) {
    return reloco::unexpected(detail::posix::last_error());
  }
  read_fd_ = fd;
  write_fd_ = fd;
#else
  reloco::array<int, 2> fds{{-1, -1}};
  int rc = -1;
  RELOCO_UNSAFE("pipe writes exactly two ints, the size of fds") { rc = ::pipe(fds.data()); }
  if (rc != 0) {
    return reloco::unexpected(detail::posix::last_error());
  }
  read_fd_ = fds[0];
  write_fd_ = fds[1];
  if (auto r = detail::posix::make_nonblocking_cloexec(read_fd_); !r) {
    close();
    return r;
  }
  if (auto r = detail::posix::make_nonblocking_cloexec(write_fd_); !r) {
    close();
    return r;
  }
#endif
  pending_.store(false, std::memory_order_relaxed);
  return {};
}

RELOCO_API void posix_wakeup::close() noexcept {
  if (write_fd_ >= 0 && write_fd_ != read_fd_) {
    (void)::close(write_fd_);
  }
  if (read_fd_ >= 0) {
    (void)::close(read_fd_);
  }
  read_fd_ = -1;
  write_fd_ = -1;
}

RELOCO_API void posix_wakeup::signal() noexcept {
  if (pending_.exchange(true, std::memory_order_acq_rel)) {
    return; // already readable, or about to be
  }
  const int saved = errno; // signal handlers must not change errno
  const std::uint64_t one = 1;
  ssize_t n = 0;
  // write reads sizeof(one) bytes from one

  do {
    // 8 bytes for an eventfd; a pipe takes them too.
    RELOCO_UNSAFE("one is a local 8-byte value, and write reads exactly sizeof(one) bytes from it") {
      n = ::write(write_fd_, &one, sizeof(one));
    }
  } while (n < 0 && errno == EINTR);

  errno = saved; // EAGAIN means it is readable already, which is all we want
}

RELOCO_API void posix_wakeup::drain() noexcept {
  reloco::array<std::uint64_t, 8> buf{};
  // read writes at most sizeof(buf) bytes into buf

  for (;;) {
    RELOCO_UNSAFE("buf is a local array, and read writes at most sizeof(buf) bytes into it") {
      const ssize_t n = ::read(read_fd_, buf.data(), sizeof(buf));
      if (n > 0 && read_fd_ != write_fd_ && static_cast<std::size_t>(n) == sizeof(buf)) {
        continue; // a pipe may hold more
      }
      if (n < 0 && errno == EINTR) {
        continue;
      }
      break;
    }
  }

  // Clear the flag only now that the descriptor is empty. A signal before this line saw the flag set and did not
  // write, but this exchange reads its store, so its work (queued before it signalled) is visible to the caller,
  // who looks for work next. A signal after this line writes again. Clearing first instead would let the reads
  // swallow a racing signal's byte while leaving the flag set: every later signal would be skipped.
  (void)pending_.exchange(false, std::memory_order_acq_rel);
}

} // namespace reloco::io
