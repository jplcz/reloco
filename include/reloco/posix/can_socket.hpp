// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file can_socket.hpp
 * @brief Linux's sockets for a CAN bus (SocketCAN): classic frames, one at a time.
 *
 * @code
 * auto bus = reloco::posix::can_socket::open("can0");      // result; the interface has to be up
 * const reloco::array<reloco::can_filter, 1> mine{{{0x7E8, 0x7FF}}};
 * (void)bus->set_filters(mine.as_span());                  // or everything on the bus wakes us up
 * (void)bus->send(frame);
 * auto got = bus->receive();                               // waits, unless set_nonblocking(true)
 * @endcode
 *
 * - The speed of the bus is that of the interface: `ip link set can0 type can bitrate 500000`, then `ip link set can0
 *   up`. To try things without a bus: `ip link add dev vcan0 type vcan`.
 * - Sending gives `capacity_exceeded` when the queue of the interface is full, which happens at any longer run of
 *   frames, and even with a blocking socket: try again a little later.
 * - `io/can.hpp` has the same on a reactor, and messages of up to 4095 bytes.
 *
 * Empty unless `RELOCO_HAS_CAN_SOCKET`: on Linux.
 */

#include "socket.hpp"

#if RELOCO_HAS_POSIX_OS && defined(__linux__)
#define RELOCO_HAS_CAN_SOCKET 1

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../isotp.hpp"
#include "../span.hpp"
#include "../string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>

#include <linux/can.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <sys/socket.h>
#include <unistd.h>

namespace reloco {

/** @brief Frames whose id is the same as `id` where `mask` has ones. */
struct can_filter {
  std::uint32_t id{0};
  std::uint32_t mask{0};
  bool extended{false}; ///< Ids of 29 bits, and only those; or else only those of 11.
};

namespace posix {

/** @brief A socket for all frames of an interface; see the file comment. */
class can_socket : public detail::socket_base {
public:
  static constexpr std::size_t max_filters = 32;

  /** @brief On the interface @p name. `device_not_found` or the like if there is none, `network_down` if it is not up.
   */
  [[nodiscard]] static result<can_socket> open(string_view name) noexcept {
    array<char, IF_NAMESIZE> text{};
    if (!detail::is_c_text(name) || name.size() >= text.size()) {
      return reloco::unexpected(error::invalid_argument);
    }
    text.as_span().first(name.size()).copy_from(span<const char>(name.data(), name.size()));
    RELOCO_FAULT_FAIL(fault::socket_create, error::too_many_open_files);
    struct sockaddr_can address = {};
    address.can_family = AF_CAN;
    RELOCO_UNSAFE("text ends with a NUL, as name is shorter than it") {
      address.can_ifindex = static_cast<int>(::if_nametoindex(text.data()));
    }
    if (address.can_ifindex == 0) {
      return reloco::unexpected(from_errno(errno));
    }
    RELOCO_UNSAFE("socket returns a new descriptor; bind reads the address, of the size given with it") {
      result<owned_c_fd> fd = detail::adopt(::socket(PF_CAN, SOCK_RAW | SOCK_CLOEXEC, CAN_RAW));
      if (!fd) {
        return reloco::unexpected(fd.error());
      }
      if (const result<void> r = detail::check(
              ::bind(fd->borrow().as_raw(), reinterpret_cast<const struct sockaddr *>(&address), sizeof(address)));
          !r) {
        return reloco::unexpected(r.error());
      }
      return can_socket(std::move(*fd));
    }
  }
  /** @brief One that was opened elsewhere, such as by a service manager; or anything that keeps the messages apart and
   * has a `struct can_frame` in each, such as one end of a `SOCK_SEQPACKET` pair in a test. */
  [[nodiscard]] static can_socket from_fd(owned_c_fd &&fd) noexcept { return can_socket(std::move(fd)); }

  /** @brief Only frames that go through one of @p filters come from now on; none do if there are none. */
  result<void> set_filters(span<const can_filter> filters) const noexcept {
    if (filters.size() > max_filters) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    array<struct ::can_filter, max_filters> raw{};
    for (std::size_t i = 0; i < filters.size(); ++i) {
      const reloco::can_filter &f = filters[i];
      const std::uint32_t bits = f.extended ? CAN_EFF_MASK : CAN_SFF_MASK;
      raw[i].can_id = (f.id & bits) | (f.extended ? CAN_EFF_FLAG : 0U);
      raw[i].can_mask = (f.mask & bits) | CAN_EFF_FLAG;
    }
    RELOCO_UNSAFE("setsockopt reads as many bytes of raw as it is told, all of which are there") {
      return detail::check(::setsockopt(borrow().as_raw(), SOL_CAN_RAW, CAN_RAW_FILTER, raw.data(),
                                        static_cast<socklen_t>(filters.size() * sizeof(struct ::can_filter))));
    }
  }

  /** @brief The next frame. One of a kind that this has no form for (CAN FD) is `bad_message`. */
  [[nodiscard]] result<reloco::can_frame> receive() const noexcept {
    RELOCO_FAULT_FAIL(fault::socket_read, error::connection_reset);
    struct ::can_frame raw = {};
    const auto n = detail::retry([&]() noexcept {
      RELOCO_UNSAFE("read writes at most the one frame") { return ::read(borrow().as_raw(), &raw, sizeof(raw)); }
    });
    if (n < 0) {
      return reloco::unexpected(from_errno(errno));
    }
    if (n == 0) {
      return reloco::unexpected(error::connection_reset);
    }
    std::uint8_t size = 0;
    RELOCO_UNSAFE("a byte with two names, `len` and this older one") { size = raw.can_dlc; }
    if (static_cast<std::size_t>(n) != sizeof(raw) || size > CAN_MAX_DLEN || (raw.can_id & CAN_ERR_FLAG) != 0) {
      return reloco::unexpected(error::bad_message);
    }
    reloco::can_frame out;
    out.extended = (raw.can_id & CAN_EFF_FLAG) != 0;
    out.remote = (raw.can_id & CAN_RTR_FLAG) != 0;
    out.id = raw.can_id & (out.extended ? CAN_EFF_MASK : CAN_SFF_MASK);
    out.size = size;
    for (std::size_t i = 0; i < out.data.size(); ++i) {
      RELOCO_UNSAFE("both have 8 bytes") { out.data[i] = static_cast<std::byte>(raw.data[i]); }
    }
    return out;
  }
  /** @brief Hands @p frame to the interface. `invalid_argument` if it is none. */
  result<void> send(const reloco::can_frame &frame) const noexcept {
    if (frame.size > CAN_MAX_DLEN || frame.id > (frame.extended ? CAN_EFF_MASK : CAN_SFF_MASK)) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_FAULT_FAIL(fault::socket_write, error::resource_exhausted);
    struct ::can_frame raw = {};
    raw.can_id = frame.id | (frame.extended ? CAN_EFF_FLAG : 0U) | (frame.remote ? CAN_RTR_FLAG : 0U);
    raw.can_dlc = frame.size;
    for (std::size_t i = 0; i < frame.data.size(); ++i) {
      RELOCO_UNSAFE("both have 8 bytes") { raw.data[i] = std::to_integer<std::uint8_t>(frame.data[i]); }
    }
    const auto n = detail::retry([&]() noexcept {
      RELOCO_UNSAFE("send reads the one frame") { return ::send(borrow().as_raw(), &raw, sizeof(raw), MSG_NOSIGNAL); }
    });
    return n < 0 ? result<void>(reloco::unexpected(from_errno(errno))) : result<void>();
  }

private:
  explicit can_socket(owned_c_fd &&fd) noexcept : socket_base(std::move(fd)) {}
};

} // namespace posix
} // namespace reloco

#else
#define RELOCO_HAS_CAN_SOCKET 0
#endif
