// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file syscall.hpp
 * @brief Helpers the headers in `reloco/posix/` share for calling the system. Empty unless `RELOCO_HAS_POSIX_OS`.
 */

#include "../c_fd.hpp"
#include "../detail/compat.hpp"
#include "../error.hpp"
#include "../fault_points.hpp"
#include "../lifetime.hpp"
#include "../string.hpp"
#include "../string_view.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../error_errno.hpp"
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace reloco::posix::detail {

/** @brief Calls @p call again for as long as a signal interrupts it. */
template <typename Call> [[nodiscard]] auto retry(Call call) noexcept {
  for (;;) {
    const auto r = call();
    if (r >= 0 || errno != EINTR) {
      return r;
    }
  }
}

/** @brief The outcome of a call that returned @p r, negative with `errno` set when it failed. */
[[nodiscard]] inline result<void> check(int r) noexcept {
  if (r < 0) {
    return reloco::unexpected(from_errno(errno));
  }
  return {};
}

/** @brief Whether @p text survives becoming a C string: it is not empty and holds no NUL, which would cut it short. */
[[nodiscard]] inline bool is_c_text(string_view text) noexcept {
  for (const char c : text) {
    if (c == '\0') {
      return false;
    }
  }
  return !text.empty();
}

/** @brief Owns the descriptor a system call returned, or reports `errno` if it is negative. */
RELOCO_UNSAFE("callers pass a new descriptor that nothing else closes, or a negative value with errno set")
[[nodiscard]] inline result<owned_c_fd> adopt(int fd) noexcept {
  if (fd < 0) {
    return reloco::unexpected(from_errno(errno));
  }
  RELOCO_UNSAFE("the caller passes a descriptor that nothing else closes") { return owned_c_fd::from_raw(fd); }
}

/** @brief Marks a descriptor close-on-exec, for systems whose creating call cannot. */
[[nodiscard]] inline result<void> set_close_on_exec(c_fd fd) noexcept {
  return check(::fcntl(fd.as_raw(), F_SETFD, FD_CLOEXEC));
}

} // namespace reloco::posix::detail

#endif // RELOCO_HAS_POSIX_OS
