// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pipe.hpp
 * @brief `make_pipe`: a pipe as two descriptors that close themselves. Empty unless `RELOCO_HAS_POSIX_OS`.
 */

#include "syscall.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../array.hpp"

namespace reloco::posix {

/** @brief The two ends of a pipe: what is written to `writer` is read from `reader`. */
struct pipe_ends {
  owned_c_fd reader;
  owned_c_fd writer;
};

/**
 * @brief A new pipe, both ends close-on-exec. Reading reports the end of the file once every writer is closed; writing
 * with no reader left raises `SIGPIPE`, or fails with `error::broken_pipe` where the program ignores that signal.
 */
[[nodiscard]] inline result<pipe_ends> make_pipe() noexcept {
  RELOCO_FAULT_FAIL(fault::pipe_create, error::too_many_open_files);
  array<int, 2> fds{};
  int r = 0;
  RELOCO_UNSAFE("pipe fills the two elements of fds") {
#if defined(__APPLE__)
    r = ::pipe(fds.data());
#else
    r = ::pipe2(fds.data(), O_CLOEXEC);
#endif
  }
  if (r != 0) {
    return reloco::unexpected(from_errno(errno));
  }
  RELOCO_UNSAFE("pipe returned two new descriptors, each owned once here") {
    pipe_ends ends{owned_c_fd::from_raw(fds[0]), owned_c_fd::from_raw(fds[1])};
#if defined(__APPLE__)
    if (const result<void> set = detail::set_close_on_exec(ends.reader.borrow()); !set) {
      return reloco::unexpected(set.error());
    }
    if (const result<void> set = detail::set_close_on_exec(ends.writer.borrow()); !set) {
      return reloco::unexpected(set.error());
    }
#endif
    return ends;
  }
}

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
