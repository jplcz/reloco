// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "child.hpp"

#include <cerrno>
#include <cstdint>

#if defined(__linux__)
#include <sys/syscall.h>
#elif RELOCO_HAS_INCLUDE("sys/event.h")
#include <fcntl.h>
#include <sys/types.h>

#include <sys/event.h>
#endif

namespace reloco::io::detail::fd {

RELOCO_API result<owned_c_fd> open_process(pid_t pid) noexcept {
#if defined(__linux__)
  // The same number on every architecture that has it; older headers lack the name.
#if defined(__NR_pidfd_open)
  constexpr long pidfd_open = __NR_pidfd_open;
#else
  constexpr long pidfd_open = 434;
#endif
  const long fd = ::syscall(pidfd_open, pid, 0); // always close-on-exec
  if (fd < 0) {
    if (errno == ESRCH) {
      return reloco::unexpected(error::no_child_process);
    }
    if (errno == ENOSYS || errno == EPERM) { // an old kernel, or a sandbox that does not know the call
      return reloco::unexpected(error::unsupported_operation);
    }
    return reloco::unexpected(detail::posix::last_error());
  }
  RELOCO_UNSAFE("the call has just returned this descriptor, which nothing else closes") {
    return owned_c_fd::from_raw(static_cast<int>(fd));
  }
#elif defined(EVFILT_PROC) && defined(NOTE_EXIT)
  const int kq = ::kqueue();
  if (kq < 0) {
    return reloco::unexpected(detail::posix::last_error());
  }
  RELOCO_UNSAFE("kqueue has just returned kq, which nothing else closes; ev is a live local that kevent only reads") {
    owned_c_fd queue = owned_c_fd::from_raw(kq);
    (void)::fcntl(kq, F_SETFD, FD_CLOEXEC);
    struct ::kevent ev{};
    ev.ident = static_cast<decltype(ev.ident)>(pid);
    ev.filter = EVFILT_PROC;
    ev.flags = EV_ADD;
    ev.fflags = NOTE_EXIT;
    int rc = 0;
    do {
      rc = ::kevent(kq, &ev, 1, nullptr, 0, nullptr);
    } while (rc < 0 && errno == EINTR);
    if (rc < 0) {
      return reloco::unexpected(errno == ESRCH ? error::no_child_process : detail::posix::last_error());
    }
    return queue;
  }
#else
  (void)pid;
  return reloco::unexpected(error::unsupported_operation);
#endif
}

} // namespace reloco::io::detail::fd
