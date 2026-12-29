// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file doip.hpp
 * @brief Vehicle diagnostics over Ethernet: DoIP (ISO 13400-2), which carries the messages of `uds.hpp`. For testers
 * and for vehicles; no I/O.
 *
 * @code
 * // the tester: finds vehicles over UDP
 * send_to(broadcast, doip::port, *doip::ask_identity(room));                // result
 * auto m = doip::read(datagram);                                            // result<optional<doip::message>>
 * auto car = doip::vehicle::read(**m);                                      // result: VIN, address, ...
 *
 * // and talks to one over TCP
 * doip::tester t(0x0E80, car->address);
 * send(*t.activate(room));
 * for (;;) {                                                                // with all bytes that came so far
 *   auto m = doip::read(received);
 *   if (!m || !*m) break;                                                   // it is damaged, or more is to come
 *   auto e = t.take(**m, room);
 *   if (!e) return e.error();                                               // t.reason() says more
 *   if (!e->send.empty()) send(e->send);
 *   if (e->what == doip::event::active) send(*t.ask(request, more_room));    // from `uds.hpp`
 *   if (e->what == doip::event::diagnostic) use(e->data);                   // the answer
 *   received = received.subspan((*m)->size);
 * }
 * @endcode
 *
 * The vehicle has `doip::entity` in the place of `tester`, and `doip::answer_datagram` for what comes over UDP.
 *
 * - After a wrong header, the stream is of no use any more: close the connection.
 * - DoIP protects nothing. Over TLS it has port 3496, and `uds::security_key` is for the rest.
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "range_compare.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::doip {

inline constexpr std::uint16_t port = 13400;    ///< UDP and TCP.
inline constexpr std::uint16_t tls_port = 3496; ///< TCP, under TLS.
inline constexpr std::size_t header_size = 8;
inline constexpr std::uint8_t version_2012 = 2;
inline constexpr std::uint8_t version_2019 = 3;
inline constexpr std::uint8_t version_any = 0xFF; ///< For a tester that does not know the vehicle's yet.

enum class payload : std::uint16_t {
  refused = 0x0000,
  ask_identity = 0x0001,
  ask_identity_by_eid = 0x0002,
  ask_identity_by_vin = 0x0003,
  identity = 0x0004,
  activate = 0x0005,
  activated = 0x0006,
  alive_check = 0x0007,
  alive = 0x0008,
  ask_status = 0x4001,
  status = 0x4002,
  ask_power_mode = 0x4003,
  power_mode = 0x4004,
  diagnostic = 0x8001,
  diagnostic_accepted = 0x8002,
  diagnostic_refused = 0x8003,
};

/** @brief One message, as it came. */
struct RELOCO_POINTER message {
  payload type{};
  span<const std::byte> content{};
  std::size_t size{0}; ///< With the header.
  std::uint8_t version{0};
};

using bytes_to_send = result<span<const std::byte>>; ///< `capacity_exceeded` if there was too little room.

namespace detail {
[[nodiscard]] inline std::uint16_t get_u16(span<const std::byte> in, std::size_t at) noexcept {
  return static_cast<std::uint16_t>(std::to_integer<unsigned>(in[at]) << 8U | std::to_integer<unsigned>(in[at + 1U]));
}
inline void put_u16(span<std::byte> out, std::size_t at, unsigned v) noexcept {
  out[at] = static_cast<std::byte>(v >> 8U & 0xFFU);
  out[at + 1U] = static_cast<std::byte>(v & 0xFFU);
}
/** @brief Puts a message together: numbers of 16 bits, then two pieces. */
[[nodiscard]] inline bytes_to_send write(span<std::byte> out RELOCO_LIFETIMEBOUND, payload type,
                                         span<const std::uint16_t> numbers, span<const std::byte> first,
                                         span<const std::byte> second, std::uint8_t version) noexcept {
  const std::size_t head = header_size + 2U * numbers.size();
  if (out.size() < head || out.size() - head < first.size() || out.size() - head - first.size() < second.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const std::size_t size = 2U * numbers.size() + first.size() + second.size();
  if (size > 0xFFFFFFFFU) {
    return reloco::unexpected(error::message_too_large);
  }
  out[0] = std::byte{version};
  out[1] = ~std::byte{version};
  put_u16(out, 2, static_cast<unsigned>(type));
  put_u16(out, 4, static_cast<unsigned>(size >> 16U & 0xFFFFU));
  put_u16(out, 6, static_cast<unsigned>(size & 0xFFFFU));
  for (std::size_t i = 0; i < numbers.size(); ++i) {
    put_u16(out, header_size + 2U * i, numbers[i]);
  }
  out.subspan(head, first.size()).copy_from(first);
  out.subspan(head + first.size(), second.size()).copy_from(second);
  return span<const std::byte>(out.first(header_size + size));
}
[[nodiscard]] inline bytes_to_send write(span<std::byte> out RELOCO_LIFETIMEBOUND, payload type,
                                         std::uint8_t version) noexcept {
  return write(out, type, {}, {}, {}, version);
}
} // namespace detail

/**
 * @brief The first message in @p in, which is a datagram, or all that came over TCP so far; nothing if more is to come.
 * `bad_message` for a wrong header, `message_too_large` if it says more than @p most bytes: both end a connection.
 */
[[nodiscard]] inline result<optional<message>> read(span<const std::byte> in RELOCO_LIFETIMEBOUND,
                                                    std::size_t most = 4096) noexcept {
  if (in.size() >= 2 && in[0] != ~in[1]) {
    return reloco::unexpected(error::bad_message);
  }
  if (in.size() < header_size) {
    return optional<message>();
  }
  const std::size_t size = std::size_t{detail::get_u16(in, 4)} * 65536U + detail::get_u16(in, 6);
  if (size > most) {
    return reloco::unexpected(error::message_too_large);
  }
  if (in.size() - header_size < size) {
    return optional<message>();
  }
  return optional<message>(message{static_cast<payload>(detail::get_u16(in, 2)), in.subspan(header_size, size),
                                   header_size + size, std::to_integer<std::uint8_t>(in[0])});
}

// ---- finding vehicles ---------------------------------------------------------------------------------------------

/** @brief Who a vehicle, or a gateway in it, is. */
struct vehicle {
  array<char, 17> vin{}; ///< The number of the vehicle.
  std::uint16_t address{0};
  array<std::byte, 6> eid{};      ///< Of this device: its MAC address, mostly.
  array<std::byte, 6> gid{};      ///< Of the group of devices that belong together.
  std::uint8_t further_action{0}; ///< 0x10: `activate` with a type of its own is needed.

  /** @brief From an `identity` message; vehicles send it as an answer, and a few times on their own when they come up.
   * `invalid_argument` for another message, `bad_message` if it makes no sense. */
  [[nodiscard]] static result<vehicle> read(const message &m) noexcept {
    if (m.type != payload::identity) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (m.content.size() != 32 && m.content.size() != 33) {
      return reloco::unexpected(error::bad_message);
    }
    vehicle v;
    for (std::size_t i = 0; i < v.vin.size(); ++i) {
      v.vin[i] = static_cast<char>(std::to_integer<unsigned char>(m.content[i]));
    }
    v.address = detail::get_u16(m.content, 17);
    v.eid.as_span().copy_from(m.content.subspan(19, 6));
    v.gid.as_span().copy_from(m.content.subspan(25, 6));
    v.further_action = std::to_integer<std::uint8_t>(m.content[31]);
    return v;
  }
  /** @brief The `identity` message, to answer a question, and to say that it is there. */
  [[nodiscard]] bytes_to_send write(span<std::byte> out RELOCO_LIFETIMEBOUND,
                                    std::uint8_t version = version_2012) const noexcept {
    array<std::byte, 32> content{};
    for (std::size_t i = 0; i < vin.size(); ++i) {
      content[i] = static_cast<std::byte>(static_cast<unsigned char>(vin[i]));
    }
    detail::put_u16(content.as_span(), 17, address);
    content.as_span().subspan(19, 6).copy_from(eid.as_span());
    content.as_span().subspan(25, 6).copy_from(gid.as_span());
    content[31] = std::byte{further_action};
    return detail::write(out, payload::identity, {}, content.as_span(), {}, version);
  }
};

/** @brief Asks all that hear it who they are. */
[[nodiscard]] inline bytes_to_send ask_identity(span<std::byte> out RELOCO_LIFETIMEBOUND,
                                                std::uint8_t version = version_any) noexcept {
  return detail::write(out, payload::ask_identity, version);
}
/** @brief Asks only the vehicle with this number. */
[[nodiscard]] inline bytes_to_send ask_identity(span<std::byte> out RELOCO_LIFETIMEBOUND, const array<char, 17> &vin,
                                                std::uint8_t version = version_any) noexcept {
  array<std::byte, 17> content{};
  for (std::size_t i = 0; i < vin.size(); ++i) {
    content[i] = static_cast<std::byte>(static_cast<unsigned char>(vin[i]));
  }
  return detail::write(out, payload::ask_identity_by_vin, {}, content.as_span(), {}, version);
}
/** @brief Asks only the device with this MAC address. */
[[nodiscard]] inline bytes_to_send ask_identity(span<std::byte> out RELOCO_LIFETIMEBOUND,
                                                const array<std::byte, 6> &eid,
                                                std::uint8_t version = version_any) noexcept {
  return detail::write(out, payload::ask_identity_by_eid, {}, eid.as_span(), {}, version);
}

/** @brief What a vehicle says of its connections. */
struct entity_status {
  bool gateway{true};           ///< Or a single device.
  std::uint8_t most_sockets{1}; ///< TCP connections at a time.
  std::uint8_t open_sockets{0};
  bool powered{true}; ///< Whether diagnostics are possible.
};

/** @brief The answer of a vehicle to a datagram; empty if it wants none, or is meant for another vehicle. */
[[nodiscard]] inline bytes_to_send answer_datagram(const message &m, const vehicle &self, const entity_status &status,
                                                   span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
  const std::uint8_t version = m.version == version_any ? version_2012 : m.version;
  switch (m.type) {
  case payload::ask_identity:
    return self.write(out, version);
  case payload::ask_identity_by_eid:
    return range_equal(m.content, self.eid) ? self.write(out, version) : bytes_to_send(span<const std::byte>());
  case payload::ask_identity_by_vin: {
    bool same = m.content.size() == self.vin.size();
    for (std::size_t i = 0; same && i < self.vin.size(); ++i) {
      same = std::to_integer<unsigned char>(m.content[i]) == static_cast<unsigned char>(self.vin[i]);
    }
    return same ? self.write(out, version) : bytes_to_send(span<const std::byte>());
  }
  case payload::ask_status: {
    const array<std::byte, 3> content{std::byte{status.gateway ? std::uint8_t{0} : std::uint8_t{1}},
                                      std::byte{status.most_sockets}, std::byte{status.open_sockets}};
    return detail::write(out, payload::status, {}, content.as_span(), {}, version);
  }
  case payload::ask_power_mode: {
    const array<std::byte, 1> content{std::byte{status.powered ? std::uint8_t{1} : std::uint8_t{0}}};
    return detail::write(out, payload::power_mode, {}, content.as_span(), {}, version);
  }
  default:
    return span<const std::byte>();
  }
}

// ---- a connection -------------------------------------------------------------------------------------------------

/** @brief What a message on a connection meant. */
struct RELOCO_POINTER event {
  enum kind : std::uint8_t {
    nothing,
    active,     ///< The vehicle and the tester know each other now.
    accepted,   ///< Only for the tester: the vehicle has the request, and will answer.
    diagnostic, ///< `data` is an UDS message.
  };
  kind what{nothing};
  std::uint16_t from{0};        ///< Who sent the diagnostic message.
  span<const std::byte> data{}; ///< Part of what was given to `read`.
  span<const std::byte> send{}; ///< Send this now, if it is not empty.
};

/** @brief The tester's end. */
class tester {
public:
  /** @brief @p own: from 0x0E00 to 0x0FFF. @p target: the device in the vehicle to talk to. */
  explicit tester(std::uint16_t own, std::uint16_t target, std::uint8_t version = version_2012) noexcept
      : own_(own), target_(target), version_(version) {}

  /** @brief The first thing to send. @p type 0 is the usual one, 1 for what the law asks for, 0xE0 with a key. */
  [[nodiscard]] bytes_to_send activate(span<std::byte> out RELOCO_LIFETIMEBOUND, std::uint8_t type = 0) const noexcept {
    const array<std::uint16_t, 1> numbers{own_};
    const array<std::byte, 5> rest{std::byte{type}};
    return detail::write(out, payload::activate, numbers.as_span(), rest.as_span(), {}, version_);
  }
  /** @brief Sends an UDS message. `invalid_state` before `event::active`. */
  [[nodiscard]] bytes_to_send ask(span<const std::byte> request,
                                  span<std::byte> out RELOCO_LIFETIMEBOUND) const noexcept {
    if (!active_) {
      return reloco::unexpected(error::invalid_state);
    }
    const array<std::uint16_t, 2> numbers{own_, target_};
    return detail::write(out, payload::diagnostic, numbers.as_span(), request, {}, version_);
  }
  /** @brief Another device in the same vehicle. */
  void set_target(std::uint16_t target) noexcept { target_ = target; }

  /**
   * @brief Takes a message that came. `permission_denied` if the vehicle does not accept the tester or the request, or
   * does not know the message; `reason` says why. `bad_message` if it makes no sense.
   */
  [[nodiscard]] result<event> take(const message &m, span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
    event e;
    const span<const std::byte> c = m.content;
    switch (m.type) {
    case payload::activated:
      if (c.size() < 9 || detail::get_u16(c, 0) != own_) {
        return reloco::unexpected(error::bad_message);
      }
      reason_ = std::to_integer<std::uint8_t>(c[4]);
      active_ = reason_ == 0x10;
      if (reason_ == 0x11) { // somebody has to say yes in the vehicle; then this comes again
        return e;
      }
      if (!active_) {
        return reloco::unexpected(error::permission_denied);
      }
      e.what = event::active;
      return e;
    case payload::alive_check: {
      const array<std::uint16_t, 1> numbers{own_};
      const auto reply = detail::write(out, payload::alive, numbers.as_span(), {}, {}, version_);
      if (!reply) {
        return reloco::unexpected(reply.error());
      }
      e.send = *reply;
      return e;
    }
    case payload::diagnostic:
    case payload::diagnostic_accepted:
    case payload::diagnostic_refused:
      if (c.size() < 5 || detail::get_u16(c, 2) != own_) {
        return reloco::unexpected(error::bad_message);
      }
      e.from = detail::get_u16(c, 0);
      if (m.type == payload::diagnostic) {
        e.what = event::diagnostic;
        e.data = m.content.subspan(4);
        return e;
      }
      reason_ = std::to_integer<std::uint8_t>(c[4]);
      if (m.type == payload::diagnostic_refused) {
        return reloco::unexpected(error::permission_denied);
      }
      e.what = event::accepted;
      return e;
    case payload::refused:
      reason_ = c.empty() ? std::uint8_t{0} : std::to_integer<std::uint8_t>(c[0]);
      return reloco::unexpected(error::permission_denied);
    default:
      return e;
    }
  }
  [[nodiscard]] bool is_active() const noexcept { return active_; }
  /** @brief The code of the last answer from the vehicle, as in the standard: why it refused. */
  [[nodiscard]] std::uint8_t reason() const noexcept { return reason_; }

private:
  std::uint16_t own_;
  std::uint16_t target_;
  std::uint8_t version_;
  std::uint8_t reason_{0};
  bool active_{false};
};

/** @brief The vehicle's end of one TCP connection. */
class entity {
public:
  /** @brief @p group: also takes messages to this address, which are for all devices. */
  explicit entity(std::uint16_t own, std::uint16_t group = 0xE400) noexcept : own_(own), group_(group) {}

  /** @brief Takes a message that came, with the answer or the receipt in `send`. A refusal is not an error here. */
  [[nodiscard]] result<event> take(const message &m, span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
    event e;
    bytes_to_send reply = span<const std::byte>();
    const span<const std::byte> c = m.content;
    switch (m.type) {
    case payload::activate: {
      if (c.size() != 7 && c.size() != 11) {
        reply = refuse(out, 4, m.version);
        break;
      }
      const std::uint16_t who = detail::get_u16(c, 0);
      const unsigned type = std::to_integer<unsigned>(c[2]);
      const std::uint8_t code = tester_.has_value() && *tester_ != who ? 0x02 : type > 1 ? 0x06 : 0x10;
      if (code == 0x10) {
        tester_ = who;
        version_ = m.version;
        e.what = event::active;
        e.from = who;
      }
      const array<std::uint16_t, 2> numbers{who, own_};
      const array<std::byte, 5> rest{std::byte{code}};
      reply = detail::write(out, payload::activated, numbers.as_span(), rest.as_span(), {}, m.version);
      break;
    }
    case payload::diagnostic: {
      if (c.size() < 5) {
        reply = refuse(out, 4, m.version);
        break;
      }
      const std::uint16_t from = detail::get_u16(c, 0);
      const std::uint16_t to = detail::get_u16(c, 2);
      const bool known = tester_.has_value() && *tester_ == from;
      const std::uint8_t code = !known ? 0x02 : to != own_ && to != group_ ? 0x03 : 0x00;
      if (code == 0) {
        e.what = event::diagnostic;
        e.from = from;
        e.data = m.content.subspan(4);
      }
      const array<std::uint16_t, 2> numbers{to, from};
      const array<std::byte, 1> rest{std::byte{code}};
      reply = detail::write(out, code == 0 ? payload::diagnostic_accepted : payload::diagnostic_refused,
                            numbers.as_span(), rest.as_span(), {}, m.version);
      break;
    }
    case payload::alive:
    case payload::refused:
      break;
    default:
      reply = refuse(out, 1, m.version);
    }
    if (!reply) {
      return reloco::unexpected(reply.error());
    }
    e.send = *reply;
    return e;
  }
  /** @brief Sends the answer to a request. `invalid_state` before `event::active`. */
  [[nodiscard]] bytes_to_send answer(span<const std::byte> uds,
                                     span<std::byte> out RELOCO_LIFETIMEBOUND) const noexcept {
    if (!tester_.has_value()) {
      return reloco::unexpected(error::invalid_state);
    }
    const array<std::uint16_t, 2> numbers{own_, *tester_};
    return detail::write(out, payload::diagnostic, numbers.as_span(), uds, {}, version_);
  }
  /** @brief Asks a tester whether it is still there, when another one wants its place. It has 500 ms to send anything.
   */
  [[nodiscard]] bytes_to_send alive_check(span<std::byte> out RELOCO_LIFETIMEBOUND) const noexcept {
    return detail::write(out, payload::alive_check, version_);
  }
  /** @brief The address of the tester, once it is active. */
  [[nodiscard]] optional<std::uint16_t> peer() const noexcept { return tester_; }

private:
  [[nodiscard]] static bytes_to_send refuse(span<std::byte> out RELOCO_LIFETIMEBOUND, std::uint8_t why,
                                            std::uint8_t version) noexcept {
    const array<std::byte, 1> rest{std::byte{why}};
    return detail::write(out, payload::refused, {}, rest.as_span(), {}, version);
  }
  std::uint16_t own_;
  std::uint16_t group_;
  optional<std::uint16_t> tester_;
  std::uint8_t version_{version_2012};
};

} // namespace reloco::doip
