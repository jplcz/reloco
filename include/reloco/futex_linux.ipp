// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// Linux RELOCO_FUTEX_BACKEND_LINUX implementation of reloco/futex.hpp's
// futex_wait/futex_wait_timeout/futex_wake_one/futex_wake_all, via a
// direct futex(2) syscall (no glibc futex wrapper exists or is
// required); futex_wait_timeout additionally passes FUTEX_WAIT's
// relative struct timespec timeout argument. Included only from
// futex.hpp itself when RELOCO_FUTEX_BACKEND_LINUX is defined -- never
// include this file directly.
//
// NOTE: this backend is not exercised by this repository's test suite
// (see futex.hpp's file-level documentation) -- review carefully before
// relying on it in production.

#include <cerrno>
#include <climits>
#include <cstdint>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace reloco {

namespace detail {

// futex(2)'s prototype takes a plain `int *`/`std::uint32_t *`, never a
// `std::atomic<std::uint32_t> *` -- std::atomic<std::uint32_t> is
// required (is_always_lock_free on every target reloco cares about) to
// share std::uint32_t's object representation and alignment, so
// reinterpret_cast-ing its address is well-defined here specifically.
inline std::uint32_t *raw_addr(const futex_word &word RELOCO_LIFETIMEBOUND) noexcept {
  // Reinterprets the futex word as the 32-bit address the syscall takes; the word is properly aligned.

  RELOCO_UNSAFE("the futex word is an atomic<uint32_t> with the layout and alignment of uint32_t; the syscall reads "
                "and writes it atomically") {
    return const_cast<std::uint32_t *>(reinterpret_cast<const std::uint32_t *>(&word));
  }
}

inline long futex_syscall(std::uint32_t *addr, int futex_op, std::uint32_t val,
                          const struct timespec *timeout) noexcept {
  return syscall(SYS_futex, addr, futex_op, val, timeout, nullptr, 0);
}

} // namespace detail

RELOCO_API void futex_wait(const futex_word &word, std::uint32_t expected) noexcept {
  // Return value/errno deliberately ignored: EAGAIN (word had already
  // changed by the time the kernel checked it), EINTR, and a genuine wake
  // are all handled identically by the caller re-checking its own
  // condition after futex_wait() returns (see barrier.hpp) -- spurious
  // wakeups are always tolerated, exactly like condition_variable::wait.
  static_cast<void>(detail::futex_syscall(detail::raw_addr(word), FUTEX_WAIT_PRIVATE, expected, nullptr));
}

RELOCO_API bool futex_wait_timeout(const futex_word &word, std::uint32_t expected, duration timeout) noexcept {
  // FUTEX_WAIT's timeout is *relative*, unlike FUTEX_WAIT_BITSET's
  // (optionally) absolute one -- a plain duration_cast<struct timespec>
  // is therefore exactly what the syscall wants here, no deadline/
  // instant arithmetic required.
  struct timespec ts = duration_cast<struct timespec>(timeout);
  errno = 0;
  long ret = detail::futex_syscall(detail::raw_addr(word), FUTEX_WAIT_PRIVATE, expected, &ts);
  // EAGAIN (word had already changed), EINTR, and a genuine wake (ret ==
  // 0) all mean "returned for a reason other than the timeout elapsing";
  // only ETIMEDOUT means the timeout was definitely observed to elapse.
  return !(ret == -1 && errno == ETIMEDOUT);
}

RELOCO_API void futex_wake_one(futex_word &word) noexcept {
  static_cast<void>(detail::futex_syscall(detail::raw_addr(word), FUTEX_WAKE_PRIVATE, 1, nullptr));
}

RELOCO_API void futex_wake_all(futex_word &word) noexcept {
  static_cast<void>(
      detail::futex_syscall(detail::raw_addr(word), FUTEX_WAKE_PRIVATE, static_cast<std::uint32_t>(INT_MAX), nullptr));
}

} // namespace reloco
