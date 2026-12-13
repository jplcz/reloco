// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file posix.hpp
 * @brief Pieces shared by the user-space reactor platforms (`epoll_platform`, `kqueue_platform`,
 * `poll_platform`, `select_platform`): the wakeup descriptor and timeout conversion.
 *
 * `RELOCO_IO_HAS_POSIX` is 1 where these exist: a hosted build (not `RELOCO_KERNEL`) with `<unistd.h>`. Elsewhere
 * this header declares nothing.
 */

#include "../detail/compat.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../instant.hpp"
#include "../optional.hpp"

#include <atomic>

#if !defined(RELOCO_IO_HAS_POSIX)
#if !defined(RELOCO_KERNEL) && RELOCO_HAS_INCLUDE(<unistd.h>)
#define RELOCO_IO_HAS_POSIX 1
#else
#define RELOCO_IO_HAS_POSIX 0
#endif
#endif

#if RELOCO_IO_HAS_POSIX

namespace reloco::io {

/**
 * @brief A descriptor that becomes readable when `signal` is called: an `eventfd` on Linux, a pipe elsewhere.
 * Platforms whose kernel wait has no wakeup of its own (poll, select, epoll) add it to their wait set.
 *
 * `signal` is lock-free and async-signal-safe, so a reactor can be woken from another thread or a signal handler.
 * Signals between two `drain` calls cost one system call in all.
 */
class posix_wakeup {
public:
  posix_wakeup() noexcept = default;
  posix_wakeup(const posix_wakeup &) = delete;
  posix_wakeup &operator=(const posix_wakeup &) = delete;
  ~posix_wakeup() { close(); }

  /** @brief Creates the descriptor(s): non-blocking and close-on-exec. */
  RELOCO_API result<void> open() noexcept;
  RELOCO_API void close() noexcept;
  /** @brief Makes `fd()` readable. Any context, including signal handlers. */
  RELOCO_API void signal() noexcept;
  /** @brief Makes `fd()` unreadable again. Call after waking, before looking at what woke you. */
  RELOCO_API void drain() noexcept;

  /** @brief The descriptor to wait on, or -1 when closed. */
  [[nodiscard]] int fd() const noexcept { return read_fd_; }

private:
  int read_fd_{-1};
  int write_fd_{-1}; // the same as read_fd_ for an eventfd
  std::atomic<bool> pending_{false};
};

namespace detail::posix {

/** @brief The error for the current `errno`. */
RELOCO_API error last_error() noexcept;

/** @brief Time left until @p deadline: none for no deadline, zero if it has passed. */
[[nodiscard]] inline optional<duration> remaining(reloco::instant now,
                                                  const optional<reloco::instant> &deadline) noexcept {
  if (!deadline.has_value()) {
    return nullopt;
  }
  if (!(now < *deadline)) {
    return optional<duration>(duration());
  }
  return optional<duration>(*deadline - now);
}

/** @brief A `poll`/`epoll_wait` timeout: -1 for none, otherwise milliseconds rounded up (a wait must not end
 * before its deadline), at most `INT_MAX`. */
[[nodiscard]] RELOCO_API int timeout_ms(reloco::instant now, const optional<reloco::instant> &deadline) noexcept;

} // namespace detail::posix

} // namespace reloco::io

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "posix.ipp"
#endif

#endif // RELOCO_IO_HAS_POSIX
