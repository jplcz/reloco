// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file canopen.hpp
 * @brief CANopen (CiA 301) on CAN, which drives, sensors, lifts and medical devices speak: a device with its objects,
 * and a client that reads and writes those of others.
 *
 * @code
 * reloco::canopen::value<std::uint16_t> temperature;        // what others can read or write
 * reloco::canopen::value<std::uint32_t> limit;
 * const reloco::array<canopen::object, 3> all{
 *     canopen::object::constant(0x1000, 0, device_type),
 *     canopen::object::variable(0x2000, 0, temperature, canopen::access::read_only),
 *     canopen::object::variable(0x2001, 0, limit)};
 * canopen::object_table objects(all.as_span());
 *
 * const reloco::array<canopen::mapped, 1> parts{{{0x2000, 0, 2}}};
 * const reloco::array<canopen::pdo, 1> out{{{parts.as_span()}}};    // sent with send_pdo(0), on SYNC, or by time
 *
 * canopen::node_options options;
 * options.id = 5;                                           // 1 to 127
 * options.send = out.as_span();
 * canopen::node<canopen::object_table> node(objects, options);
 * node.start(now);
 *
 * while (auto f = node.transmit(now)) can_send(*f);         // whenever the bus can take a frame
 * auto event = node.receive(frame, now);                    // each frame that came: what it did
 * sleep_until(node.next_timeout());                         // or until a frame comes; then transmit again
 *
 * canopen::sdo_client client;                               // the other end
 * (void)client.read(5, 0x2000, 0, buffer);                  // then transmit, receive and next_timeout as above, until
 * auto size = client.status();                              // it is not `busy` any more
 * @endcode
 *
 * It does no I/O and has no clock, so it works in an interrupt handler, under any system, and in tests; it allocates
 * nothing.
 *
 * - The objects may also be a class of yours with the two functions of `object_table`, `read` and `write`. It says with
 *   its errors what is wrong: `not_found`, `out_of_bounds` (no such subindex), `permission_denied`, `bad_message` (the
 *   wrong size), `invalid_argument` (the value), `message_too_large`, `busy`.
 * - The device has 0x1001 (error register) and 0x1017 (heartbeat time) itself. What else a device must have, 0x1000 and
 *   0x1018, comes from the program.
 * - What the PDOs have in them is up to the program, and cannot be changed over the bus. Received ones are applied at
 *   once, also those that the sender sends on SYNC.
 * - SDO transfers are expedited or segmented; block transfers are refused, and clients then use segments.
 * - Resets are for the program to do: see `event`.
 */

#include "array.hpp"
#include "cell.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "isotp.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco::canopen {

/** @brief What a device does, as its heartbeat says. */
enum class state : std::uint8_t {
  booting = 0,
  stopped = 4,           ///< Only NMT commands and heartbeats.
  operational = 5,       ///< Everything.
  pre_operational = 127, ///< Everything but PDOs.
};

/** @brief What a master tells devices to do. */
enum class nmt_command : std::uint8_t {
  start = 0x01,
  stop = 0x02,
  enter_pre_operational = 0x80,
  reset_node = 0x81,
  reset_communication = 0x82,
};

namespace detail {
[[nodiscard]] inline std::uint32_t load(span<const std::byte> in) noexcept { // up to four bytes
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < in.size(); ++i) {
    v |= std::to_integer<std::uint32_t>(in[i]) << (8U * i);
  }
  return v;
}
inline void store(span<std::byte> out, std::uint32_t v) noexcept {
  for (std::size_t i = 0; i < out.size(); ++i) {
    out[i] = static_cast<std::byte>(v >> (8U * i) & 0xFFU);
  }
}
[[nodiscard]] inline can_frame make_frame(std::uint32_t id, span<const std::byte> data) noexcept {
  can_frame f;
  f.id = id;
  f.size = static_cast<std::uint8_t>(data.size());
  f.data.as_span().first(data.size()).copy_from(data);
  return f;
}
} // namespace detail

/** @brief For @p node, or 0 for all. */
[[nodiscard]] inline can_frame make_nmt(nmt_command command, std::uint8_t node = 0) noexcept {
  const array<std::byte, 2> data{static_cast<std::byte>(command), std::byte{node}};
  return detail::make_frame(0, data.as_span());
}
[[nodiscard]] inline can_frame make_sync() noexcept { return detail::make_frame(0x080, {}); }

struct heartbeat {
  std::uint8_t node{0};
  canopen::state state{canopen::state::booting}; ///< `booting`: it has just started.
};
/** @brief Who sent this heartbeat, if it is one. */
[[nodiscard]] inline optional<heartbeat> read_heartbeat(const can_frame &f) noexcept {
  if (f.extended || f.remote || f.size != 1 || f.id <= 0x700 || f.id > 0x77F) {
    return nullopt;
  }
  return heartbeat{static_cast<std::uint8_t>(f.id - 0x700),
                   static_cast<canopen::state>(std::to_integer<unsigned>(f.data[0]) & 0x7FU)};
}

struct emergency {
  std::uint8_t node{0};
  std::uint16_t code{0};     ///< 0: all is well again. 0x1000 anything, 0x2000 current, 0x3000 voltage, 0x4000 heat...
  std::uint8_t registers{0}; ///< The error register, 0x1001.
  array<std::byte, 5> details{};
};
/** @brief What went wrong with whom, if this is an emergency message. */
[[nodiscard]] inline optional<emergency> read_emergency(const can_frame &f) noexcept {
  if (f.extended || f.remote || f.size != 8 || f.id <= 0x080 || f.id > 0x0FF) {
    return nullopt;
  }
  emergency e;
  const span<const std::byte> data = f.bytes();
  e.node = static_cast<std::uint8_t>(f.id - 0x080);
  e.code = static_cast<std::uint16_t>(detail::load(data.first(2)));
  e.registers = std::to_integer<std::uint8_t>(data[2]);
  e.details.as_span().copy_from(data.subspan(3));
  return e;
}

// ---- objects ----

enum class access : std::uint8_t { read_only = 1, write_only = 2, read_write = 3 };

/** @brief A number as it is on the bus. The program and the bus share it, on one thread. */
template <typename T> class value {
  static_assert(std::is_integral_v<T> && sizeof(T) <= 8, "canopen::value: an integer");

public:
  value() noexcept = default;
  explicit value(T v) noexcept { set(v); }
  value(const value &) = delete;
  value &operator=(const value &) = delete;

  [[nodiscard]] T get() const noexcept {
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
      v |= std::to_integer<std::uint64_t>(bytes_[i].get()) << (8U * i);
    }
    return static_cast<T>(v);
  }
  void set(T v) const noexcept {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
      bytes_[i].set(static_cast<std::byte>(static_cast<std::uint64_t>(v) >> (8U * i) & 0xFFU));
    }
  }
  [[nodiscard]] span<const cell<std::byte>> cells() const noexcept RELOCO_LIFETIMEBOUND { return bytes_.as_span(); }

private:
  array<cell<std::byte>, sizeof(T)> bytes_{};
};

/** @brief A line of an `object_table`. */
struct RELOCO_POINTER object {
  std::uint16_t index{0};
  std::uint8_t subindex{0};
  canopen::access access{canopen::access::read_only};
  span<const cell<std::byte>> cells{}; ///< Of a variable.
  span<const std::byte> bytes{};       ///< Of a constant: numbers with the lowest byte first, or text.

  template <typename T>
  [[nodiscard]] static object variable(std::uint16_t index, std::uint8_t subindex,
                                       const value<T> &v RELOCO_LIFETIMEBOUND,
                                       canopen::access may = canopen::access::read_write) noexcept {
    return {index, subindex, may, v.cells(), {}};
  }
  [[nodiscard]] static object constant(std::uint16_t index, std::uint8_t subindex,
                                       span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
    return {index, subindex, canopen::access::read_only, {}, bytes};
  }
};

/** @brief The objects of a device that are simply memory. */
class RELOCO_POINTER object_table {
public:
  explicit object_table(span<const object> all RELOCO_LIFETIMEBOUND) noexcept : all_(all) {}

  /** @brief Copies the object into @p out; its size. */
  [[nodiscard]] result<std::size_t> read(std::uint16_t index, std::uint8_t subindex,
                                         span<std::byte> out) const noexcept {
    const auto at = find(index, subindex);
    if (!at) {
      return reloco::unexpected(at.error());
    }
    const object &o = all_[*at];
    if (o.access == access::write_only) {
      return reloco::unexpected(error::permission_denied);
    }
    const std::size_t size = o.cells.size() + o.bytes.size();
    if (size > out.size()) {
      return reloco::unexpected(error::message_too_large);
    }
    out.first(o.bytes.size()).copy_from(o.bytes);
    for (std::size_t i = 0; i < o.cells.size(); ++i) {
      out[i] = o.cells[i].get();
    }
    return size;
  }
  [[nodiscard]] result<void> write(std::uint16_t index, std::uint8_t subindex,
                                   span<const std::byte> data) const noexcept {
    const auto at = find(index, subindex);
    if (!at) {
      return reloco::unexpected(at.error());
    }
    const object &o = all_[*at];
    if (o.access == access::read_only || !o.bytes.empty()) {
      return reloco::unexpected(error::permission_denied);
    }
    if (data.size() != o.cells.size()) {
      return reloco::unexpected(error::bad_message);
    }
    for (std::size_t i = 0; i < data.size(); ++i) {
      o.cells[i].set(data[i]);
    }
    return {};
  }

private:
  [[nodiscard]] result<std::size_t> find(std::uint16_t index, std::uint8_t subindex) const noexcept {
    bool known = false;
    for (std::size_t i = 0; i < all_.size(); ++i) {
      if (all_[i].index == index) {
        if (all_[i].subindex == subindex) {
          return i;
        }
        known = true;
      }
    }
    return reloco::unexpected(known ? error::out_of_bounds : error::not_found);
  }

  span<const object> all_;
};

// ---- SDO: objects one at a time ----

/** @brief Why an SDO transfer was aborted. */
namespace abort_code {
inline constexpr std::uint32_t toggle = 0x05030000;
inline constexpr std::uint32_t timed_out = 0x05040000;
inline constexpr std::uint32_t unknown_command = 0x05040001;
inline constexpr std::uint32_t no_access = 0x06010000;
inline constexpr std::uint32_t write_only = 0x06010001;
inline constexpr std::uint32_t read_only = 0x06010002;
inline constexpr std::uint32_t no_object = 0x06020000;
inline constexpr std::uint32_t wrong_size = 0x06070010;
inline constexpr std::uint32_t too_long = 0x06070012;
inline constexpr std::uint32_t too_short = 0x06070013;
inline constexpr std::uint32_t no_subindex = 0x06090011;
inline constexpr std::uint32_t wrong_value = 0x06090030;
inline constexpr std::uint32_t general = 0x08000000;
inline constexpr std::uint32_t not_now = 0x08000022;
} // namespace abort_code

[[nodiscard]] constexpr std::uint32_t abort_code_of(error e, bool writing) noexcept {
  switch (e) {
  case error::not_found:
    return abort_code::no_object;
  case error::out_of_bounds:
    return abort_code::no_subindex;
  case error::permission_denied:
    return writing ? abort_code::read_only : abort_code::write_only;
  case error::bad_message:
    return abort_code::wrong_size;
  case error::message_too_large:
    return abort_code::too_long;
  case error::invalid_argument:
    return abort_code::wrong_value;
  case error::busy:
    return abort_code::not_now;
  default:
    return abort_code::general;
  }
}
[[nodiscard]] constexpr error error_of(std::uint32_t code) noexcept {
  switch (code) {
  case abort_code::no_object:
    return error::not_found;
  case abort_code::no_subindex:
    return error::out_of_bounds;
  case abort_code::no_access:
  case abort_code::write_only:
  case abort_code::read_only:
    return error::permission_denied;
  case abort_code::wrong_size:
  case abort_code::too_short:
    return error::bad_message;
  case abort_code::too_long:
    return error::message_too_large;
  case abort_code::wrong_value:
    return error::invalid_argument;
  case abort_code::not_now:
    return error::busy;
  case abort_code::timed_out:
    return error::timed_out;
  default:
    return error::protocol_error;
  }
}

namespace detail {

/** @brief The eight bytes of an SDO frame. */
[[nodiscard]] inline array<std::byte, 8> sdo_bytes(unsigned command, std::uint16_t index, std::uint8_t subindex,
                                                   std::uint32_t last = 0) noexcept {
  array<std::byte, 8> out{};
  out[0] = static_cast<std::byte>(command);
  store(out.as_span().subspan(1, 2), index);
  out[3] = std::byte{subindex};
  store(out.as_span().subspan(4), last);
  return out;
}
/** @brief A command that begins a transfer, with the data if it is not more than four bytes. */
[[nodiscard]] inline array<std::byte, 8> sdo_begin(unsigned command, std::uint16_t index, std::uint8_t subindex,
                                                   span<const std::byte> data) noexcept {
  if (data.empty() || data.size() > 4) {
    return sdo_bytes(command | 1U, index, subindex, static_cast<std::uint32_t>(data.size()));
  }
  const auto unused = static_cast<unsigned>(4 - data.size());
  return sdo_bytes(command | unused << 2U | 3U, index, subindex, load(data));
}
/** @brief The next seven bytes of @p data; moves @p at. */
[[nodiscard]] inline array<std::byte, 8> sdo_segment(span<const std::byte> data, std::size_t &at,
                                                     bool toggle) noexcept {
  const std::size_t n = std::min<std::size_t>(7, data.size() - at);
  array<std::byte, 8> out{};
  out.as_span().subspan(1, n).copy_from(data.subspan(at, n));
  at += n;
  out[0] = static_cast<std::byte>((toggle ? 0x10U : 0U) | (7U - n) << 1U | (at == data.size() ? 1U : 0U));
  return out;
}

/** @brief The server's side: answers one frame with one. */
template <std::size_t MaxObject> class sdo_server {
public:
  void reset() noexcept { doing_ = doing::nothing; }

  /** @brief The answer; nothing if there is none. @p written becomes true when an object was. */
  template <typename Objects>
  [[nodiscard]] optional<array<std::byte, 8>> answer(Objects &objects, span<const std::byte> in,
                                                     bool &written) noexcept {
    const auto command = std::to_integer<unsigned>(in[0]);
    if (command >> 5U == 1 || command >> 5U == 2) {
      index_ = static_cast<std::uint16_t>(load(in.subspan(1, 2)));
      subindex_ = std::to_integer<std::uint8_t>(in[3]);
      doing_ = doing::nothing;
    }
    switch (command >> 5U) {
    case 0:
      return doing_ == doing::writing ? next_in(objects, command, in, written) : fail(abort_code::unknown_command);
    case 1:
      return begin_in(objects, command, in, written);
    case 2:
      return begin_out(objects);
    case 3:
      if (doing_ != doing::reading) {
        return fail(abort_code::unknown_command);
      }
      return ((command & 0x10U) != 0) == toggle_ ? next_out() : fail(abort_code::toggle);
    case 4:
      doing_ = doing::nothing;
      return nullopt;
    default: // block transfers begin with an object, too
      index_ = static_cast<std::uint16_t>(load(in.subspan(1, 2)));
      subindex_ = std::to_integer<std::uint8_t>(in[3]);
      return fail(abort_code::unknown_command);
    }
  }
  [[nodiscard]] std::uint16_t index() const noexcept { return index_; }
  [[nodiscard]] std::uint8_t subindex() const noexcept { return subindex_; }

private:
  enum class doing : std::uint8_t { nothing, reading, writing };

  [[nodiscard]] array<std::byte, 8> fail(std::uint32_t code) noexcept {
    doing_ = doing::nothing;
    return sdo_bytes(0x80, index_, subindex_, code);
  }
  template <typename Objects> [[nodiscard]] array<std::byte, 8> begin_out(Objects &objects) noexcept {
    const auto n = objects.read(index_, subindex_, room_.as_span());
    if (!n) {
      return fail(abort_code_of(n.error(), false));
    }
    size_ = *n;
    at_ = 0;
    toggle_ = false;
    if (size_ == 0 || size_ > 4) {
      doing_ = doing::reading;
    }
    return sdo_begin(0x40, index_, subindex_, room_.as_span().first(size_));
  }
  [[nodiscard]] array<std::byte, 8> next_out() noexcept {
    std::size_t at = at_;
    const auto out = sdo_segment(room_.as_span().first(size_), at, toggle_);
    at_ = at;
    toggle_ = !toggle_;
    if (at_ == size_) {
      doing_ = doing::nothing;
    }
    return out;
  }
  template <typename Objects>
  [[nodiscard]] array<std::byte, 8> begin_in(Objects &objects, unsigned command, span<const std::byte> in,
                                             bool &written) noexcept {
    const bool has_size = (command & 1U) != 0;
    if ((command & 2U) != 0) {
      const std::size_t n = has_size ? 4 - (command >> 2U & 3U) : 4;
      return write(objects, index_, subindex_, in.subspan(4, n), 0x60, written);
    }
    size_ = has_size ? load(in.subspan(4)) : 0;
    if (size_ > MaxObject) {
      return fail(abort_code::too_long);
    }
    has_size_ = has_size;
    at_ = 0;
    toggle_ = false;
    doing_ = doing::writing;
    return sdo_bytes(0x60, index_, subindex_);
  }
  template <typename Objects>
  [[nodiscard]] array<std::byte, 8> next_in(Objects &objects, unsigned command, span<const std::byte> in,
                                            bool &written) noexcept {
    if (((command & 0x10U) != 0) != toggle_) {
      return fail(abort_code::toggle);
    }
    const std::size_t n = 7 - (command >> 1U & 7U);
    if (n > room_.size() - at_ || (has_size_ && n > size_ - at_)) {
      return fail(abort_code::too_long);
    }
    room_.as_span().subspan(at_, n).copy_from(in.subspan(1, n));
    at_ += n;
    const unsigned done = 0x20U | (toggle_ ? 0x10U : 0U);
    toggle_ = !toggle_;
    if ((command & 1U) != 0) {
      doing_ = doing::nothing;
      if (has_size_ && at_ != size_) {
        return fail(abort_code::too_short);
      }
      return write(objects, index_, subindex_, room_.as_span().first(at_), done, written);
    }
    return sdo_bytes(done, 0, 0);
  }
  template <typename Objects>
  [[nodiscard]] static array<std::byte, 8> write(Objects &objects, std::uint16_t index, std::uint8_t subindex,
                                                 span<const std::byte> data, unsigned done, bool &written) noexcept {
    if (const auto r = objects.write(index, subindex, data); !r) {
      return sdo_bytes(0x80, index, subindex, abort_code_of(r.error(), true));
    }
    written = true;
    return done == 0x60 ? sdo_bytes(done, index, subindex) : sdo_bytes(done, 0, 0);
  }

  std::uint16_t index_{0};
  std::uint8_t subindex_{0};
  doing doing_{doing::nothing};
  bool toggle_{false};
  bool has_size_{false};
  std::size_t size_{0};
  std::size_t at_{0};
  array<std::byte, MaxObject> room_{};
};

} // namespace detail

/** @brief Reads and writes the objects of other devices, one after the other; see the file comment. */
class RELOCO_POINTER sdo_client {
public:
  explicit sdo_client(duration timeout = duration::from_millis(500)) noexcept : timeout_(timeout) {}

  /** @brief Begins to read an object into @p room, which must stay until it is done. `busy` while another transfer goes
   * on, `invalid_argument` if there is no such node. */
  [[nodiscard]] result<void> read(std::uint8_t node, std::uint16_t index, std::uint8_t subindex,
                                  span<std::byte> room RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (const auto r = begin(node, index, subindex); !r) {
      return r;
    }
    in_ = room;
    out_ = {};
    writing_ = false;
    next_ = detail::sdo_bytes(0x40, index, subindex);
    return {};
  }
  /** @brief Begins to write @p data, which must stay until it is done. */
  [[nodiscard]] result<void> write(std::uint8_t node, std::uint16_t index, std::uint8_t subindex,
                                   span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (const auto r = begin(node, index, subindex); !r) {
      return r;
    }
    in_ = {};
    out_ = data;
    writing_ = true;
    next_ = detail::sdo_begin(0x20, index, subindex, data);
    return {};
  }

  /** @brief How large the object was, once it is done. `busy` before; `timed_out`; `message_too_large` if it had no
   * room; `not_found`, `permission_denied` and so on if the device says so, see also `abort_code`. */
  [[nodiscard]] result<std::size_t> status() const noexcept {
    return busy_ ? result<std::size_t>(reloco::unexpected(error::busy)) : outcome_;
  }
  /** @brief The code with which the last transfer was aborted, by either side; 0 if it was not. */
  [[nodiscard]] std::uint32_t abort_code() const noexcept { return code_; }

  /** @brief The next frame for the bus, if there is one now. Notices what took too long. */
  [[nodiscard]] optional<can_frame> transmit(instant now) noexcept {
    if (busy_ && !waits_ && now >= due_) {
      abort(abort_code::timed_out);
    }
    if (!waits_) {
      return nullopt;
    }
    waits_ = false;
    due_ = now + timeout_;
    return detail::make_frame(0x600U + node_, next_.as_span());
  }
  /** @brief Takes a frame that came; those that are not for this client are ignored. */
  void receive(const can_frame &f, instant now) noexcept {
    if (!busy_ || waits_ || f.extended || f.remote || f.size != 8 || f.id != 0x580U + node_) {
      return;
    }
    const span<const std::byte> in = f.bytes();
    const auto command = std::to_integer<unsigned>(in[0]);
    due_ = now + timeout_;
    if (command >> 5U == 4) {
      code_ = detail::load(in.subspan(4));
      end(reloco::unexpected(error_of(code_)));
      return;
    }
    if (!begun_ && (detail::load(in.subspan(1, 2)) != index_ || std::to_integer<unsigned>(in[3]) != subindex_)) {
      return; // of an old transfer
    }
    if (writing_) {
      written(command);
    } else if (!begun_) {
      begin_in(command, in);
    } else {
      next_in(command, in);
    }
  }
  /** @brief When `transmit` should be called at the latest; nothing: only after `read`, `write` or `receive`. */
  [[nodiscard]] optional<instant> next_timeout() const noexcept {
    return busy_ && !waits_ ? optional<instant>(due_) : optional<instant>();
  }

private:
  [[nodiscard]] result<void> begin(std::uint8_t node, std::uint16_t index, std::uint8_t subindex) noexcept {
    if (busy_ || waits_) {
      return reloco::unexpected(error::busy);
    }
    if (node == 0 || node > 127) {
      return reloco::unexpected(error::invalid_argument);
    }
    node_ = node;
    index_ = index;
    subindex_ = subindex;
    at_ = 0;
    size_ = 0;
    code_ = 0;
    begun_ = false;
    toggle_ = false;
    busy_ = true;
    waits_ = true;
    return {};
  }
  void end(result<std::size_t> how) noexcept {
    busy_ = false;
    in_ = {};
    out_ = {};
    outcome_ = std::move(how);
  }
  void abort(std::uint32_t code) noexcept {
    code_ = code;
    next_ = detail::sdo_bytes(0x80, index_, subindex_, code);
    waits_ = true;
    end(reloco::unexpected(error_of(code)));
  }

  void written(unsigned command) noexcept {
    if (!begun_) {
      if (command != 0x60) {
        abort(abort_code::unknown_command);
        return;
      }
      begun_ = true;
      if (!out_.empty() && out_.size() <= 4) {
        end(out_.size());
        return;
      }
    } else {
      if ((command & 0xEFU) != 0x20) {
        abort(abort_code::unknown_command);
        return;
      }
      if (((command & 0x10U) != 0) != toggle_) {
        abort(abort_code::toggle);
        return;
      }
      if (at_ == out_.size()) {
        end(at_);
        return;
      }
      toggle_ = !toggle_;
    }
    std::size_t at = at_;
    next_ = detail::sdo_segment(out_, at, toggle_);
    at_ = at;
    waits_ = true;
  }
  void begin_in(unsigned command, span<const std::byte> in) noexcept {
    if (command >> 5U != 2) {
      abort(abort_code::unknown_command);
      return;
    }
    const bool has_size = (command & 1U) != 0;
    if ((command & 2U) != 0) {
      const std::size_t n = has_size ? 4 - (command >> 2U & 3U) : 4;
      if (n > in_.size()) {
        too_large();
        return;
      }
      in_.first(n).copy_from(in.subspan(4, n));
      end(n);
      return;
    }
    size_ = has_size ? detail::load(in.subspan(4)) : 0;
    has_size_ = has_size;
    if (size_ > in_.size()) {
      too_large();
      return;
    }
    begun_ = true;
    next_ = detail::sdo_bytes(0x60, 0, 0);
    waits_ = true;
  }
  void next_in(unsigned command, span<const std::byte> in) noexcept {
    if (command >> 5U != 0) {
      abort(abort_code::unknown_command);
      return;
    }
    if (((command & 0x10U) != 0) != toggle_) {
      abort(abort_code::toggle);
      return;
    }
    const std::size_t n = 7 - (command >> 1U & 7U);
    if (n > in_.size() - at_) {
      too_large();
      return;
    }
    in_.subspan(at_, n).copy_from(in.subspan(1, n));
    at_ += n;
    if ((command & 1U) != 0) {
      if (has_size_ && at_ != size_) {
        abort(abort_code::wrong_size);
      } else {
        end(at_);
      }
      return;
    }
    toggle_ = !toggle_;
    next_ = detail::sdo_bytes(0x60U | (toggle_ ? 0x10U : 0U), 0, 0);
    waits_ = true;
  }
  void too_large() noexcept { abort(abort_code::too_long); }

  duration timeout_;
  std::uint8_t node_{0};
  std::uint8_t subindex_{0};
  std::uint16_t index_{0};
  bool busy_{false};
  bool waits_{false}; // next_, to be sent
  bool begun_{false};
  bool writing_{false};
  bool toggle_{false};
  bool has_size_{false};
  std::uint32_t code_{0};
  std::size_t at_{0};
  std::size_t size_{0};
  instant due_{};
  span<std::byte> in_{};
  span<const std::byte> out_{};
  array<std::byte, 8> next_{};
  result<std::size_t> outcome_{std::size_t{0}};
};

// ---- the device ----

/** @brief A part of a PDO: an object, or its first bytes. */
struct mapped {
  std::uint16_t index{0};
  std::uint8_t subindex{0};
  std::uint8_t size{0}; ///< In bytes.
};

/** @brief Up to 8 bytes of objects that are sent together, without being asked for one by one. */
struct RELOCO_POINTER pdo {
  span<const mapped> parts{};
  std::uint16_t id{0};     ///< Of the frame; 0: 0x180, 0x280, 0x380 and 0x480 and the node for those to send, 0x80 more
                           ///< for those to receive.
  std::uint8_t on_sync{0}; ///< To send: at every so many SYNC messages.
  duration period{};       ///< To send: every so often.
};

struct RELOCO_POINTER node_options {
  std::uint8_t id{1};                              ///< 1 to 127.
  duration heartbeat{duration::from_millis(1000)}; ///< Nothing: no heartbeats. Others can change it: 0x1017.
  bool starts_itself{false};                       ///< Goes on to `operational` without a master.
  span<const pdo> send{};                          ///< Up to 8.
  span<const pdo> receive{};                       ///< Up to 8.
};

/** @brief What a frame did to the device. */
struct event {
  enum class kind : std::uint8_t {
    state_changed,       ///< See `node::state`.
    reset_node,          ///< The master wants the device to restart.
    reset_communication, ///< And this: call `start`, with the parameters as after switching on.
    object_written,      ///< `index` and `subindex`, by SDO.
    pdo_received,        ///< Number `index` of `node_options::receive`.
    sync,
  };
  kind what{kind::sync};
  std::uint16_t index{0};
  std::uint8_t subindex{0};
};

/** @brief A CANopen device; see the file comment. By SDO, objects of up to @p MaxObject bytes. */
template <typename Objects, std::size_t MaxObject = 64> class RELOCO_POINTER node {
  static_assert(MaxObject >= 8, "canopen::node: there must be room for a number");

public:
  static constexpr std::size_t max_pdos = 8;

  node(Objects &objects RELOCO_LIFETIMEBOUND, const node_options &options RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : own_{objects, clamp_ms(options.heartbeat), 0}, options_(options) {
    options_.send = options_.send.first(std::min(options_.send.size(), max_pdos));
    options_.receive = options_.receive.first(std::min(options_.receive.size(), max_pdos));
    if (options_.id == 0 || options_.id > 127) {
      options_.id = 127;
    }
  }

  /** @brief Tells the others that we are there; then we are `pre_operational`, or `operational` if we start ourselves.
   */
  void start(instant now) noexcept {
    boots_ = true;
    server_.reset();
    answer_.reset();
    emergency_.reset();
    beat_due_ = now;
    enter(options_.starts_itself ? state::operational : state::pre_operational, now);
  }
  [[nodiscard]] canopen::state state() const noexcept { return state_; }

  /** @brief Sends number @p n of `node_options::send`, now or as soon as we are `operational`. `out_of_bounds`. */
  [[nodiscard]] result<void> send_pdo(std::size_t n) noexcept {
    if (n >= options_.send.size()) {
      return reloco::unexpected(error::out_of_bounds);
    }
    wanted_ |= 1U << n;
    return {};
  }
  /** @brief Tells everybody that something is wrong, or with code 0 that all is well. `e.node` is ours. `busy` while
   * the last one is not out. */
  [[nodiscard]] result<void> send_emergency(const emergency &e) noexcept {
    if (emergency_.has_value()) {
      return reloco::unexpected(error::busy);
    }
    own_.registers = e.registers;
    emergency_ = e;
    return {};
  }

  /** @brief The next frame for the bus, if there is one now. */
  [[nodiscard]] optional<can_frame> transmit(instant now) noexcept {
    if (boots_) {
      boots_ = false;
      beat_due_ = now + own_.period();
      return beat(state::booting);
    }
    if (state_ == state::booting) {
      return nullopt;
    }
    if (own_.heartbeat != 0 && (now >= beat_due_ || own_.changed)) {
      own_.changed = false;
      beat_due_ = now + own_.period();
      return beat(state_);
    }
    if (state_ == state::stopped) {
      return nullopt;
    }
    if (emergency_.has_value()) {
      return emergency_frame();
    }
    if (answer_.has_value()) {
      const can_frame f = detail::make_frame(0x580U + options_.id, answer_->as_span());
      answer_.reset();
      return f;
    }
    return state_ == state::operational ? pdo_frame(now) : optional<can_frame>();
  }

  /** @brief Takes a frame that came, and says what it did; nothing if it was not for us, or we only have to answer. */
  [[nodiscard]] optional<event> receive(const can_frame &f, instant now) noexcept {
    if (f.extended || f.remote || state_ == state::booting) {
      return nullopt;
    }
    const span<const std::byte> data = f.bytes();
    if (f.id == 0) {
      return data.size() == 2 && (data[1] == std::byte{0} || data[1] == std::byte{options_.id})
                 ? obey(static_cast<nmt_command>(data[0]), now)
                 : optional<event>();
    }
    if (state_ == state::stopped) {
      return nullopt;
    }
    if (f.id == 0x080) {
      sync();
      return event{};
    }
    if (f.id == 0x600U + options_.id && data.size() == 8) {
      bool written = false;
      answer_ = server_.answer(own_, data, written);
      return written ? optional<event>(event{event::kind::object_written, server_.index(), server_.subindex()})
                     : optional<event>();
    }
    return state_ == state::operational ? take_pdo(f.id, data) : optional<event>();
  }

  /** @brief When `transmit` should be called at the latest; nothing: only after another function. */
  [[nodiscard]] optional<instant> next_timeout() const noexcept {
    optional<instant> out;
    if (state_ == state::booting) {
      return out;
    }
    if (own_.heartbeat != 0) {
      out = beat_due_;
    }
    if (state_ == state::operational) {
      for (std::size_t i = 0; i < options_.send.size(); ++i) {
        if (options_.send[i].period != duration() && (!out.has_value() || pdo_due_[i] < *out)) {
          out = pdo_due_[i];
        }
      }
    }
    return out;
  }

private:
  /** @brief The program's objects, and those that the device has itself. */
  struct RELOCO_POINTER all_objects {
    Objects &others;
    std::uint16_t heartbeat;
    std::uint8_t registers;
    bool changed{false};

    [[nodiscard]] duration period() const noexcept { return duration::from_millis(heartbeat); }
    [[nodiscard]] result<std::size_t> read(std::uint16_t index, std::uint8_t subindex, span<std::byte> out) noexcept {
      const std::size_t size = index == 0x1017 ? 2 : index == 0x1001 ? 1 : 0;
      if (size == 0) {
        return others.read(index, subindex, out);
      }
      if (subindex != 0) {
        return reloco::unexpected(error::out_of_bounds);
      }
      if (size > out.size()) {
        return reloco::unexpected(error::message_too_large);
      }
      detail::store(out.first(size), size == 2 ? heartbeat : registers);
      return size;
    }
    [[nodiscard]] result<void> write(std::uint16_t index, std::uint8_t subindex, span<const std::byte> data) noexcept {
      if (index == 0x1001) {
        return reloco::unexpected(error::permission_denied);
      }
      if (index != 0x1017) {
        return others.write(index, subindex, data);
      }
      if (subindex != 0 || data.size() != 2) {
        return reloco::unexpected(subindex != 0 ? error::out_of_bounds : error::bad_message);
      }
      heartbeat = static_cast<std::uint16_t>(detail::load(data));
      changed = true;
      return {};
    }
  };

  [[nodiscard]] static std::uint16_t clamp_ms(duration d) noexcept {
    return static_cast<std::uint16_t>(std::min<std::uint64_t>(d.as_millis(), 0xFFFF));
  }
  [[nodiscard]] can_frame beat(canopen::state s) const noexcept {
    const array<std::byte, 1> data{static_cast<std::byte>(s)};
    return detail::make_frame(0x700U + options_.id, data.as_span());
  }
  [[nodiscard]] can_frame emergency_frame() noexcept {
    array<std::byte, 8> data{};
    detail::store(data.as_span().first(2), emergency_->code);
    data[2] = std::byte{emergency_->registers};
    data.as_span().subspan(3).copy_from(emergency_->details.as_span());
    emergency_.reset();
    return detail::make_frame(0x080U + options_.id, data.as_span());
  }

  void enter(canopen::state s, instant now) noexcept {
    state_ = s;
    if (s == state::operational) {
      wanted_ = 0;
      for (std::size_t i = 0; i < options_.send.size(); ++i) {
        pdo_due_[i] = now + options_.send[i].period;
        syncs_[i] = 0;
      }
    }
  }
  [[nodiscard]] optional<event> obey(nmt_command c, instant now) noexcept {
    canopen::state next = state::operational;
    switch (c) {
    case nmt_command::start:
      break;
    case nmt_command::stop:
      next = state::stopped;
      break;
    case nmt_command::enter_pre_operational:
      next = state::pre_operational;
      break;
    case nmt_command::reset_node:
      return event{event::kind::reset_node, 0, 0};
    case nmt_command::reset_communication:
      return event{event::kind::reset_communication, 0, 0};
    default:
      return nullopt;
    }
    if (next == state_) {
      return nullopt;
    }
    enter(next, now);
    return event{event::kind::state_changed, 0, 0};
  }

  void sync() noexcept {
    if (state_ != state::operational) {
      return;
    }
    for (std::size_t i = 0; i < options_.send.size(); ++i) {
      if (options_.send[i].on_sync != 0) {
        ++syncs_[i];
        if (syncs_[i] >= options_.send[i].on_sync) {
          syncs_[i] = 0;
          wanted_ |= 1U << i;
        }
      }
    }
  }
  [[nodiscard]] std::uint32_t id_of(const pdo &p, std::size_t n, std::uint32_t base) const noexcept {
    return p.id != 0 ? p.id : base + static_cast<std::uint32_t>(0x100 * n) + options_.id;
  }
  [[nodiscard]] optional<can_frame> pdo_frame(instant now) noexcept {
    for (std::size_t i = 0; i < options_.send.size(); ++i) {
      const pdo &p = options_.send[i];
      const bool late = p.period != duration() && now >= pdo_due_[i];
      if (!late && (wanted_ >> i & 1U) == 0) {
        continue;
      }
      wanted_ &= ~(1U << i);
      pdo_due_[i] = now + p.period;
      array<std::byte, 8> data{};
      span<std::byte> left = data.as_span();
      bool good = true;
      for (const mapped &m : p.parts) {
        good = good && m.size <= left.size() && put(m, left);
        left = good ? left.subspan(m.size) : left;
      }
      if (good) {
        const std::size_t size = data.size() - left.size();
        return detail::make_frame(id_of(p, i, 0x180), data.as_span().first(size));
      }
    }
    return nullopt;
  }
  [[nodiscard]] bool put(const mapped &m, span<std::byte> out) noexcept {
    array<std::byte, 8> bytes{};
    const auto n = own_.read(m.index, m.subindex, bytes.as_span());
    if (!n || *n < m.size) {
      return false;
    }
    out.first(m.size).copy_from(bytes.as_span().first(m.size));
    return true;
  }
  [[nodiscard]] optional<event> take_pdo(std::uint32_t id, span<const std::byte> data) noexcept {
    for (std::size_t i = 0; i < options_.receive.size(); ++i) {
      const pdo &p = options_.receive[i];
      if (id_of(p, i, 0x200) != id) {
        continue;
      }
      std::size_t size = 0;
      for (const mapped &m : p.parts) {
        size += m.size;
      }
      if (size > data.size()) {
        // "PDO not processed due to length error"
        emergency e;
        e.code = 0x8210;
        e.registers = static_cast<std::uint8_t>(own_.registers | 0x11U);
        (void)send_emergency(e);
        return nullopt;
      }
      for (const mapped &m : p.parts) {
        (void)own_.write(m.index, m.subindex, data.first(m.size)); // each for itself: one may refuse a value
        data = data.subspan(m.size);
      }
      return event{event::kind::pdo_received, static_cast<std::uint16_t>(i), 0};
    }
    return nullopt;
  }

  all_objects own_;
  node_options options_;
  detail::sdo_server<MaxObject> server_{};
  optional<array<std::byte, 8>> answer_{};
  optional<emergency> emergency_{};
  canopen::state state_{canopen::state::booting};
  bool boots_{false};
  instant beat_due_{};
  std::uint32_t wanted_{0}; // a bit for each PDO to send
  array<instant, max_pdos> pdo_due_{};
  array<std::uint8_t, max_pdos> syncs_{};
};

} // namespace reloco::canopen
