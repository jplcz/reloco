// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file serial_settings.hpp
 * @brief How the two ends of a serial line talk: `serial_settings`, for `posix/serial_port.hpp` and
 * `windows/serial_port.hpp`.
 */

#include <cstdint>

namespace reloco {

enum class serial_parity : std::uint8_t { none, even, odd };
enum class serial_stop_bits : std::uint8_t { one, two };
/** @brief Who may ask the other side to wait, and how: not at all, with the wires RTS and CTS, or with the bytes 0x11
 * and 0x13, which then cannot be sent as data. */
enum class serial_flow : std::uint8_t { none, rts_cts, xon_xoff };

/** @brief The usual ones, 8 data bits without parity and one stop bit, unless told otherwise. */
struct serial_settings {
  std::uint32_t baud{115200};
  std::uint8_t data_bits{8}; ///< 5 to 8.
  serial_parity parity{serial_parity::none};
  serial_stop_bits stop_bits{serial_stop_bits::one};
  serial_flow flow{serial_flow::none};

  [[nodiscard]] constexpr bool is_valid() const noexcept { return baud != 0 && data_bits >= 5 && data_bits <= 8; }
};

/** @brief The wires that the other side drives. */
struct serial_lines {
  bool cts{false}; ///< It can receive.
  bool dsr{false}; ///< It is there.
  bool dcd{false}; ///< A modem has a connection.
  bool ri{false};  ///< A modem is called.
};

/** @brief Which bytes to throw away: those that came and were not read, and those that were not sent yet. */
enum class serial_queue : std::uint8_t { input, output, both };

} // namespace reloco
