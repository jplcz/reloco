// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file posix/serial_port.hpp
 * @brief A serial port: opened, with its speed and format. To read and write it on a reactor, see `io/serial_port.hpp`.
 *
 * @code
 * reloco::serial_settings how;
 * how.baud = 19200;
 * how.parity = reloco::serial_parity::even;
 * auto port = reloco::posix::serial_port::open("/dev/ttyUSB0", how);     // result
 * @endcode
 *
 * - Nobody else can open it as long as it is open here (`busy`), except the superuser.
 * - It does not wait: reading and writing give `try_again`. Bytes come and go as they are.
 * - Any speed can be given that the hardware can do. A few adapters take the nearest one that they can, and only
 *   `baud()` tells, if at all. On Linux for MIPS, PowerPC, SPARC and Alpha, only the usual speeds.
 * - On macOS, use `/dev/cu.NAME`: `/dev/tty.NAME` waits for a modem.
 *
 * Empty unless `RELOCO_HAS_POSIX_OS`.
 */

#include "syscall.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../serial_settings.hpp"
#include "../span.hpp"
#include "../string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

#include <sys/ioctl.h>
#include <termios.h>

#if defined(__APPLE__)
#include <IOKit/serial/ioss.h>
#endif

namespace reloco::posix {

namespace detail {

#if defined(__linux__)

/** @brief The number that stands for a usual speed; `B0` if it is none of them. */
[[nodiscard]] inline speed_t speed_code(std::uint32_t baud) noexcept {
  struct known {
    std::uint32_t baud;
    speed_t code;
  };
  static constexpr array<known, 24> all{{
      {1200, B1200},       {2400, B2400},       {4800, B4800},       {9600, B9600},       {19200, B19200},
      {38400, B38400},     {57600, B57600},     {115200, B115200},   {230400, B230400},   {460800, B460800},
      {500000, B500000},   {576000, B576000},   {921600, B921600},   {1000000, B1000000}, {1152000, B1152000},
      {1500000, B1500000}, {2000000, B2000000}, {2500000, B2500000}, {3000000, B3000000}, {3500000, B3500000},
      {4000000, B4000000}, {300, B300},         {600, B600},         {110, B110},
  }};
  for (const known &k : all) {
    if (k.baud == baud) {
      return k.code;
    }
  }
  return B0;
}

#if defined(__x86_64__) || defined(__i386__) || defined(__arm__) || defined(__aarch64__) || defined(__riscv) ||        \
    defined(__loongarch__) || defined(__s390__)
#define RELOCO_DETAIL_HAS_TERMIOS2 1

/** @brief The kernel's `struct termios2` on these architectures. Its header cannot be used along with `termios.h`. */
struct kernel_termios2 {
  std::uint32_t input;
  std::uint32_t output;
  std::uint32_t control;
  std::uint32_t local;
  std::uint8_t line;
  array<std::uint8_t, 19> characters;
  std::uint32_t input_speed;
  std::uint32_t output_speed;
};
static_assert(sizeof(kernel_termios2) == 44, "serial_port: not the kernel's layout");
inline constexpr unsigned long get_termios2 = _IOR('T', 0x2A, kernel_termios2);
inline constexpr unsigned long set_termios2 = _IOW('T', 0x2B, kernel_termios2);
inline constexpr std::uint32_t speed_mask = 0x100F;  // CBAUD
inline constexpr std::uint32_t speed_other = 0x1000; // BOTHER: the speed is in the two numbers

[[nodiscard]] inline result<kernel_termios2> read_termios2(c_fd fd) noexcept {
  kernel_termios2 t{};
  RELOCO_UNSAFE("the call fills t, whose layout is the kernel's") {
    if (const auto r = check(::ioctl(fd.as_raw(), get_termios2, &t)); !r) {
      return reloco::unexpected(r.error());
    }
  }
  return t;
}
[[nodiscard]] inline result<void> set_any_speed(c_fd fd, std::uint32_t baud) noexcept {
  auto t = read_termios2(fd);
  if (!t) {
    return reloco::unexpected(t.error());
  }
  t->control = (t->control & ~(speed_mask | speed_mask << 16U)) | speed_other; // 0 for input: that of the output
  t->input_speed = baud;
  t->output_speed = baud;
  RELOCO_UNSAFE("the call reads t, whose layout is the kernel's") {
    return check(::ioctl(fd.as_raw(), set_termios2, &*t));
  }
}
#endif

#endif // __linux__

} // namespace detail

/** @brief An open serial port; see the file comment. */
class RELOCO_OWNER serial_port {
public:
  static constexpr std::size_t max_path = 192;

  /** @brief Opens the port @p path. `not_a_tty` if it is something else, `invalid_argument` if there are no such
   * settings, `unsupported_operation` if the port cannot do them. */
  [[nodiscard]] static result<serial_port> open(string_view path, const serial_settings &how = {}) noexcept {
    auto fd = open_file(path);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    return adopt(std::move(*fd), how);
  }
  /** @brief One that was opened elsewhere. */
  [[nodiscard]] static result<serial_port> adopt(owned_c_fd fd, const serial_settings &how = {}) noexcept {
    const int flags = ::fcntl(fd.borrow().as_raw(), F_GETFL);
    if (const auto r = detail::check(flags < 0 ? flags : ::fcntl(fd.borrow().as_raw(), F_SETFL, flags | O_NONBLOCK));
        !r) {
      return reloco::unexpected(r.error());
    }
    serial_port port(std::move(fd));
    if (const auto r = port.set(how); !r) {
      return reloco::unexpected(r.error());
    }
    // Only now, as it is `not_a_tty` for a file.
    if (const auto r = detail::check(::ioctl(port.borrow().as_raw(), TIOCEXCL)); !r) {
      return reloco::unexpected(r.error());
    }
    return port;
  }

  /** @brief Changes speed and format, for what is not sent yet, too: let the other side answer first. After an error,
   * some of it may have changed. */
  [[nodiscard]] result<void> set(const serial_settings &how) const noexcept {
    if (!how.is_valid()) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto wanted = read_mode();
    if (!wanted) {
      return reloco::unexpected(wanted.error());
    }
    set_format(*wanted, how);
    const bool usual = set_usual_speed(*wanted, how.baud);
    if (const auto r = write_mode(*wanted); !r) { // some C libraries look themselves whether it was done
      return r.error() == error::invalid_argument ? result<void>(reloco::unexpected(error::unsupported_operation)) : r;
    }
    if (const auto r = check_format(wanted->c_cflag); !r) {
      return r;
    }
    return usual ? result<void>() : set_unusual_speed(how.baud);
  }
  /** @brief The speed it really has, where the system tells. */
  [[nodiscard]] result<std::uint32_t> baud() const noexcept {
#if defined(RELOCO_DETAIL_HAS_TERMIOS2)
    const auto t = detail::read_termios2(borrow());
    if (!t) {
      return reloco::unexpected(t.error());
    }
    return t->output_speed;
#elif defined(__linux__)
    return reloco::unexpected(error::unsupported_operation);
#else
    const auto mode = read_mode();
    if (!mode) {
      return reloco::unexpected(mode.error());
    }
    return static_cast<std::uint32_t>(::cfgetospeed(&*mode));
#endif
  }

  /** @brief The wire that says whether we are here. Opening the port sets it. */
  [[nodiscard]] result<void> set_dtr(bool on) const noexcept { return set_wire(TIOCM_DTR, on); }
  /** @brief The wire that says whether we can receive; the port's own with `serial_flow::rts_cts`. */
  [[nodiscard]] result<void> set_rts(bool on) const noexcept { return set_wire(TIOCM_RTS, on); }
  [[nodiscard]] result<serial_lines> lines() const noexcept {
    int bits = 0;
    RELOCO_UNSAFE("the call fills the int") {
      if (const auto r = detail::check(::ioctl(borrow().as_raw(), TIOCMGET, &bits)); !r) {
        return reloco::unexpected(r.error());
      }
    }
    return serial_lines{(bits & TIOCM_CTS) != 0, (bits & TIOCM_DSR) != 0, (bits & TIOCM_CAR) != 0,
                        (bits & TIOCM_RNG) != 0};
  }
  /** @brief Holds the line low, which is no byte, until it is called with `false`. */
  [[nodiscard]] result<void> set_break(bool on) const noexcept {
    return detail::check(::ioctl(borrow().as_raw(), on ? TIOCSBRK : TIOCCBRK));
  }
  [[nodiscard]] result<void> discard(serial_queue which) const noexcept {
    return detail::check(::tcflush(borrow().as_raw(), which == serial_queue::input    ? TCIFLUSH
                                                      : which == serial_queue::output ? TCOFLUSH
                                                                                      : TCIOFLUSH));
  }

  /** @brief For `poll`, and the operations of `io/fd_ops.hpp`. */
  [[nodiscard]] c_fd borrow() const noexcept RELOCO_LIFETIMEBOUND { return fd_.borrow(); }

private:
  explicit serial_port(owned_c_fd &&fd) noexcept : fd_(std::move(fd)) {}

  [[nodiscard]] RELOCO_NOINLINE static result<owned_c_fd> open_file(string_view path) noexcept {
    array<char, max_path> text{};
    if (!detail::is_c_text(path) || path.size() >= text.size()) {
      return reloco::unexpected(error::invalid_argument);
    }
    text.as_span().first(path.size()).copy_from(span<const char>(path));
    RELOCO_FAULT_FAIL(fault::serial_open, error::permission_denied);
    RELOCO_UNSAFE("text ends with a NUL, as path is shorter than it; open returns a new descriptor") {
      return detail::adopt(
          detail::retry([&]() noexcept { return ::open(text.data(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC); }));
    }
  }

  [[nodiscard]] RELOCO_NOINLINE result<struct termios> read_mode() const noexcept {
    struct termios mode = {};
    RELOCO_UNSAFE("tcgetattr fills mode") {
      if (const auto r = detail::check(::tcgetattr(borrow().as_raw(), &mode)); !r) {
#if defined(__APPLE__)
        // What macOS says for devices of other kinds, such as /dev/null; for a port that is gone it is ENXIO.
        if (r.error() == error::no_such_device) {
          return reloco::unexpected(error::not_a_tty);
        }
#endif
        return reloco::unexpected(r.error());
      }
    }
    return mode;
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> write_mode(const struct termios &mode) const noexcept {
    return detail::check(detail::retry([&]() noexcept {
      RELOCO_UNSAFE("tcsetattr reads mode") { return ::tcsetattr(borrow().as_raw(), TCSANOW, &mode); }
    }));
  }

  static constexpr tcflag_t format_bits = CSIZE | CSTOPB | PARENB | PARODD | CRTSCTS;
  RELOCO_NOINLINE static void set_format(struct termios &mode, const serial_settings &how) noexcept {
    RELOCO_UNSAFE("cfmakeraw edits the live termios it is given") { ::cfmakeraw(&mode); }
    mode.c_iflag &= ~static_cast<tcflag_t>(IXON | IXOFF | IXANY);
    if (how.flow == serial_flow::xon_xoff) {
      mode.c_iflag |= static_cast<tcflag_t>(IXON | IXOFF);
    }
    mode.c_cflag &= ~format_bits;
    mode.c_cflag |= static_cast<tcflag_t>(CREAD | CLOCAL); // without waiting for a modem
    mode.c_cflag |= static_cast<tcflag_t>(how.data_bits == 5   ? CS5
                                          : how.data_bits == 6 ? CS6
                                          : how.data_bits == 7 ? CS7
                                                               : CS8);
    if (how.stop_bits == serial_stop_bits::two) {
      mode.c_cflag |= static_cast<tcflag_t>(CSTOPB);
    }
    if (how.parity != serial_parity::none) {
      mode.c_cflag |= static_cast<tcflag_t>(how.parity == serial_parity::odd ? PARENB | PARODD : PARENB);
      mode.c_iflag |= static_cast<tcflag_t>(INPCK);
    }
    if (how.flow == serial_flow::rts_cts) {
      mode.c_cflag |= static_cast<tcflag_t>(CRTSCTS);
    }
    mode.c_cc[VMIN] = 1; // with 0, no bytes would look like the end
    mode.c_cc[VTIME] = 0;
  }
  /** @brief tcsetattr is content if it could do some of it. */
  [[nodiscard]] RELOCO_NOINLINE result<void> check_format(tcflag_t wanted) const noexcept {
    const auto now = read_mode();
    if (!now) {
      return reloco::unexpected(now.error());
    }
    if (((now->c_cflag ^ wanted) & format_bits) != 0) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return {};
  }

  /** @brief Puts the speed into @p mode; whether it can be there. */
  [[nodiscard]] static bool set_usual_speed(struct termios &mode, std::uint32_t baud) noexcept {
#if defined(__linux__)
    const speed_t code = detail::speed_code(baud);
    const bool usual = code != B0;
    const speed_t speed = usual ? code : B38400; // which every port can do, until the right one is set
#elif defined(__APPLE__)
    const bool usual = baud <= 230400;
    const speed_t speed = usual ? static_cast<speed_t>(baud) : B9600;
#else
    const bool usual = true; // a speed is just its number
    const speed_t speed = static_cast<speed_t>(baud);
#endif
    RELOCO_UNSAFE("the calls edit the live termios they are given") {
      (void)::cfsetispeed(&mode, speed);
      (void)::cfsetospeed(&mode, speed);
    }
    return usual;
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> set_unusual_speed([[maybe_unused]] std::uint32_t baud) const noexcept {
#if defined(RELOCO_DETAIL_HAS_TERMIOS2)
    return detail::set_any_speed(borrow(), baud);
#elif defined(__APPLE__)
    speed_t speed = baud;
    RELOCO_UNSAFE("the call reads the speed_t") {
      return detail::check(::ioctl(borrow().as_raw(), IOSSIOSPEED, &speed));
    }
#else
    return reloco::unexpected(error::unsupported_operation);
#endif
  }

  [[nodiscard]] result<void> set_wire(int bit, bool on) const noexcept {
    RELOCO_UNSAFE("the call reads the int") {
      return detail::check(::ioctl(borrow().as_raw(), on ? TIOCMBIS : TIOCMBIC, &bit));
    }
  }

  owned_c_fd fd_;
};

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
