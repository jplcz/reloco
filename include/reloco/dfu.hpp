// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file dfu.hpp
 * @brief New firmware over USB, as `dfu-util` and others send it: the device's side of USB DFU 1.1, and the suffix of
 * DFU files.
 *
 * @code
 * struct my_target {                                                  // where the firmware goes
 *   // A piece of it, each `transfer_size` bytes long but the last. `offset` 0 begins a new one.
 *   reloco::result<void> write(std::size_t offset, reloco::span<const std::byte> piece) noexcept;
 *   reloco::result<void> finish(std::size_t size) noexcept;           // that was all: is it good?
 *   // Optional, to send the present one to the host: how many bytes there were, less than asked for at the end.
 *   reloco::result<std::size_t> read(std::size_t offset, reloco::span<std::byte> out) noexcept;
 * };
 * reloco::dfu_device<my_target> dfu(target);
 *
 * auto n = dfu.control(request, value, data);                         // each class request to the interface
 * dfu.bus_reset();                                                    // and these two when they happen
 * if (dfu.restart_wanted()) reboot();                                 // once the last answer is out
 * @endcode
 *
 * It knows no USB stack; structo's `usb/gadget_dfu.hpp` puts it on one. A device that only has this interface while it
 * takes firmware is in DFU mode; before that, it has `dfu_runtime`.
 *
 * - `write` gets each piece once, in order, and runs inside the control request: a flash that needs longer than the
 *   host waits (some seconds) should erase before.
 * - **A download is not to be trusted**: whoever has the USB port can send anything. Let `finish` check a signature, as
 *   `firmware_update.hpp` or `suit.hpp` do, before the firmware is started. The CRC of a DFU file is only against
 *   accidents, and `dfu-util` removes it.
 */

#include "array.hpp"
#include "crc.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief `bRequest` of the class requests. */
enum class dfu_request : std::uint8_t {
  detach = 0,
  download = 1,
  upload = 2,
  get_status = 3,
  clear_status = 4,
  get_state = 5,
  abort = 6,
};

/** @brief `bState`, without those of a device that is not in DFU mode. */
enum class dfu_state : std::uint8_t {
  idle = 2,
  download_sync = 3,
  download_idle = 5,
  manifest_sync = 6,
  manifest_wait_reset = 8,
  upload_idle = 9,
  error = 10,
};

/** @brief `bStatus`: what went wrong. */
enum class dfu_status : std::uint8_t {
  ok = 0x00,
  err_target = 0x01,   ///< The file is not for this device.
  err_file = 0x02,     ///< The file does not pass the vendor's check.
  err_write = 0x03,    ///< The memory cannot be written.
  err_verify = 0x07,   ///< It was written, but something else is there.
  err_address = 0x08,  ///< There is no such memory: the file is too long.
  err_not_done = 0x09, ///< The file ended too early.
  err_firmware = 0x0A, ///< The firmware that is there does not work.
  err_unknown = 0x0E,
  err_stalled_packet = 0x0F, ///< A request that makes no sense now.
};

/** @brief What the host shows for an error of the target. */
[[nodiscard]] constexpr dfu_status dfu_status_of(error e) noexcept {
  switch (e) {
  case error::not_found:
  case error::unsupported_operation:
    return dfu_status::err_target;
  case error::security_violation:
  case error::permission_denied:
  case error::bad_message:
    return dfu_status::err_file;
  case error::io_error:
    return dfu_status::err_write;
  case error::capacity_exceeded:
  case error::message_too_large:
  case error::out_of_bounds:
    return dfu_status::err_address;
  default:
    return dfu_status::err_unknown;
  }
}

/** @brief What the device can do; the host reads it from the functional descriptor. */
struct dfu_options {
  std::uint16_t transfer_size{1024};                   ///< Of a piece; the control endpoint must have room for it.
  duration detach_timeout{duration::from_millis(255)}; ///< How long the device waits for a bus reset after `detach`.
  bool can_upload{false};                              ///< Set by itself, if the target has `read`.
  bool tolerates_manifestation{false}; ///< It still answers after `finish`; if not, it waits to be restarted.
  bool will_detach{true};              ///< It leaves the bus by itself after `detach` and at the end.
};

/** @brief The DFU functional descriptor, behind that of the interface. Its class is 0xFE, its subclass 1, its protocol
 * 1 before `detach` and 2 in DFU mode. */
[[nodiscard]] constexpr array<std::uint8_t, 9> dfu_functional_descriptor(const dfu_options &options) noexcept {
  const auto attributes =
      static_cast<std::uint8_t>(1U | (options.can_upload ? 2U : 0U) | (options.tolerates_manifestation ? 4U : 0U) |
                                (options.will_detach ? 8U : 0U));
  const std::uint64_t wait = options.detach_timeout.as_millis();
  const auto ms = static_cast<std::uint16_t>(wait < 0xFFFF ? wait : 0xFFFF);
  return {9,
          0x21,
          attributes,
          static_cast<std::uint8_t>(ms & 0xFFU),
          static_cast<std::uint8_t>(ms >> 8U),
          static_cast<std::uint8_t>(options.transfer_size & 0xFFU),
          static_cast<std::uint8_t>(options.transfer_size >> 8U),
          0x10,
          0x01};
}

namespace detail {
template <typename Target, typename = void> struct dfu_can_read : std::false_type {};
template <typename Target>
struct dfu_can_read<Target, std::void_t<decltype(std::declval<Target &>().read(std::size_t{0}, span<std::byte>()))>>
    : std::true_type {};
} // namespace detail

/** @brief The device in DFU mode; see the file comment. */
template <typename Target> class RELOCO_POINTER dfu_device {
public:
  static constexpr bool can_upload = detail::dfu_can_read<Target>::value;

  explicit dfu_device(Target &target RELOCO_LIFETIMEBOUND, const dfu_options &options = {}) noexcept
      : target_(target), options_(options) {
    options_.can_upload = can_upload;
  }

  [[nodiscard]] const dfu_options &options() const noexcept RELOCO_LIFETIMEBOUND { return options_; }
  [[nodiscard]] dfu_state state() const noexcept { return state_; }
  [[nodiscard]] dfu_status status() const noexcept { return status_; }
  /** @brief How much of a download has come. */
  [[nodiscard]] std::size_t received() const noexcept { return at_; }
  /** @brief How many times a whole firmware came and the target took it. */
  [[nodiscard]] std::size_t completed() const noexcept { return completed_; }
  /** @brief The firmware is there and good, and the host knows: start it. */
  [[nodiscard]] bool restart_wanted() const noexcept { return state_ == dfu_state::manifest_wait_reset; }

  /**
   * @brief Answers a class request with `bRequest` @p request and `wValue` @p value. If the host sends something, @p
   * data is that; otherwise, the answer goes there, and the result says how long it is. An error is to refuse it (a
   * stall).
   */
  [[nodiscard]] result<std::size_t> control(std::uint8_t request, std::uint16_t value, span<std::byte> data) noexcept {
    switch (static_cast<dfu_request>(request)) {
    case dfu_request::download:
      return download(value, data);
    case dfu_request::upload:
      return upload(value, data);
    case dfu_request::get_status:
      return get_status(data);
    case dfu_request::clear_status:
      if (state_ != dfu_state::error) {
        return refuse();
      }
      forget();
      return std::size_t{0};
    case dfu_request::get_state:
      if (data.empty()) {
        return refuse();
      }
      data[0] = static_cast<std::byte>(state_);
      return std::size_t{1};
    case dfu_request::abort:
      if (state_ == dfu_state::error || state_ == dfu_state::manifest_wait_reset) {
        return refuse();
      }
      forget();
      return std::size_t{0};
    default:
      return refuse();
    }
  }

  /** @brief The bus was reset: whatever was under way is not finished. A target that can be started again, is. */
  void bus_reset() noexcept {
    if (state_ != dfu_state::manifest_wait_reset) {
      forget();
    }
  }

private:
  void forget() noexcept {
    state_ = dfu_state::idle;
    status_ = dfu_status::ok;
    at_ = 0;
    block_ = 0;
  }
  [[nodiscard]] result<std::size_t> refuse(dfu_status why = dfu_status::err_stalled_packet) noexcept {
    // What a host asks at the wrong time ends what it did before, but not a firmware that is complete.
    if (state_ != dfu_state::error && state_ != dfu_state::manifest_wait_reset) {
      state_ = dfu_state::error;
      status_ = why;
    }
    return reloco::unexpected(error::invalid_state);
  }

  [[nodiscard]] result<std::size_t> download(std::uint16_t block, span<const std::byte> data) noexcept {
    const bool first = state_ == dfu_state::idle;
    if ((!first && state_ != dfu_state::download_idle) || (first && data.empty()) ||
        data.size() > options_.transfer_size) {
      return refuse();
    }
    if (data.empty()) {
      state_ = dfu_state::manifest_sync;
      return std::size_t{0};
    }
    if (first) {
      at_ = 0;
      block_ = block; // hosts begin with 0 or 1
    } else if (block != block_) {
      return refuse();
    }
    // An error is for the next GET_STATUS, not for this request.
    if (const auto r = target_.write(at_, data); !r) {
      state_ = dfu_state::error;
      status_ = dfu_status_of(r.error());
      return std::size_t{0};
    }
    at_ += data.size();
    ++block_;
    state_ = dfu_state::download_sync;
    return std::size_t{0};
  }

  [[nodiscard]] result<std::size_t> upload(std::uint16_t block, span<std::byte> out) noexcept {
    if constexpr (can_upload) {
      const bool first = state_ == dfu_state::idle;
      if ((!first && state_ != dfu_state::upload_idle) || out.empty() || (!first && block != block_)) {
        return refuse();
      }
      if (first) {
        at_ = 0;
        block_ = block;
      }
      const auto n = target_.read(at_, out);
      if (!n) {
        return refuse(dfu_status_of(n.error()));
      }
      at_ += *n;
      ++block_;
      state_ = *n < out.size() ? dfu_state::idle : dfu_state::upload_idle;
      return n;
    } else {
      (void)block;
      (void)out;
      return refuse();
    }
  }

  [[nodiscard]] result<std::size_t> get_status(span<std::byte> out) noexcept {
    if (out.size() < 6) {
      return refuse();
    }
    if (state_ == dfu_state::download_sync) {
      state_ = dfu_state::download_idle;
    } else if (state_ == dfu_state::manifest_sync) {
      if (const auto r = target_.finish(at_); !r) {
        state_ = dfu_state::error;
        status_ = dfu_status_of(r.error());
      } else {
        ++completed_;
        state_ = options_.tolerates_manifestation ? dfu_state::idle : dfu_state::manifest_wait_reset;
      }
    }
    out.first(6).fill(std::byte{0}); // the next question may come at once
    out[0] = static_cast<std::byte>(status_);
    out[4] = static_cast<std::byte>(state_);
    return std::size_t{6};
  }

  Target &target_;
  dfu_options options_;
  std::size_t at_{0};
  std::size_t completed_{0};
  std::uint16_t block_{0};
  dfu_state state_{dfu_state::idle};
  dfu_status status_{dfu_status::ok};
};

/** @brief The same interface before `detach`, beside what the device does otherwise: hosts find it, and tell the device
 * to go into DFU mode. How it does that, such as with a mark in memory that survives a restart, is its own business. */
class dfu_runtime {
public:
  /** @brief As `dfu_device::control`. */
  [[nodiscard]] result<std::size_t> control(std::uint8_t request, span<std::byte> data) noexcept {
    const std::byte state{static_cast<unsigned char>(detach_wanted_ ? 1 : 0)}; // appDETACH, appIDLE
    switch (static_cast<dfu_request>(request)) {
    case dfu_request::detach:
      detach_wanted_ = true;
      return std::size_t{0};
    case dfu_request::get_status:
      if (data.size() < 6) {
        break;
      }
      data.first(6).fill(std::byte{0});
      data[4] = state;
      return std::size_t{6};
    case dfu_request::get_state:
      if (data.empty()) {
        break;
      }
      data[0] = state;
      return std::size_t{1};
    default:
      break;
    }
    return reloco::unexpected(error::unsupported_operation);
  }
  /** @brief The host wants firmware to be sent: go into DFU mode, and leave the bus for a moment, so that it sees the
   * new device. */
  [[nodiscard]] bool detach_wanted() const noexcept { return detach_wanted_; }

private:
  bool detach_wanted_{false};
};

/** @brief What the last 16 bytes of a DFU file say: which device it is for. 0xFFFF is any. */
struct dfu_suffix {
  std::uint16_t vendor{0xFFFF};
  std::uint16_t product{0xFFFF};
  std::uint16_t release{0xFFFF};
};
inline constexpr std::size_t dfu_suffix_size = 16;

/** @brief The suffix for the file that has @p firmware before it. */
[[nodiscard]] constexpr array<std::byte, dfu_suffix_size> make_dfu_suffix(span<const std::byte> firmware,
                                                                          const dfu_suffix &suffix) noexcept {
  array<std::byte, dfu_suffix_size> out{};
  const array<std::uint16_t, 4> words{suffix.release, suffix.product, suffix.vendor, 0x0100};
  for (std::size_t i = 0; i < words.size(); ++i) {
    out[2 * i] = static_cast<std::byte>(words[i] & 0xFFU);
    out[2 * i + 1] = static_cast<std::byte>(words[i] >> 8U);
  }
  out[8] = std::byte{'U'};
  out[9] = std::byte{'F'};
  out[10] = std::byte{'D'};
  out[11] = std::byte{dfu_suffix_size};
  crc32 crc;
  crc.update(firmware);
  crc.update(span<const std::byte>(out.as_span()).first(12));
  const std::uint32_t sum = ~crc.value(); // the file has the sum without its last step
  for (std::size_t i = 0; i < 4; ++i) {
    out[12 + i] = static_cast<std::byte>(sum >> (8U * i) & 0xFFU);
  }
  return out;
}

/** @brief A DFU file without its suffix, and what that says. */
struct RELOCO_POINTER dfu_file {
  span<const std::byte> firmware{};
  dfu_suffix suffix{};
};
/** @brief Takes a DFU file apart. `not_found` if it has no suffix, `bad_message` if the checksum is wrong. */
[[nodiscard]] inline result<dfu_file> read_dfu_file(span<const std::byte> file RELOCO_LIFETIMEBOUND) noexcept {
  if (file.size() < dfu_suffix_size) {
    return reloco::unexpected(error::not_found);
  }
  const span<const std::byte> end = file.last(dfu_suffix_size);
  const auto word = [end](std::size_t at) noexcept {
    return static_cast<std::uint16_t>(std::to_integer<unsigned>(end[at]) | std::to_integer<unsigned>(end[at + 1])
                                                                               << 8U);
  };
  const std::size_t size = std::to_integer<std::size_t>(end[11]);
  if (end[8] != std::byte{'U'} || end[9] != std::byte{'F'} || end[10] != std::byte{'D'}) {
    return reloco::unexpected(error::not_found);
  }
  if (size < dfu_suffix_size || size > file.size()) {
    return reloco::unexpected(error::bad_message);
  }
  crc32 crc;
  crc.update(file.first(file.size() - 4));
  const std::uint32_t sum = ~crc.value();
  if (word(12) != (sum & 0xFFFFU) || word(14) != sum >> 16U) {
    return reloco::unexpected(error::bad_message);
  }
  return dfu_file{file.first(file.size() - size), dfu_suffix{word(4), word(2), word(0)}};
}

} // namespace reloco
