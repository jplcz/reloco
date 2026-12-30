// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file modbus.hpp
 * @brief Modbus, both sides: requests and answers, and their frames on a serial line (RTU) and over TCP. It does no
 * I/O; `io/modbus.hpp` does that on a reactor.
 *
 * @code
 * // the client, or master
 * reloco::array<std::byte, modbus::max_frame> buffer;
 * auto frame = modbus::rtu::write(buffer, unit, modbus::read_holding_registers(100, 4).bytes());
 * ...
 * auto answer = modbus::rtu::read(received);                 // result<optional<frame>>: nothing if more is to come
 * auto registers = modbus::registers_in((*answer)->pdu, 4);  // result: big_endian_words
 * use(registers->at(0));
 *
 * // the server, or slave: yours are the three functions
 * struct pump {
 *   modbus::exception check(modbus::table t, std::uint16_t first, std::uint16_t count, bool write) const noexcept;
 *   std::uint16_t read(modbus::table t, std::uint16_t address) const noexcept;
 *   void write(modbus::table t, std::uint16_t address, std::uint16_t value) noexcept;
 * };
 * auto reply = modbus::serve(request_pdu, my_pump, out);                   // the answer's PDU
 * @endcode
 *
 * - Addresses are those on the wire, from 0: "register 40001" in a manual is the holding register 0.
 * - `serve` calls `check` once for the whole range, and only then reads or writes each item, so a request is done as a
 *   whole or not at all.
 * - A device that refuses says why: `exception`. The functions that read an answer give `permission_denied` then, and
 *   `exception_in` tells which it was.
 * - RTU frames have no size in them; on the line, silence ends them. `rtu::read` takes the size from what the frame
 *   says, so it also works where the silence is lost, as behind a USB adapter. `invalid_argument` means a function that
 *   it does not know, `bad_message` a wrong CRC: drop what came, and wait for silence.
 * - Modbus protects nothing: whoever reaches the port can switch everything.
 */

#include "array.hpp"
#include "crc.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::modbus {

inline constexpr std::size_t max_pdu = 253;   ///< A function code, and what belongs to it.
inline constexpr std::size_t max_frame = 260; ///< With what RTU or TCP put around it.

enum class function : std::uint8_t {
  read_coils = 1,
  read_discrete_inputs = 2,
  read_holding_registers = 3,
  read_input_registers = 4,
  write_single_coil = 5,
  write_single_register = 6,
  write_multiple_coils = 15,
  write_multiple_registers = 16,
  mask_write_register = 22,
  read_write_registers = 23,
};
enum class exception : std::uint8_t {
  none = 0,
  illegal_function = 1,
  illegal_address = 2,
  illegal_value = 3,
  device_failure = 4,
  acknowledge = 5, ///< It has begun, and will take long.
  device_busy = 6,
  parity_error = 8,
  gateway_unavailable = 10,
  gateway_no_answer = 11,
};
/** @brief The four kinds of data. Coils and discrete inputs are bits; the inputs can only be read. */
enum class table : std::uint8_t { coils, discrete_inputs, holding_registers, input_registers };

namespace detail {
inline void put_u16(span<std::byte> out, std::size_t at, unsigned v) noexcept {
  out[at] = static_cast<std::byte>(v >> 8U & 0xFFU);
  out[at + 1U] = static_cast<std::byte>(v & 0xFFU);
}
[[nodiscard]] inline std::uint16_t get_u16(span<const std::byte> in, std::size_t at) noexcept {
  return static_cast<std::uint16_t>(std::to_integer<unsigned>(in[at]) << 8U | std::to_integer<unsigned>(in[at + 1U]));
}
[[nodiscard]] constexpr std::size_t bytes_for(std::size_t bits) noexcept { return (bits + 7U) / 8U; }
} // namespace detail

/** @brief Registers as they are in a message. */
class RELOCO_POINTER big_endian_words {
public:
  explicit big_endian_words(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept : bytes_(bytes) {}
  [[nodiscard]] std::size_t size() const noexcept { return bytes_.size() / 2U; }
  [[nodiscard]] std::uint16_t at(std::size_t i) const noexcept { return detail::get_u16(bytes_, 2U * i); }
  /** @brief Two of them, as most devices have it: the upper half first. */
  [[nodiscard]] std::uint32_t at_u32(std::size_t i) const noexcept { return std::uint32_t{at(i)} << 16U | at(i + 1U); }

private:
  span<const std::byte> bytes_;
};
/** @brief Coils or discrete inputs as they are in a message. */
class RELOCO_POINTER packed_bits {
public:
  packed_bits(span<const std::byte> bytes RELOCO_LIFETIMEBOUND, std::size_t size) noexcept
      : bytes_(bytes), size_(size) {}
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] bool at(std::size_t i) const noexcept {
    return (std::to_integer<unsigned>(bytes_[i / 8U]) >> (i % 8U) & 1U) != 0;
  }

private:
  span<const std::byte> bytes_;
  std::size_t size_;
};

// ---- requests -----------------------------------------------------------------------------------------------------

/** @brief A request or answer without its frame. Made by the functions below; empty if they were asked for too much. */
class pdu {
public:
  constexpr pdu() noexcept = default;
  [[nodiscard]] span<const std::byte> bytes() const noexcept RELOCO_LIFETIMEBOUND {
    return bytes_.as_span().first(size_);
  }
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
  /** @brief Copies @p bytes, of which there may be `max_pdu`: a function that is not here, or an answer. */
  void assign(span<const std::byte> bytes) noexcept {
    size_ = bytes.size() < max_pdu ? bytes.size() : max_pdu;
    bytes_.as_span().first(size_).copy_from(bytes.first(size_));
  }

  [[nodiscard]] span<std::byte> make(function f, std::size_t size) noexcept RELOCO_LIFETIMEBOUND {
    size_ = size;
    bytes_[0] = static_cast<std::byte>(f);
    return bytes_.as_span().first(size);
  }

private:
  array<std::byte, max_pdu> bytes_{};
  std::size_t size_{0};
};

namespace detail {
[[nodiscard]] inline pdu short_request(function f, std::uint16_t a, std::uint16_t b) noexcept {
  pdu out;
  const span<std::byte> to = out.make(f, 5);
  put_u16(to, 1, a);
  put_u16(to, 3, b);
  return out;
}
[[nodiscard]] inline pdu read_request(function f, std::uint16_t first, std::uint16_t count, unsigned most) noexcept {
  return count == 0 || count > most ? pdu() : short_request(f, first, count);
}
} // namespace detail

/** @brief Up to 2000 coils from @p first on. */
[[nodiscard]] inline pdu read_coils(std::uint16_t first, std::uint16_t count) noexcept {
  return detail::read_request(function::read_coils, first, count, 2000);
}
[[nodiscard]] inline pdu read_discrete_inputs(std::uint16_t first, std::uint16_t count) noexcept {
  return detail::read_request(function::read_discrete_inputs, first, count, 2000);
}
/** @brief Up to 125 registers from @p first on. */
[[nodiscard]] inline pdu read_holding_registers(std::uint16_t first, std::uint16_t count) noexcept {
  return detail::read_request(function::read_holding_registers, first, count, 125);
}
[[nodiscard]] inline pdu read_input_registers(std::uint16_t first, std::uint16_t count) noexcept {
  return detail::read_request(function::read_input_registers, first, count, 125);
}
[[nodiscard]] inline pdu write_coil(std::uint16_t address, bool on) noexcept {
  return detail::short_request(function::write_single_coil, address, on ? 0xFF00 : 0);
}
[[nodiscard]] inline pdu write_register(std::uint16_t address, std::uint16_t value) noexcept {
  return detail::short_request(function::write_single_register, address, value);
}
/** @brief Up to 123 registers from @p first on. */
[[nodiscard]] inline pdu write_registers(std::uint16_t first, span<const std::uint16_t> values) noexcept {
  pdu out;
  if (values.empty() || values.size() > 123) {
    return out;
  }
  const span<std::byte> to = out.make(function::write_multiple_registers, 6 + 2 * values.size());
  detail::put_u16(to, 1, first);
  detail::put_u16(to, 3, static_cast<unsigned>(values.size()));
  to[5] = static_cast<std::byte>(2 * values.size());
  for (std::size_t i = 0; i < values.size(); ++i) {
    detail::put_u16(to, 6 + 2 * i, values[i]);
  }
  return out;
}
/** @brief Up to 1968 coils from @p first on. */
[[nodiscard]] inline pdu write_coils(std::uint16_t first, span<const bool> values) noexcept {
  pdu out;
  if (values.empty() || values.size() > 1968) {
    return out;
  }
  const span<std::byte> to = out.make(function::write_multiple_coils, 6 + detail::bytes_for(values.size()));
  detail::put_u16(to, 1, first);
  detail::put_u16(to, 3, static_cast<unsigned>(values.size()));
  to[5] = static_cast<std::byte>(detail::bytes_for(values.size()));
  for (std::size_t i = 0; i < values.size(); ++i) {
    to[6 + i / 8U] |= static_cast<std::byte>(values[i] ? 1U << (i % 8U) : 0U);
  }
  return out;
}
/** @brief Sets the register to `(old & keep) | (set & ~keep)`, in one step. */
[[nodiscard]] inline pdu mask_register(std::uint16_t address, std::uint16_t keep, std::uint16_t set) noexcept {
  pdu out;
  const span<std::byte> to = out.make(function::mask_write_register, 7);
  detail::put_u16(to, 1, address);
  detail::put_u16(to, 3, keep);
  detail::put_u16(to, 5, set);
  return out;
}

// ---- answers ------------------------------------------------------------------------------------------------------

/** @brief Why the device refused, or `none` if it did not. */
[[nodiscard]] inline exception exception_in(span<const std::byte> answer) noexcept {
  return answer.size() == 2 && std::to_integer<unsigned>(answer[0]) >= 0x80
             ? static_cast<exception>(std::to_integer<std::uint8_t>(answer[1]))
             : exception::none;
}
/** @brief Whether @p answer is one to @p request: `permission_denied` if the device refused, else `bad_message`. */
[[nodiscard]] inline result<void> check_answer(span<const std::byte> request, span<const std::byte> answer) noexcept {
  if (request.empty() || answer.size() < 2 ||
      (std::to_integer<unsigned>(answer[0]) & 0x7FU) != std::to_integer<unsigned>(request[0])) {
    return reloco::unexpected(error::bad_message);
  }
  if (std::to_integer<unsigned>(answer[0]) >= 0x80) {
    return reloco::unexpected(answer.size() == 2 ? error::permission_denied : error::bad_message);
  }
  bool good = false;
  switch (static_cast<function>(std::to_integer<std::uint8_t>(answer[0]))) {
  case function::read_coils:
  case function::read_discrete_inputs:
    good = request.size() == 5 && answer.size() == 2 + detail::bytes_for(detail::get_u16(request, 3)) &&
           std::to_integer<std::size_t>(answer[1]) == answer.size() - 2;
    break;
  case function::read_holding_registers:
  case function::read_input_registers:
  case function::read_write_registers:
    good = request.size() >= 5 && answer.size() == 2 + 2U * detail::get_u16(request, 3) &&
           std::to_integer<std::size_t>(answer[1]) == answer.size() - 2;
    break;
  case function::write_single_coil:
  case function::write_single_register:
  case function::write_multiple_coils:
  case function::write_multiple_registers:
  case function::mask_write_register: { // the beginning of the request, or all of it
    const std::size_t size = answer[0] == static_cast<std::byte>(function::mask_write_register) ? 7 : 5;
    good = answer.size() == size && request.size() >= size;
    for (std::size_t i = 0; good && i < size; ++i) {
      good = answer[i] == request[i];
    }
    break;
  }
  default:
    good = true; // a function of the device's own
  }
  return good ? result<void>() : reloco::unexpected(error::bad_message);
}
/** @brief The registers of an answer, which must be @p count of them. */
[[nodiscard]] inline result<big_endian_words> registers_in(span<const std::byte> answer RELOCO_LIFETIMEBOUND,
                                                           std::size_t count) noexcept {
  if (exception_in(answer) != exception::none) {
    return reloco::unexpected(error::permission_denied);
  }
  if (answer.size() != 2 + 2 * count || std::to_integer<std::size_t>(answer[1]) != 2 * count) {
    return reloco::unexpected(error::bad_message);
  }
  return big_endian_words(answer.subspan(2));
}
/** @brief The coils or discrete inputs of an answer, which must be @p count of them. */
[[nodiscard]] inline result<packed_bits> bits_in(span<const std::byte> answer RELOCO_LIFETIMEBOUND,
                                                 std::size_t count) noexcept {
  if (exception_in(answer) != exception::none) {
    return reloco::unexpected(error::permission_denied);
  }
  if (answer.size() != 2 + detail::bytes_for(count) ||
      std::to_integer<std::size_t>(answer[1]) != detail::bytes_for(count)) {
    return reloco::unexpected(error::bad_message);
  }
  return packed_bits(answer.subspan(2), count);
}

// ---- the server ---------------------------------------------------------------------------------------------------

namespace detail {
[[nodiscard]] inline span<const std::byte> refuse(span<std::byte> out RELOCO_LIFETIMEBOUND, std::byte f,
                                                  exception why) noexcept {
  out[0] = f | std::byte{0x80};
  out[1] = static_cast<std::byte>(why);
  return out.first(2);
}

/** @brief Where the items of a request are. */
struct range {
  std::uint16_t first{0};
  std::uint16_t count{0};
};
[[nodiscard]] inline range range_at(span<const std::byte> request, std::size_t at) noexcept {
  return {get_u16(request, at), get_u16(request, at + 2U)};
}
template <typename Device>
[[nodiscard]] exception may(const Device &device, table t, range r, unsigned most, bool write) noexcept {
  if (r.count == 0 || r.count > most) {
    return exception::illegal_value;
  }
  return r.first + unsigned{r.count} > 0x10000U ? exception::illegal_address : device.check(t, r.first, r.count, write);
}

template <typename Device>
[[nodiscard]] exception read_items(const Device &device, table t, range r, span<std::byte> out,
                                   std::size_t &size) noexcept {
  const bool bits = t == table::coils || t == table::discrete_inputs;
  if (const exception e = may(device, t, r, bits ? 2000U : 125U, false); e != exception::none) {
    return e;
  }
  const std::size_t bytes = bits ? bytes_for(r.count) : 2U * r.count;
  out[1] = static_cast<std::byte>(bytes);
  out.subspan(2, bytes).fill(std::byte{0});
  for (std::size_t i = 0; i < r.count; ++i) {
    const std::uint16_t v = device.read(t, static_cast<std::uint16_t>(r.first + i));
    if (!bits) {
      put_u16(out, 2 + 2 * i, v);
    } else if (v != 0) {
      out[2 + i / 8U] |= static_cast<std::byte>(1U << (i % 8U));
    }
  }
  size = 2 + bytes;
  return exception::none;
}

template <typename Device>
[[nodiscard]] exception answer(span<const std::byte> request, Device &device, span<std::byte> out,
                               std::size_t &size) noexcept {
  const auto f = static_cast<function>(std::to_integer<std::uint8_t>(request[0]));
  const bool five = request.size() == 5;
  switch (f) {
  case function::read_coils:
  case function::read_discrete_inputs:
  case function::read_holding_registers:
  case function::read_input_registers: {
    const table t = f == function::read_coils               ? table::coils
                    : f == function::read_discrete_inputs   ? table::discrete_inputs
                    : f == function::read_holding_registers ? table::holding_registers
                                                            : table::input_registers;
    return five ? read_items(device, t, range_at(request, 1), out, size) : exception::illegal_value;
  }
  case function::write_single_coil:
  case function::write_single_register: {
    if (!five) {
      return exception::illegal_value;
    }
    const bool coil = f == function::write_single_coil;
    const range r = range_at(request, 1); // the count is the value here
    if (coil && r.count != 0 && r.count != 0xFF00) {
      return exception::illegal_value;
    }
    const table t = coil ? table::coils : table::holding_registers;
    if (const exception e = device.check(t, r.first, 1, true); e != exception::none) {
      return e;
    }
    device.write(t, r.first, coil && r.count != 0 ? std::uint16_t{1} : r.count);
    size = 5;
    break;
  }
  case function::write_multiple_coils:
  case function::write_multiple_registers: {
    const bool coils = f == function::write_multiple_coils;
    if (request.size() < 6) {
      return exception::illegal_value;
    }
    const range r = range_at(request, 1);
    const std::size_t bytes = coils ? bytes_for(r.count) : 2U * r.count;
    if (request.size() != 6 + bytes || std::to_integer<std::size_t>(request[5]) != bytes) {
      return exception::illegal_value;
    }
    const table t = coils ? table::coils : table::holding_registers;
    if (const exception e = may(device, t, r, coils ? 1968U : 123U, true); e != exception::none) {
      return e;
    }
    for (std::size_t i = 0; i < r.count; ++i) {
      const unsigned v =
          coils ? std::to_integer<unsigned>(request[6 + i / 8U]) >> (i % 8U) & 1U : get_u16(request, 6 + 2 * i);
      device.write(t, static_cast<std::uint16_t>(r.first + i), static_cast<std::uint16_t>(v));
    }
    size = 5;
    break;
  }
  case function::mask_write_register: {
    if (request.size() != 7) {
      return exception::illegal_value;
    }
    const std::uint16_t address = get_u16(request, 1);
    if (const exception e = device.check(table::holding_registers, address, 1, true); e != exception::none) {
      return e;
    }
    const unsigned keep = get_u16(request, 3);
    const unsigned old = device.read(table::holding_registers, address);
    device.write(table::holding_registers, address,
                 static_cast<std::uint16_t>((old & keep) | (get_u16(request, 5) & ~keep)));
    size = 7;
    break;
  }
  case function::read_write_registers: { // writes first
    if (request.size() < 10) {
      return exception::illegal_value;
    }
    const range w = range_at(request, 5);
    if (request.size() != 10 + 2U * w.count || std::to_integer<std::size_t>(request[9]) != 2U * w.count) {
      return exception::illegal_value;
    }
    const range r = range_at(request, 1);
    exception e = may(device, table::holding_registers, w, 121, true);
    if (e == exception::none) {
      e = may(device, table::holding_registers, r, 125, false);
    }
    if (e != exception::none) {
      return e;
    }
    for (std::size_t i = 0; i < w.count; ++i) {
      device.write(table::holding_registers, static_cast<std::uint16_t>(w.first + i), get_u16(request, 10 + 2 * i));
    }
    return read_items(device, table::holding_registers, r, out, size);
  }
  default:
    return exception::illegal_function;
  }
  out.first(size).copy_from(request.first(size));
  return exception::none;
}
} // namespace detail

/** @brief Does what @p request asks of @p device, whose functions the file comment shows, and gives the answer, which
 * is in @p out: `max_pdu` bytes, and not the memory of the request. */
template <typename Device>
[[nodiscard]] result<span<const std::byte>> serve(span<const std::byte> request, Device &device,
                                                  span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
  if (request.empty()) {
    return reloco::unexpected(error::bad_message);
  }
  if (out.size() < max_pdu) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  std::size_t size = 0;
  out[0] = request[0];
  const exception e = detail::answer(request, device, out, size);
  return e == exception::none ? span<const std::byte>(out.first(size)) : detail::refuse(out, request[0], e);
}

// ---- frames -------------------------------------------------------------------------------------------------------

/** @brief A frame that came. */
struct RELOCO_POINTER frame {
  std::size_t consumed{0};      ///< Its size.
  std::uint8_t unit{0};         ///< The device: 1 to 247; 0 is for all of them, and none answers.
  std::uint16_t transaction{0}; ///< TCP only: the answer has that of its request.
  span<const std::byte> pdu{};
};

/** @brief On a serial line: the unit, the PDU, and a CRC. */
struct rtu {
  [[nodiscard]] static result<span<const std::byte>> write(span<std::byte> out RELOCO_LIFETIMEBOUND, std::uint8_t unit,
                                                           span<const std::byte> pdu,
                                                           std::uint16_t /*transaction*/ = 0) noexcept {
    if (pdu.empty() || pdu.size() > max_pdu) {
      return reloco::unexpected(error::invalid_argument);
    }
    const std::size_t size = 1 + pdu.size();
    if (out.size() < size + 2) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    out[0] = static_cast<std::byte>(unit);
    out.subspan(1, pdu.size()).copy_from(pdu);
    const std::uint16_t sum = crc16_modbus::compute(out.first(size));
    out[size] = static_cast<std::byte>(sum & 0xFFU); // the only number with its lower byte first
    out[size + 1U] = static_cast<std::byte>(sum >> 8U);
    return span<const std::byte>(out.first(size + 2));
  }
  /** @brief The frame at the beginning of @p in; nothing if it is not complete. Requests and answers differ in how
   * their size is known, so say which it is. */
  [[nodiscard]] static result<optional<frame>> read(span<const std::byte> in RELOCO_LIFETIMEBOUND,
                                                    bool answer = true) noexcept {
    const auto size = pdu_size(in, answer);
    if (!size) {
      return reloco::unexpected(size.error());
    }
    if (*size == 0 || in.size() < 3 || *size > in.size() - 3) {
      return optional<frame>();
    }
    const std::uint16_t sum = crc16_modbus::compute(in.first(*size + 1));
    if (in[*size + 1] != static_cast<std::byte>(sum & 0xFFU) || in[*size + 2] != static_cast<std::byte>(sum >> 8U)) {
      return reloco::unexpected(error::bad_message);
    }
    frame f;
    f.consumed = *size + 3;
    f.unit = std::to_integer<std::uint8_t>(in[0]);
    f.pdu = in.subspan(1, *size);
    return optional<frame>(f);
  }

private:
  /** @brief 0: too early to say. */
  [[nodiscard]] static result<std::size_t> pdu_size(span<const std::byte> in, bool answer) noexcept {
    if (in.size() < 2) {
      return std::size_t{0};
    }
    const auto code = std::to_integer<std::uint8_t>(in[1]);
    if (answer && code >= 0x80) {
      return std::size_t{2};
    }
    std::size_t count_at = 0; // where the number of the bytes that follow is, if the size is not fixed
    switch (static_cast<function>(code)) {
    case function::read_coils:
    case function::read_discrete_inputs:
    case function::read_holding_registers:
    case function::read_input_registers:
      if (!answer) {
        return std::size_t{5};
      }
      count_at = 2;
      break;
    case function::write_single_coil:
    case function::write_single_register:
      return std::size_t{5};
    case function::write_multiple_coils:
    case function::write_multiple_registers:
      if (answer) {
        return std::size_t{5};
      }
      count_at = 6;
      break;
    case function::mask_write_register:
      return std::size_t{7};
    case function::read_write_registers:
      count_at = answer ? 2 : 10;
      break;
    default:
      return reloco::unexpected(error::invalid_argument);
    }
    if (in.size() <= count_at) {
      return std::size_t{0};
    }
    const std::size_t size = count_at + std::to_integer<std::size_t>(in[count_at]);
    return size > max_pdu ? result<std::size_t>(reloco::unexpected(error::bad_message)) : result<std::size_t>(size);
  }
};

/** @brief Over TCP: a number for the transaction, the size and the unit, then the PDU. */
struct tcp {
  [[nodiscard]] static result<span<const std::byte>> write(span<std::byte> out RELOCO_LIFETIMEBOUND, std::uint8_t unit,
                                                           span<const std::byte> pdu,
                                                           std::uint16_t transaction = 0) noexcept {
    if (pdu.empty() || pdu.size() > max_pdu) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (out.size() < 7 + pdu.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    detail::put_u16(out, 0, transaction);
    detail::put_u16(out, 2, 0);
    detail::put_u16(out, 4, static_cast<unsigned>(pdu.size() + 1U));
    out[6] = static_cast<std::byte>(unit);
    out.subspan(7, pdu.size()).copy_from(pdu);
    return span<const std::byte>(out.first(7 + pdu.size()));
  }
  [[nodiscard]] static result<optional<frame>> read(span<const std::byte> in RELOCO_LIFETIMEBOUND,
                                                    bool /*answer*/ = true) noexcept {
    if (in.size() < 6) {
      return optional<frame>();
    }
    const std::size_t size = detail::get_u16(in, 4);
    if (detail::get_u16(in, 2) != 0 || size < 2 || size > max_pdu + 1) {
      return reloco::unexpected(error::bad_message);
    }
    if (in.size() < 6 + size) {
      return optional<frame>();
    }
    frame f;
    f.consumed = 6 + size;
    f.transaction = detail::get_u16(in, 0);
    f.unit = std::to_integer<std::uint8_t>(in[6]);
    f.pdu = in.subspan(7, size - 1);
    return optional<frame>(f);
  }
};

} // namespace reloco::modbus
