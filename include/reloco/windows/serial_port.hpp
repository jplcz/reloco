// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file windows/serial_port.hpp
 * @brief A serial port of Windows: opened, with its speed and format. To read and write it on a reactor, see
 * `io/serial_port.hpp`.
 *
 * @code
 * auto port = reloco::windows::serial_port::open("COM3", {19200});       // result
 * @endcode
 *
 * - Nobody else can open it as long as it is open here (`permission_denied`).
 * - It is opened for overlapped requests, as `iocp_platform` needs. Bytes come and go as they are.
 *
 * Empty unless `RELOCO_HAS_WINDOWS_SERIAL`.
 */

#include "error.hpp"

#if defined(_WIN32) && !defined(RELOCO_KERNEL)
#define RELOCO_HAS_WINDOWS_SERIAL 1

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../fault_points.hpp"
#include "../lifetime.hpp"
#include "../serial_settings.hpp"
#include "../span.hpp"
#include "../string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::windows {

/** @brief An open serial port; see the file comment. */
class RELOCO_OWNER serial_port {
public:
  /** @brief Opens the port @p name, such as `COM3`. `invalid_argument` if there are no such settings, or the port
   * cannot do them. */
  [[nodiscard]] static result<serial_port> open(string_view name, const serial_settings &how = {}) noexcept {
    constexpr string_view devices = R"(\\.\)"; // needed from COM10 on
    array<char, 64> text{};
    if (name.empty() || name.find('\0') != string_view::npos || devices.size() + name.size() >= text.size()) {
      return reloco::unexpected(error::invalid_argument);
    }
    text.as_span().first(devices.size()).copy_from(span<const char>(devices));
    text.as_span().subspan(devices.size(), name.size()).copy_from(span<const char>(name));
    RELOCO_FAULT_FAIL(fault::serial_open, error::permission_denied);
    RELOCO_UNSAFE("text ends with a NUL, as it is longer than what was copied; the handle is new") {
      const HANDLE h = ::CreateFileA(text.data(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_OVERLAPPED, nullptr);
      if (h == INVALID_HANDLE_VALUE) {
        return last_error();
      }
      serial_port port(h);
      if (const auto r = port.start(how); !r) {
        return reloco::unexpected(r.error());
      }
      return port;
    }
  }

  serial_port(serial_port &&other) noexcept : handle_(std::exchange(other.handle_, INVALID_HANDLE_VALUE)) {}
  serial_port &operator=(serial_port &&other) noexcept {
    if (this != &other) {
      close();
      handle_ = std::exchange(other.handle_, INVALID_HANDLE_VALUE);
    }
    return *this;
  }
  serial_port(const serial_port &) = delete;
  serial_port &operator=(const serial_port &) = delete;
  ~serial_port() { close(); }

  /** @brief Changes speed and format, for what is not sent yet, too: let the other side answer first. */
  [[nodiscard]] result<void> set(const serial_settings &how) const noexcept {
    if (!how.is_valid()) {
      return reloco::unexpected(error::invalid_argument);
    }
    DCB mode{};
    if (const auto r = read_mode(mode); !r) {
      return r;
    }
    mode.BaudRate = how.baud;
    mode.ByteSize = how.data_bits;
    mode.Parity = how.parity == serial_parity::none   ? BYTE{NOPARITY}
                  : how.parity == serial_parity::even ? BYTE{EVENPARITY}
                                                      : BYTE{ODDPARITY};
    mode.StopBits = how.stop_bits == serial_stop_bits::one ? BYTE{ONESTOPBIT} : BYTE{TWOSTOPBITS};
    mode.fBinary = 1;
    mode.fParity = how.parity != serial_parity::none ? 1 : 0;
    mode.fOutxCtsFlow = how.flow == serial_flow::rts_cts ? 1 : 0;
    mode.fOutxDsrFlow = 0;
    mode.fDsrSensitivity = 0;
    mode.fDtrControl = DTR_CONTROL_ENABLE;
    mode.fRtsControl = how.flow == serial_flow::rts_cts ? RTS_CONTROL_HANDSHAKE : RTS_CONTROL_ENABLE;
    mode.fOutX = how.flow == serial_flow::xon_xoff ? 1 : 0;
    mode.fInX = mode.fOutX;
    mode.fTXContinueOnXoff = 0;
    mode.XonChar = 0x11;
    mode.XoffChar = 0x13;
    mode.fErrorChar = 0;
    mode.fNull = 0;
    mode.fAbortOnError = 0; // or one bad byte would stop everything
    RELOCO_UNSAFE("the call reads mode") { return check(::SetCommState(handle_, &mode)); }
  }
  /** @brief The speed it really has. */
  [[nodiscard]] result<std::uint32_t> baud() const noexcept {
    DCB mode{};
    if (const auto r = read_mode(mode); !r) {
      return reloco::unexpected(r.error());
    }
    return std::uint32_t{mode.BaudRate};
  }

  /** @brief The wire that says whether we are here. Opening the port sets it. */
  [[nodiscard]] result<void> set_dtr(bool on) const noexcept { return call(on ? SETDTR : CLRDTR); }
  /** @brief The wire that says whether we can receive; the port's own with `serial_flow::rts_cts`. */
  [[nodiscard]] result<void> set_rts(bool on) const noexcept { return call(on ? SETRTS : CLRRTS); }
  [[nodiscard]] result<serial_lines> lines() const noexcept {
    DWORD bits = 0;
    RELOCO_UNSAFE("the call fills bits") {
      if (const auto r = check(::GetCommModemStatus(handle_, &bits)); !r) {
        return reloco::unexpected(r.error());
      }
    }
    return serial_lines{(bits & MS_CTS_ON) != 0, (bits & MS_DSR_ON) != 0, (bits & MS_RLSD_ON) != 0,
                        (bits & MS_RING_ON) != 0};
  }
  /** @brief Holds the line low, which is no byte, until it is called with `false`. */
  [[nodiscard]] result<void> set_break(bool on) const noexcept { return call(on ? SETBREAK : CLRBREAK); }
  [[nodiscard]] result<void> discard(serial_queue which) const noexcept {
    return check(::PurgeComm(handle_, which == serial_queue::input    ? PURGE_RXCLEAR
                                      : which == serial_queue::output ? PURGE_TXCLEAR
                                                                      : PURGE_RXCLEAR | PURGE_TXCLEAR));
  }

  /** @brief For calls not covered here; it stays open as long as this. */
  RELOCO_UNSAFE("callers do not close the handle, nor use it after the port is gone")
  [[nodiscard]] HANDLE as_raw() const noexcept RELOCO_LIFETIMEBOUND { return handle_; }

private:
  explicit serial_port(HANDLE h) noexcept : handle_(h) {}
  void close() noexcept {
    if (handle_ != INVALID_HANDLE_VALUE) {
      (void)::CloseHandle(handle_);
    }
  }

  [[nodiscard]] static reloco::unexpected<error> last_error() noexcept {
    return reloco::unexpected(from_code(::GetLastError()));
  }
  [[nodiscard]] static result<void> check(BOOL good) noexcept {
    if (good == 0) {
      return last_error();
    }
    return {};
  }
  [[nodiscard]] result<void> call(DWORD what) const noexcept { return check(::EscapeCommFunction(handle_, what)); }
  [[nodiscard]] result<void> read_mode(DCB &mode) const noexcept {
    mode.DCBlength = sizeof(mode);
    RELOCO_UNSAFE("the call fills mode, which knows its size") { return check(::GetCommState(handle_, &mode)); }
  }
  [[nodiscard]] result<void> start(const serial_settings &how) const noexcept {
    if (const auto r = set(how); !r) {
      return r;
    }
    // Reading takes what is there, or else waits for the first byte; writing takes as long as it does.
    COMMTIMEOUTS waits{};
    waits.ReadIntervalTimeout = MAXDWORD;
    waits.ReadTotalTimeoutMultiplier = MAXDWORD;
    waits.ReadTotalTimeoutConstant = MAXDWORD - 1;
    RELOCO_UNSAFE("the call reads waits") { return check(::SetCommTimeouts(handle_, &waits)); }
  }

  HANDLE handle_;
};

} // namespace reloco::windows

#else
#define RELOCO_HAS_WINDOWS_SERIAL 0
#endif
