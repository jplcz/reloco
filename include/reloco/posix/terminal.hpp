// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file terminal.hpp
 * @brief Terminal queries, and `terminal_mode`, which changes a terminal's mode and puts the old one back. Empty unless
 * `RELOCO_HAS_POSIX_OS`.
 */

#include "syscall.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../optional.hpp"
#include <sys/ioctl.h>
#include <termios.h>
#include <utility>

namespace reloco::posix {

/** @brief Whether @p fd is a terminal (Rust's `IsTerminal`). */
[[nodiscard]] inline bool is_terminal(c_fd fd) noexcept { return ::isatty(fd.as_raw()) == 1; }

/** @brief A terminal's size in characters; both are 0 when it does not know. */
struct terminal_size {
  unsigned columns = 0;
  unsigned rows = 0;
};

/** @brief The size of the terminal @p fd; `error::not_a_tty` if it is something else. */
[[nodiscard]] inline result<terminal_size> get_terminal_size(c_fd fd) noexcept {
  struct winsize size = {};
  int r = 0;
  RELOCO_UNSAFE("TIOCGWINSZ fills a winsize") { r = ::ioctl(fd.as_raw(), TIOCGWINSZ, &size); }
  if (r != 0) {
    return reloco::unexpected(from_errno(errno));
  }
  return terminal_size{size.ws_col, size.ws_row};
}

/**
 * @brief Holds a terminal in a changed mode; the destructor restores the mode it had.
 *
 * It borrows the descriptor, which stays open that long. Nothing restores the mode if the process is killed or calls
 * `_exit`. Keep one per terminal at a time, or end them in reverse order.
 */
class RELOCO_POINTER [[nodiscard]] terminal_mode {
public:
  /** @brief Raw mode: every key arrives at once and unprocessed, without echo, signals or output processing. */
  static result<terminal_mode> raw(c_fd terminal RELOCO_LIFETIMEBOUND) noexcept {
    return change(terminal, [](struct termios &mode) noexcept {
      RELOCO_UNSAFE("cfmakeraw edits the live termios it is given") { ::cfmakeraw(&mode); }
    });
  }

  /** @brief Lines are read as usual, but what is typed does not show: for passwords. */
  static result<terminal_mode> without_echo(c_fd terminal RELOCO_LIFETIMEBOUND) noexcept {
    return change(terminal, [](struct termios &mode) noexcept { mode.c_lflag &= ~static_cast<tcflag_t>(ECHO); });
  }

  terminal_mode(terminal_mode &&other) noexcept
      : terminal_(other.terminal_), before_(std::exchange(other.before_, nullopt)) {}
  terminal_mode &operator=(terminal_mode &&) = delete;
  terminal_mode(const terminal_mode &) = delete;
  terminal_mode &operator=(const terminal_mode &) = delete;
  ~terminal_mode() { (void)restore(); }

  /** @brief Restores the mode now, reporting a failure the destructor would drop; a no-op the second time. */
  result<void> restore() noexcept {
    const optional<struct termios> before = std::exchange(before_, nullopt);
    if (!before) {
      return {};
    }
    return set(terminal_, *before);
  }

private:
  terminal_mode(c_fd terminal RELOCO_LIFETIMEBOUND, const struct termios &before) noexcept
      : terminal_(terminal), before_(before) {}

  template <typename Edit> static result<terminal_mode> change(c_fd terminal RELOCO_LIFETIMEBOUND, Edit edit) noexcept {
    struct termios before = {};
    int r = 0;
    RELOCO_UNSAFE("tcgetattr fills before") { r = ::tcgetattr(terminal.as_raw(), &before); }
    if (r != 0) {
      return reloco::unexpected(from_errno(errno));
    }
    struct termios wanted = before;
    edit(wanted);
    // Made first: tcsetattr may fail after making some of the changes.
    terminal_mode guard(terminal, before);
    if (const result<void> done = set(terminal, wanted); !done) {
      return reloco::unexpected(done.error());
    }
    return guard;
  }

  static result<void> set(c_fd terminal, const struct termios &mode) noexcept {
    return detail::check(detail::retry([&]() noexcept {
      RELOCO_UNSAFE("tcsetattr reads mode") { return ::tcsetattr(terminal.as_raw(), TCSAFLUSH, &mode); }
    }));
  }

  c_fd terminal_;
  optional<struct termios> before_; // empty once restored or moved from
};

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
