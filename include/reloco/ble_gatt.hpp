// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ble_gatt.hpp
 * @brief The values of a Bluetooth Low Energy device, and how another one reads, writes and watches them: GATT, over
 * its protocol ATT. Both sides, without I/O or allocation; `ble_host.hpp` uses this for each of its connections.
 *
 * @code
 * enum : std::uint16_t { rate = 1, place, control };                        // one's own numbers for the values
 * constexpr reloco::array<ble::characteristic, 3> pulse{{
 *     {rate, 0x2A37, ble::notify},                                          // what may be done: read | write | notify
 * ... {place, 0x2A38, ble::read}, {control, 0x2A39, ble::write},
 * }};
 * constexpr reloco::array<ble::service, 1> services{{{0x180D, pulse}}};
 *
 * struct my_app : ble::application {                                        // what is left out is refused, or ignored
 *   ble::read_result read(ble::link_id, std::uint16_t id, std::size_t offset, reloco::span<std::byte> out) noexcept {
 *     return id == place ? ble::give(chest, offset, out) : ble::refuse(ble::att_error::unlikely);
 *   }
 *   ble::att_error write(ble::link_id, std::uint16_t id, reloco::span<const std::byte> value) noexcept;
 * };
 * @endcode
 *
 * - `gatt_table` gives handles to services that are constants: 1 to 6 belong to the services that each device has, with
 *   its name and appearance, and the rest follows in order.
 * - `gatt_server` answers what the other side asks. Values come from the application, when they are asked for.
 * - `gatt_client` asks: for services, characteristics and values. One question at a time, as ATT has it.
 * - Whoever is near can read and write, except what has a `protection`: that needs a host with `ble_security.hpp`.
 * - Not here: included services and signed writes.
 */

#include "array.hpp"
#include "ble.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::ble {

/** @brief A connection, as long as it lasts. */
using link_id = std::uint16_t;

/** @brief Why something was refused. 0x80 to 0x9F are the application's own. */
enum class att_error : std::uint8_t {
  none = 0,
  invalid_handle = 0x01,
  read_not_permitted = 0x02,
  write_not_permitted = 0x03,
  invalid_pdu = 0x04,
  insufficient_authentication = 0x05, ///< It needs a better `protection`: phones pair then.
  request_not_supported = 0x06,
  invalid_offset = 0x07,
  prepare_queue_full = 0x09,
  attribute_not_found = 0x0A,
  invalid_length = 0x0D,
  unlikely = 0x0E, ///< Something else is wrong.
  unsupported_group_type = 0x10,
  insufficient_resources = 0x11,
  value_not_allowed = 0x13,
  lost = 0xF0, ///< Never sent: what came as the answer is none.
};

/** @brief What may be done with a characteristic; several are added. */
enum property : std::uint8_t {
  read = 0x02,
  write_without_response = 0x04,
  write = 0x08,
  notify = 0x10,
  indicate = 0x20, ///< As `notify`, and the other side says that it got it.
};
[[nodiscard]] constexpr property operator|(property a, property b) noexcept {
  return static_cast<property>(static_cast<unsigned>(a) | static_cast<unsigned>(b));
}

/** @brief What a connection is worth; see `ble_security.hpp`. */
enum class protection : std::uint8_t {
  none,
  encrypted,     ///< Nobody can listen who was not there when the two devices paired.
  authenticated, ///< And a person made sure that nobody was between them.
};

/** @brief A value of a service. */
struct RELOCO_POINTER characteristic {
  std::uint16_t id{0}; ///< One's own number for it, which the application is asked with; each only once.
  uuid type{};
  property properties{read};
  string_view description{}; ///< For people, if there is one.
  /** @brief What a connection has to have to read it, to write it and to be told of it. */
  protection needs{protection::none};
};
/** @brief Values that belong together. */
struct RELOCO_POINTER service {
  uuid type{};
  span<const characteristic> characteristics{};
};

/** @brief How many bytes were given, or why none. */
using read_result = expected<std::size_t, att_error>;
[[nodiscard]] inline read_result refuse(att_error why) noexcept { return reloco::unexpected(why); }
/** @brief For `application::read`: gives @p value from @p offset on, as much as fits. */
[[nodiscard]] inline read_result give(span<const std::byte> value, std::size_t offset, span<std::byte> out) noexcept {
  if (offset > value.size()) {
    return refuse(att_error::invalid_offset);
  }
  const std::size_t n = std::min(value.size() - offset, out.size());
  out.first(n).copy_from(value.subspan(offset, n));
  return n;
}
[[nodiscard]] inline read_result give(string_view value, std::size_t offset, span<std::byte> out) noexcept {
  return give(value.as_bytes(), offset, out);
}

/** @brief A connection that was made. */
struct link_info {
  address peer{};
  bool central{false}; ///< This side asked for it.
};
/** @brief Somebody who advertises. */
struct RELOCO_POINTER report {
  address from{};
  std::int8_t rssi{127}; ///< How strong it is, in dBm; 127 if that is not known.
  bool connectable{false};
  bool scan_response{false}; ///< The answer to a question, in addition to what came before.
  span<const std::byte> data{};
};

/** @brief What a host tells its application and asks it. An application begins with this and writes its own functions
 * for those that it wants; they are not virtual. */
struct application {
  // The host.
  void ready() noexcept {}                                                    ///< The controller works.
  void failed(std::uint16_t /*command*/, std::uint8_t /*status*/) noexcept {} ///< It refused something.
  void advertised(const report & /*r*/) noexcept {}
  void connected(link_id /*link*/, const link_info & /*info*/) noexcept {}
  void disconnected(link_id /*link*/, std::uint8_t /*reason*/) noexcept {}
  void writable(link_id /*link*/) noexcept {} ///< After `try_again`: there is room for another notification.

  // The other side reads and writes values of this one.
  [[nodiscard]] read_result read(link_id /*link*/, std::uint16_t /*id*/, std::size_t /*offset*/,
                                 span<std::byte> /*out*/) noexcept {
    return refuse(att_error::read_not_permitted);
  }
  [[nodiscard]] att_error write(link_id /*link*/, std::uint16_t /*id*/, span<const std::byte> /*value*/) noexcept {
    return att_error::write_not_permitted;
  }
  /** @brief Whether it wants to be told of changes: 1 by notifications, 2 by indications, 0 not. */
  void subscribed(link_id /*link*/, std::uint16_t /*id*/, unsigned /*how*/) noexcept {}
  void confirmed(link_id /*link*/, std::uint16_t /*id*/) noexcept {} ///< It got the indication.

  // What this side asked the other one for; `done` ends each question.
  void found_service(link_id /*link*/, const uuid & /*type*/, std::uint16_t /*first*/,
                     std::uint16_t /*last*/) noexcept {}
  void found_characteristic(link_id /*link*/, const uuid & /*type*/, property /*properties*/,
                            std::uint16_t /*handle*/) noexcept {}
  void found_descriptor(link_id /*link*/, const uuid & /*type*/, std::uint16_t /*handle*/) noexcept {}
  void value(link_id /*link*/, std::uint16_t /*handle*/, std::size_t /*offset*/,
             span<const std::byte> /*part*/) noexcept {}
  void done(link_id /*link*/, att_error /*why*/) noexcept {}
  void notified(link_id /*link*/, std::uint16_t /*handle*/, span<const std::byte> /*value*/) noexcept {}
};

namespace detail {

enum class att : std::uint8_t {
  error_response = 0x01,
  mtu_request = 0x02,
  mtu_response = 0x03,
  find_information_request = 0x04,
  find_information_response = 0x05,
  find_by_value_request = 0x06,
  find_by_value_response = 0x07,
  read_by_type_request = 0x08,
  read_by_type_response = 0x09,
  read_request = 0x0A,
  read_response = 0x0B,
  read_blob_request = 0x0C,
  read_blob_response = 0x0D,
  read_multiple_request = 0x0E,
  read_multiple_response = 0x0F,
  read_by_group_request = 0x10,
  read_by_group_response = 0x11,
  write_request = 0x12,
  write_response = 0x13,
  prepare_write_request = 0x16,
  prepare_write_response = 0x17,
  execute_write_request = 0x18,
  execute_write_response = 0x19,
  notification = 0x1B,
  indication = 0x1D,
  confirmation = 0x1E,
  write_command = 0x52,
};
inline constexpr std::uint16_t primary_service = 0x2800;
inline constexpr std::uint16_t characteristic_declaration = 0x2803;
inline constexpr std::uint16_t user_description = 0x2901;
inline constexpr std::uint16_t client_configuration = 0x2902;
inline constexpr std::size_t least_mtu = 23;

/** @brief Whether @p opcode is for a server; the others are for a client. */
[[nodiscard]] constexpr bool is_for_server(std::uint8_t opcode) noexcept {
  return opcode % 2U == 0; // commands and the confirmation, too
}
/** @brief Writes a message, and keeps to the room that there is. */
class RELOCO_POINTER att_writer {
public:
  att_writer(span<std::byte> out RELOCO_LIFETIMEBOUND, att opcode) noexcept : out_(out) {
    byte(static_cast<std::uint8_t>(opcode));
  }
  void byte(std::uint8_t b) noexcept {
    if (size_ < out_.size()) {
      out_[size_] = static_cast<std::byte>(b);
      ++size_;
    }
  }
  void two(std::uint16_t v) noexcept {
    byte(static_cast<std::uint8_t>(v & 0xFFU));
    byte(static_cast<std::uint8_t>(v >> 8U));
  }
  void all(span<const std::byte> bytes) noexcept {
    const std::size_t n = std::min(bytes.size(), left());
    out_.subspan(size_, n).copy_from(bytes.first(n));
    size_ += n;
  }
  [[nodiscard]] std::size_t left() const noexcept { return out_.size() - size_; }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  /** @brief Where the next bytes go; `skip` says how many were put there. */
  [[nodiscard]] span<std::byte> rest() const noexcept { return out_.subspan(size_); }
  void skip(std::size_t n) noexcept { size_ += n; }

private:
  span<std::byte> out_;
  std::size_t size_{0};
};

} // namespace detail

/** @brief An entry of a `gatt_table`. */
struct RELOCO_POINTER attribute {
  enum class kind : std::uint8_t { service, declaration, value, configuration, description };
  kind what{kind::service};
  std::uint16_t handle{0};
  std::uint16_t last{0};  ///< Of a service: the last handle in it.
  std::uint16_t order{0}; ///< Of a configuration: how many are before it.
  optional<const service &> in{};
  optional<const characteristic &> of{}; ///< Nothing for a service.

  [[nodiscard]] uuid type() const noexcept {
    switch (what) {
    case kind::service:
      return detail::primary_service;
    case kind::declaration:
      return detail::characteristic_declaration;
    case kind::value:
      return of->type;
    case kind::configuration:
      return detail::client_configuration;
    case kind::description:
      return detail::user_description;
    }
    return {};
  }
};

/** @brief The services of a device, with a handle for each part of them. */
class RELOCO_POINTER gatt_table {
public:
  static constexpr std::uint16_t name_id = 0xFFFF;       ///< The characteristic that is the name of the device.
  static constexpr std::uint16_t appearance_id = 0xFFFE; ///< And what it looks like.

  explicit constexpr gatt_table(span<const service> own RELOCO_LIFETIMEBOUND) noexcept : own_(own) {}

  /** @brief Calls @p f with each attribute, in the order of their handles, until it returns false. */
  template <typename F> void each(F f) const noexcept {
    walk at;
    for (const service &s : both) {
      if (!at.through(s, f)) {
        return;
      }
    }
    for (const service &s : own_) {
      if (!at.through(s, f)) {
        return;
      }
    }
  }
  [[nodiscard]] optional<attribute> find(std::uint16_t handle) const noexcept {
    optional<attribute> found;
    each([&found, handle](attribute a) noexcept {
      if (a.handle == handle) {
        found = a;
      }
      return a.handle < handle;
    });
    return found;
  }
  /** @brief The value of the characteristic with one's own number @p id, and its configuration if it has one. */
  struct RELOCO_POINTER place {
    attribute value{};
    optional<std::uint16_t> order{};
  };
  [[nodiscard]] optional<place> find_id(std::uint16_t id) const noexcept {
    optional<place> found;
    each([&found, id](attribute a) noexcept {
      if (a.what == attribute::kind::value && a.of->id == id) {
        found = place{a, can_tell(*a.of) ? optional<std::uint16_t>(a.order) : nullopt};
      }
      return !found.has_value();
    });
    return found;
  }
  /** @brief How many characteristics tell of changes: for so many a connection keeps whether it is wanted. */
  [[nodiscard]] std::size_t configurations() const noexcept {
    std::size_t n = 0;
    each([&n](attribute a) noexcept {
      n += a.what == attribute::kind::configuration ? 1U : 0U;
      return true;
    });
    return n;
  }

private:
  [[nodiscard]] static constexpr bool can_tell(const characteristic &c) noexcept {
    return (static_cast<unsigned>(c.properties) & (notify | indicate)) != 0;
  }
  /** @brief How many handles it takes; at most 65536, which is too many. */
  [[nodiscard]] static constexpr std::uint32_t size_of(const service &s) noexcept {
    std::uint32_t n = 1;
    for (const characteristic &c : s.characteristics) {
      n = std::min(n + 2U + (can_tell(c) ? 1U : 0U) + (c.description.empty() ? 0U : 1U), std::uint32_t{65536});
    }
    return n;
  }
  /** @brief Where `each` is. */
  struct walk {
    std::uint32_t next{1};
    std::uint16_t order{0};

    [[nodiscard]] std::uint16_t take() noexcept { return static_cast<std::uint16_t>(next++); }
    /** @brief The attributes of one service; false if that was enough. */
    template <typename F> [[nodiscard]] bool through(const service &in, F &f) noexcept {
      const std::uint32_t size = size_of(in);
      if (size > 65536U - next) {
        return false; // more than handles can name
      }
      const auto last = static_cast<std::uint16_t>(next + size - 1U);
      if (!f(attribute{attribute::kind::service, take(), last, 0, in, nullopt})) {
        return false;
      }
      for (const characteristic &c : in.characteristics) {
        for (const auto k : {attribute::kind::declaration, attribute::kind::value, attribute::kind::configuration,
                             attribute::kind::description}) {
          const bool there = k == attribute::kind::configuration ? can_tell(c)
                             : k == attribute::kind::description ? !c.description.empty()
                                                                 : true;
          if (there && !f(attribute{k, take(), last, order, in, c})) {
            return false;
          }
        }
        order = static_cast<std::uint16_t>(order + (can_tell(c) ? 1U : 0U));
      }
      return true;
    }
  };
  static constexpr array<characteristic, 2> about{{{name_id, 0x2A00, ble::read}, {appearance_id, 0x2A01, ble::read}}};
  /** @brief Generic Access, with the name, and Generic Attribute, with nothing: the services do not change. */
  static constexpr array<service, 2> both{{{0x1800, span<const characteristic>(about)}, {0x1801}}};
  span<const service> own_;
};

/** @brief Who a device says it is, in the service that all have. */
struct RELOCO_POINTER identity {
  string_view name{"reloco"};
  std::uint16_t appearance{0};
};

/** @brief What a server keeps for a connection: what the other side wants to be told. */
template <std::size_t Subscriptions> struct gatt_peer {
  link_id link{0};
  std::uint16_t mtu{detail::least_mtu};
  array<std::uint8_t, Subscriptions> wants{}; // 1: notifications, 2: indications
  protection has{protection::none};

  /** @brief Whether it may have the value of @p c. */
  [[nodiscard]] bool may(const characteristic &c) const noexcept { return has >= c.needs; }
};

/** @brief Answers what other devices ask about the values of this one. */
class RELOCO_POINTER gatt_server {
  using kind = attribute::kind;
  using att = detail::att;

public:
  /** @brief @p long_write: room for a value that is too long for one message, for all connections; without it, such are
   * refused. @p mtu: the longest message that can be taken. */
  gatt_server(const gatt_table &table, const identity &me, span<std::byte> long_write RELOCO_LIFETIMEBOUND,
              std::uint16_t mtu) noexcept
      : table_(table), me_(me), room_(long_write), mtu_(mtu) {}

  [[nodiscard]] const gatt_table &table() const noexcept RELOCO_LIFETIMEBOUND { return table_; }

  /** @brief Answers @p in, which is for a server. How many bytes of @p out the answer has; 0: none is to be sent.
   * @p out has room for a message of the connection's MTU. */
  template <typename App, std::size_t N>
  [[nodiscard]] std::size_t answer(gatt_peer<N> &peer, span<const std::byte> in, span<std::byte> out,
                                   App &app) noexcept {
    if (in.empty() || out.size() < detail::least_mtu) {
      return 0;
    }
    out = out.first(std::min<std::size_t>(out.size(), peer.mtu));
    const auto opcode = std::to_integer<std::uint8_t>(in[0]);
    const auto handle = in.size() >= 3U ? detail::get16(in, 1) : std::uint16_t{0};
    const auto least = [&in](std::size_t size) noexcept { return in.size() >= size; };
    const auto no = [&](att_error why) noexcept { return error(out, opcode, handle, why); };
    switch (static_cast<att>(opcode)) {
    case att::mtu_request: {
      if (in.size() != 3U) {
        return error(out, opcode, 0, att_error::invalid_pdu);
      }
      detail::att_writer w(out, att::mtu_response);
      w.two(mtu_);
      peer.mtu = std::max<std::uint16_t>(std::min(handle, mtu_), detail::least_mtu);
      return w.size();
    }
    case att::find_information_request:
      return in.size() == 5U ? find_information(in, out) : error(out, opcode, 0, att_error::invalid_pdu);
    case att::find_by_value_request:
      return least(7) ? find_by_value(in, out) : error(out, opcode, 0, att_error::invalid_pdu);
    case att::read_by_type_request:
      return in.size() == 7U || in.size() == 21U ? read_by_type(peer, in, out, app)
                                                 : error(out, opcode, 0, att_error::invalid_pdu);
    case att::read_by_group_request:
      return in.size() == 7U || in.size() == 21U ? read_by_group(in, out)
                                                 : error(out, opcode, 0, att_error::invalid_pdu);
    case att::read_request:
    case att::read_blob_request: {
      const bool blob = static_cast<att>(opcode) == att::read_blob_request;
      if (in.size() != (blob ? 5U : 3U)) {
        return error(out, opcode, 0, att_error::invalid_pdu);
      }
      const auto a = table_.find(handle);
      if (!a) {
        return no(att_error::invalid_handle);
      }
      detail::att_writer w(out, blob ? att::read_blob_response : att::read_response);
      const read_result n = read(peer, *a, blob ? detail::get16(in, 3) : std::size_t{0}, w.rest(), app);
      if (!n) {
        return no(n.error());
      }
      w.skip(*n);
      return w.size();
    }
    case att::read_multiple_request:
      return least(5) && in.size() % 2U == 1U ? read_multiple(peer, in, out, app)
                                              : error(out, opcode, 0, att_error::invalid_pdu);
    case att::write_request: {
      if (!least(3)) {
        return error(out, opcode, 0, att_error::invalid_pdu);
      }
      const att_error e = write(peer, handle, in.subspan(3), true, app);
      return e == att_error::none ? detail::att_writer(out, att::write_response).size() : no(e);
    }
    case att::write_command:
      if (least(3)) {
        (void)write(peer, handle, in.subspan(3), false, app);
      }
      return 0;
    case att::prepare_write_request:
      return least(5) ? prepare(peer, in, out) : error(out, opcode, 0, att_error::invalid_pdu);
    case att::execute_write_request:
      return in.size() == 2U ? execute(peer, in, out, app) : error(out, opcode, 0, att_error::invalid_pdu);
    default:
      // Nothing is said to a command that is not known.
      return (opcode & 0x40U) != 0 || static_cast<att>(opcode) == att::confirmation
                 ? 0
                 : error(out, opcode, 0, att_error::request_not_supported);
    }
  }
  /** @brief A connection is over: what it had begun to write is forgotten. */
  void forget(link_id link) noexcept {
    if (writer_ == link) {
      writer_ = nullopt;
    }
  }

  /** @brief A notification or an indication with @p value; 0 if it is too long for the connection. */
  template <std::size_t N>
  [[nodiscard]] static std::size_t tell(const gatt_peer<N> &peer, std::uint16_t handle, span<const std::byte> value,
                                        bool indication, span<std::byte> out) noexcept {
    if (value.size() + 3U > peer.mtu || value.size() + 3U > out.size()) {
      return 0;
    }
    detail::att_writer w(out, indication ? att::indication : att::notification);
    w.two(handle);
    w.all(value);
    return w.size();
  }

private:
  [[nodiscard]] static std::size_t error(span<std::byte> out, std::uint8_t opcode, std::uint16_t handle,
                                         att_error why) noexcept {
    detail::att_writer w(out, att::error_response);
    w.byte(opcode);
    w.two(handle);
    w.byte(static_cast<std::uint8_t>(why));
    return w.size();
  }
  /** @brief The range that a question is about; nothing if it is none. */
  struct range {
    std::uint16_t first;
    std::uint16_t last;
    [[nodiscard]] bool is_valid() const noexcept { return first != 0 && first <= last; }
    [[nodiscard]] bool has(std::uint16_t h) const noexcept { return h >= first && h <= last; }
  };
  [[nodiscard]] static range range_of(span<const std::byte> in) noexcept {
    return {detail::get16(in, 1), detail::get16(in, 3)};
  }

  /** @brief Gives what an attribute is now. */
  template <typename App, std::size_t N>
  [[nodiscard]] read_result read(const gatt_peer<N> &peer, const attribute &a, std::size_t offset, span<std::byte> out,
                                 App &app) const noexcept {
    array<std::byte, 19> made{};
    switch (a.what) {
    case kind::service:
      return give(a.in->type.bytes(), offset, out);
    case kind::declaration: {
      const auto type = a.of->type.bytes();
      made[0] = static_cast<std::byte>(a.of->properties);
      detail::put16(made, 1, static_cast<std::uint16_t>(a.handle + 1U));
      made.as_span().subspan(3, type.size()).copy_from(type);
      return give(span<const std::byte>(made).first(3U + type.size()), offset, out);
    }
    case kind::configuration:
      made[0] = static_cast<std::byte>(a.order < N ? peer.wants[a.order] : 0U);
      return give(span<const std::byte>(made).first(2), offset, out);
    case kind::description:
      return give(a.of->description, offset, out);
    case kind::value:
      break;
    }
    if (a.of->id == gatt_table::name_id) {
      return give(me_.name, offset, out);
    }
    if (a.of->id == gatt_table::appearance_id) {
      detail::put16(made, 0, me_.appearance);
      return give(span<const std::byte>(made).first(2), offset, out);
    }
    if ((static_cast<unsigned>(a.of->properties) & ble::read) == 0) {
      return refuse(att_error::read_not_permitted);
    }
    if (!peer.may(*a.of)) {
      return refuse(att_error::insufficient_authentication);
    }
    const read_result n = app.read(peer.link, a.of->id, offset, out);
    return n && *n > out.size() ? refuse(att_error::unlikely) : n;
  }
  template <typename App, std::size_t N>
  [[nodiscard]] att_error write(gatt_peer<N> &peer, std::uint16_t handle, span<const std::byte> value, bool request,
                                App &app) noexcept {
    const auto a = table_.find(handle);
    if (!a) {
      return att_error::invalid_handle;
    }
    if (a->what == kind::configuration) {
      if (value.size() != 2U) {
        return att_error::invalid_length;
      }
      const auto how = std::to_integer<unsigned>(value[0]) & 3U;
      const auto can = static_cast<unsigned>(a->of->properties);
      if (((how & 1U) != 0 && (can & notify) == 0) || ((how & 2U) != 0 && (can & indicate) == 0)) {
        return att_error::value_not_allowed;
      }
      if (!peer.may(*a->of)) {
        return att_error::insufficient_authentication;
      }
      if (a->order >= N) {
        return att_error::insufficient_resources;
      }
      if (peer.wants[a->order] != how) {
        peer.wants[a->order] = static_cast<std::uint8_t>(how);
        app.subscribed(peer.link, a->of->id, how);
      }
      return att_error::none;
    }
    if (a->what != kind::value ||
        (static_cast<unsigned>(a->of->properties) & (request ? ble::write : write_without_response)) == 0) {
      return att_error::write_not_permitted;
    }
    if (!peer.may(*a->of)) {
      return att_error::insufficient_authentication;
    }
    return app.write(peer.link, a->of->id, value);
  }

  [[nodiscard]] std::size_t find_information(span<const std::byte> in, span<std::byte> out) const noexcept {
    const range r = range_of(in);
    if (!r.is_valid()) {
      return error(out, 0x04, r.first, att_error::invalid_handle);
    }
    detail::att_writer w(out, att::find_information_response);
    std::size_t each = 0; // the size of their UUIDs, which all have to have
    table_.each([&](attribute a) noexcept {
      if (!r.has(a.handle)) {
        return a.handle < r.first;
      }
      const uuid type = a.type();
      const auto bytes = type.bytes();
      if (each == 0) {
        each = bytes.size();
        w.byte(each == 2U ? 1U : 2U);
      }
      if (bytes.size() != each || w.left() < 2U + each) {
        return false;
      }
      w.two(a.handle);
      w.all(bytes);
      return true;
    });
    return each != 0 ? w.size() : error(out, 0x04, r.first, att_error::attribute_not_found);
  }
  /** @brief The services of one type; of other attributes nobody asks this. */
  [[nodiscard]] std::size_t find_by_value(span<const std::byte> in, span<std::byte> out) const noexcept {
    const range r = range_of(in);
    if (!r.is_valid()) {
      return error(out, 0x06, r.first, att_error::invalid_handle);
    }
    const auto wanted = uuid::from(in.subspan(7));
    detail::att_writer w(out, att::find_by_value_response);
    if (detail::get16(in, 5) == detail::primary_service && wanted) {
      table_.each([&](attribute a) noexcept {
        if (r.has(a.handle) && a.what == kind::service && a.in->type == *wanted) {
          if (w.left() < 4U) {
            return false;
          }
          w.two(a.handle);
          w.two(a.last);
        }
        return a.handle < r.last;
      });
    }
    return w.size() > 1U ? w.size() : error(out, 0x06, r.first, att_error::attribute_not_found);
  }
  template <typename App, std::size_t N>
  [[nodiscard]] std::size_t read_by_type(const gatt_peer<N> &peer, span<const std::byte> in, span<std::byte> out,
                                         App &app) const noexcept {
    const range r = range_of(in);
    const auto wanted = uuid::from(in.subspan(5));
    if (!r.is_valid() || !wanted) {
      return error(out, 0x08, r.first, att_error::invalid_handle);
    }
    detail::att_writer w(out, att::read_by_type_response);
    std::size_t each = 0;
    std::size_t refused = 0;
    table_.each([&](attribute a) noexcept {
      if (!r.has(a.handle) || a.type() != *wanted) {
        return a.handle < r.last;
      }
      const std::size_t before = each != 0 ? 2U : 3U; // the handle, and once how long each is
      if (w.left() < before) {
        return false;
      }
      const std::size_t most = std::min<std::size_t>(w.left() - before, each != 0 ? each : 253U);
      if (most < each) {
        return false;
      }
      // A longer value than the first one is not in this answer, so there has to be room to notice it.
      const auto to = w.rest().subspan(before, std::min(w.left() - before, std::max<std::size_t>(most, 253U)));
      const read_result n = read(peer, a, 0, to, app);
      if (!n) {
        refused = each == 0 ? error(out, 0x08, a.handle, n.error()) : 0U;
        return false;
      }
      if (each != 0 && *n != each) {
        return false;
      }
      if (each == 0) {
        each = std::min<std::size_t>(*n, 253U);
        w.byte(static_cast<std::uint8_t>(each + 2U));
        if (each == 0) { // an empty value: only this one
          w.two(a.handle);
          each = 256;
          return false;
        }
      }
      w.two(a.handle);
      w.skip(each);
      return a.handle < r.last;
    });
    return refused != 0 ? refused : each != 0 ? w.size() : error(out, 0x08, r.first, att_error::attribute_not_found);
  }
  [[nodiscard]] std::size_t read_by_group(span<const std::byte> in, span<std::byte> out) const noexcept {
    const range r = range_of(in);
    if (!r.is_valid()) {
      return error(out, 0x10, r.first, att_error::invalid_handle);
    }
    if (uuid::from(in.subspan(5)) != uuid(detail::primary_service)) {
      return error(out, 0x10, r.first, att_error::unsupported_group_type);
    }
    detail::att_writer w(out, att::read_by_group_response);
    std::size_t each = 0;
    table_.each([&](attribute a) noexcept {
      if (!r.has(a.handle) || a.what != kind::service) {
        return a.handle < r.last;
      }
      const auto type = a.in->type.bytes();
      if (each == 0) {
        each = type.size();
        w.byte(static_cast<std::uint8_t>(each + 4U));
      }
      if (type.size() != each || w.left() < each + 4U) {
        return false;
      }
      w.two(a.handle);
      w.two(a.last);
      w.all(type);
      return true;
    });
    return each != 0 ? w.size() : error(out, 0x10, r.first, att_error::attribute_not_found);
  }
  template <typename App, std::size_t N>
  [[nodiscard]] std::size_t read_multiple(const gatt_peer<N> &peer, span<const std::byte> in, span<std::byte> out,
                                          App &app) const noexcept {
    detail::att_writer w(out, att::read_multiple_response);
    for (std::size_t at = 1; at < in.size(); at += 2U) {
      const std::uint16_t handle = detail::get16(in, at);
      const auto a = table_.find(handle);
      const read_result n = a ? read(peer, *a, 0, w.rest(), app) : refuse(att_error::invalid_handle);
      if (!n) {
        return error(out, 0x0E, handle, n.error());
      }
      w.skip(*n);
    }
    return w.size();
  }

  // ---- values that are too long for one message ----

  template <std::size_t N>
  [[nodiscard]] std::size_t prepare(const gatt_peer<N> &peer, span<const std::byte> in, span<std::byte> out) noexcept {
    const std::uint16_t handle = detail::get16(in, 1);
    const std::size_t offset = detail::get16(in, 3);
    const auto part = in.subspan(5);
    const auto a = table_.find(handle);
    if (!a) {
      return error(out, 0x16, handle, att_error::invalid_handle);
    }
    if (a->what != kind::value || (static_cast<unsigned>(a->of->properties) & ble::write) == 0) {
      return error(out, 0x16, handle, att_error::write_not_permitted);
    }
    if (!peer.may(*a->of)) {
      return error(out, 0x16, handle, att_error::insufficient_authentication);
    }
    if (writer_ != peer.link) {
      if (writer_.has_value()) { // another connection has the room
        return error(out, 0x16, handle, att_error::prepare_queue_full);
      }
      writer_ = peer.link;
      written_ = handle;
      size_ = 0;
      good_ = true;
    }
    if (handle != written_ || offset > room_.size() || part.size() > room_.size() - offset) {
      return error(out, 0x16, handle, att_error::prepare_queue_full);
    }
    if (in.size() > out.size()) {
      return error(out, 0x16, handle, att_error::invalid_pdu);
    }
    good_ = good_ && offset == size_; // what is wrong with it is said at the end
    if (good_) {
      room_.subspan(offset, part.size()).copy_from(part);
      size_ += part.size();
    }
    out.first(in.size()).copy_from(in);
    out[0] = static_cast<std::byte>(att::prepare_write_response);
    return in.size();
  }
  template <typename App, std::size_t N>
  [[nodiscard]] std::size_t execute(gatt_peer<N> &peer, span<const std::byte> in, span<std::byte> out,
                                    App &app) noexcept {
    att_error e = att_error::none;
    if (writer_ == peer.link) {
      writer_ = nullopt;
      if (in[1] == std::byte{1}) {
        e = good_ ? app.write(peer.link, table_.find(written_)->of->id, room_.first(size_)) : att_error::invalid_offset;
      }
    }
    return e == att_error::none ? detail::att_writer(out, att::execute_write_response).size()
                                : error(out, 0x18, written_, e);
  }

  gatt_table table_;
  identity me_;
  span<std::byte> room_;
  std::uint16_t mtu_;
  optional<link_id> writer_{}; // whose long value is in `room_`
  std::uint16_t written_{0};
  std::size_t size_{0};
  bool good_{true};
};

/** @brief Asks another device about its values. Each question is a message that is to be sent; the answers come to
 * `received`, which tells the application, and may have the next message. */
class gatt_client {
  using att = detail::att;

public:
  /** @brief Whether a question is still open: then no other one can be asked. */
  [[nodiscard]] bool is_busy() const noexcept { return asked_ != question::none; }
  [[nodiscard]] std::uint16_t mtu() const noexcept { return mtu_; }
  /** @brief The other side has asked for it, and the server agreed: it is the same for both ways. */
  void agreed(std::uint16_t mtu) noexcept { mtu_ = mtu; }

  /** @brief Agrees on how long a message may be; once for a connection, before anything else. */
  [[nodiscard]] result<std::size_t> exchange_mtu(std::uint16_t mine, span<std::byte> out) noexcept {
    RELOCO_RETURN_IF_ERROR(ask(question::mtu, 0, 0));
    own_mtu_ = mine;
    detail::att_writer w(out, att::mtu_request);
    w.two(mine);
    return w.size();
  }
  /** @brief All its services: `found_service` for each, then `done`. */
  [[nodiscard]] result<std::size_t> find_services(span<std::byte> out) noexcept {
    RELOCO_RETURN_IF_ERROR(ask(question::services, 1, 0xFFFF));
    return next_of_range(out);
  }
  /** @brief Those of one type. */
  [[nodiscard]] result<std::size_t> find_services(const uuid &type, span<std::byte> out) noexcept {
    RELOCO_RETURN_IF_ERROR(ask(question::service_by_type, 1, 0xFFFF));
    type_ = type;
    return next_of_range(out);
  }
  /** @brief The characteristics in a service, by its first and last handle: `found_characteristic` for each. */
  [[nodiscard]] result<std::size_t> find_characteristics(std::uint16_t first, std::uint16_t last,
                                                         span<std::byte> out) noexcept {
    RELOCO_RETURN_IF_ERROR(ask(question::characteristics, first, last));
    return next_of_range(out);
  }
  /** @brief All attributes from @p first to @p last: behind a value its descriptors. `found_descriptor` for each. */
  [[nodiscard]] result<std::size_t> find_descriptors(std::uint16_t first, std::uint16_t last,
                                                     span<std::byte> out) noexcept {
    RELOCO_RETURN_IF_ERROR(ask(question::descriptors, first, last));
    return next_of_range(out);
  }
  /** @brief A value of any length: `value` for each part. */
  [[nodiscard]] result<std::size_t> read(std::uint16_t handle, span<std::byte> out) noexcept {
    RELOCO_RETURN_IF_ERROR(ask(question::read, handle, handle));
    detail::att_writer w(out, att::read_request);
    w.two(handle);
    return w.size();
  }
  /** @brief Writes a value of up to `mtu() - 3` bytes. */
  [[nodiscard]] result<std::size_t> write(std::uint16_t handle, span<const std::byte> value,
                                          span<std::byte> out) noexcept {
    RELOCO_RETURN_IF_ERROR(fits(value, out));
    RELOCO_RETURN_IF_ERROR(ask(question::write, handle, handle));
    detail::att_writer w(out, att::write_request);
    w.two(handle);
    w.all(value);
    return w.size();
  }
  /** @brief The same without an answer, at any time. */
  [[nodiscard]] result<std::size_t> write_without_response(std::uint16_t handle, span<const std::byte> value,
                                                           span<std::byte> out) const noexcept {
    RELOCO_RETURN_IF_ERROR(fits(value, out));
    detail::att_writer w(out, att::write_command);
    w.two(handle);
    w.all(value);
    return w.size();
  }

  /** @brief Takes @p in, which is for a client. How many bytes of @p out the next message has; 0: none is needed. */
  template <typename App>
  [[nodiscard]] std::size_t received(link_id link, span<const std::byte> in, span<std::byte> out, App &app) noexcept {
    if (in.empty()) {
      return 0;
    }
    const auto opcode = static_cast<att>(std::to_integer<std::uint8_t>(in[0]));
    if (opcode == att::notification || opcode == att::indication) {
      if (in.size() >= 3U) {
        app.notified(link, detail::get16(in, 1), in.subspan(3));
      }
      return opcode == att::indication ? detail::att_writer(out, att::confirmation).size() : 0U;
    }
    if (asked_ == question::none) {
      return 0;
    }
    const question q = asked_;
    if (opcode == att::error_response) {
      const auto why = in.size() == 5U ? static_cast<att_error>(std::to_integer<std::uint8_t>(in[4])) : att_error::lost;
      // A search ends so, and the end of a value that is as long as a message.
      const bool end = (why == att_error::attribute_not_found && is_search(q)) ||
                       (q == question::read && offset_ != 0 &&
                        (why == att_error::invalid_offset || static_cast<unsigned>(why) == 0x0BU));
      return finish(link, end || q == question::mtu ? att_error::none : why, app);
    }
    switch (q) {
    case question::none:
      break;
    case question::mtu:
      if (opcode == att::mtu_response && in.size() == 3U) {
        mtu_ = std::max<std::uint16_t>(std::min(detail::get16(in, 1), own_mtu_), detail::least_mtu);
        return finish(link, att_error::none, app);
      }
      break;
    case question::services:
      if (opcode == att::read_by_group_response && in.size() >= 2U) {
        return services(link, in, out, app);
      }
      break;
    case question::service_by_type:
      if (opcode == att::find_by_value_response && in.size() >= 5U && in.size() % 4U == 1U) {
        return services_of_type(link, in, out, app);
      }
      break;
    case question::characteristics:
      if (opcode == att::read_by_type_response && in.size() >= 2U) {
        return characteristics(link, in, out, app);
      }
      break;
    case question::descriptors:
      if (opcode == att::find_information_response && in.size() >= 2U) {
        return descriptors(link, in, out, app);
      }
      break;
    case question::read:
      if (opcode == (offset_ == 0 ? att::read_response : att::read_blob_response)) {
        const auto part = in.subspan(1);
        app.value(link, first_, offset_, part);
        offset_ += part.size();
        if (in.size() < mtu_ || offset_ > 0xFFFFU) {
          return finish(link, att_error::none, app);
        }
        detail::att_writer w(out, att::read_blob_request); // there may be more
        w.two(first_);
        w.two(static_cast<std::uint16_t>(offset_));
        return w.size();
      }
      break;
    case question::write:
      if (opcode == att::write_response) {
        return finish(link, att_error::none, app);
      }
      break;
    }
    return finish(link, att_error::lost, app);
  }

private:
  enum class question : std::uint8_t {
    none,
    mtu,
    services,
    service_by_type,
    characteristics,
    descriptors,
    read,
    write,
  };
  [[nodiscard]] static constexpr bool is_search(question q) noexcept {
    return q == question::services || q == question::service_by_type || q == question::characteristics ||
           q == question::descriptors;
  }
  [[nodiscard]] result<void> ask(question q, std::uint16_t first, std::uint16_t last) noexcept {
    if (is_busy()) {
      return reloco::unexpected(error::busy);
    }
    if (q != question::mtu && (first == 0 || first > last)) {
      return reloco::unexpected(error::invalid_argument);
    }
    asked_ = q;
    first_ = first;
    last_ = last;
    offset_ = 0;
    return {};
  }
  [[nodiscard]] result<void> fits(span<const std::byte> value, span<std::byte> out) const noexcept {
    return value.size() + 3U <= std::min<std::size_t>(mtu_, out.size()) ? result<void>()
                                                                        : reloco::unexpected(error::message_too_large);
  }
  template <typename App> [[nodiscard]] std::size_t finish(link_id link, att_error why, App &app) noexcept {
    asked_ = question::none; // so that the application can ask the next one
    app.done(link, why);
    return 0;
  }
  /** @brief The question for what is left of a range. */
  [[nodiscard]] std::size_t next_of_range(span<std::byte> out) const noexcept {
    const att opcode = asked_ == question::services          ? att::read_by_group_request
                       : asked_ == question::service_by_type ? att::find_by_value_request
                       : asked_ == question::characteristics ? att::read_by_type_request
                                                             : att::find_information_request;
    detail::att_writer w(out, opcode);
    w.two(first_);
    w.two(last_);
    if (asked_ == question::characteristics) {
      w.two(detail::characteristic_declaration);
    } else if (asked_ != question::descriptors) {
      w.two(detail::primary_service);
    }
    if (asked_ == question::service_by_type) {
      w.all(type_.bytes());
    }
    return w.size();
  }
  /** @brief Goes on behind @p handle, or ends. */
  template <typename App>
  [[nodiscard]] std::size_t go_on(link_id link, std::uint16_t handle, span<std::byte> out, App &app) noexcept {
    if (handle >= last_) {
      return finish(link, att_error::none, app);
    }
    if (handle < first_) { // it has said this already, and would do so for ever
      return finish(link, att_error::lost, app);
    }
    first_ = static_cast<std::uint16_t>(handle + 1U);
    return next_of_range(out);
  }
  template <typename App>
  [[nodiscard]] std::size_t services(link_id link, span<const std::byte> in, span<std::byte> out, App &app) noexcept {
    const auto each = std::to_integer<std::size_t>(in[1]);
    const auto all = in.subspan(2);
    if ((each != 6U && each != 20U) || all.empty() || all.size() % each != 0) {
      return finish(link, att_error::lost, app);
    }
    std::uint16_t last = 0;
    for (std::size_t at = 0; at < all.size(); at += each) {
      last = detail::get16(all, at + 2U);
      app.found_service(link, *uuid::from(all.subspan(at + 4U, each - 4U)), detail::get16(all, at), last);
    }
    return go_on(link, last, out, app);
  }
  template <typename App>
  [[nodiscard]] std::size_t services_of_type(link_id link, span<const std::byte> in, span<std::byte> out,
                                             App &app) noexcept {
    std::uint16_t last = 0;
    for (std::size_t at = 1; at < in.size(); at += 4U) {
      last = detail::get16(in, at + 2U);
      app.found_service(link, type_, detail::get16(in, at), last);
    }
    return go_on(link, last, out, app);
  }
  template <typename App>
  [[nodiscard]] std::size_t characteristics(link_id link, span<const std::byte> in, span<std::byte> out,
                                            App &app) noexcept {
    const auto each = std::to_integer<std::size_t>(in[1]);
    const auto all = in.subspan(2);
    if ((each != 7U && each != 21U) || all.empty() || all.size() % each != 0) {
      return finish(link, att_error::lost, app);
    }
    std::uint16_t handle = 0;
    for (std::size_t at = 0; at < all.size(); at += each) {
      handle = detail::get16(all, at);
      app.found_characteristic(link, *uuid::from(all.subspan(at + 5U, each - 5U)),
                               static_cast<property>(std::to_integer<std::uint8_t>(all[at + 2U])),
                               detail::get16(all, at + 3U));
    }
    return go_on(link, handle, out, app);
  }
  template <typename App>
  [[nodiscard]] std::size_t descriptors(link_id link, span<const std::byte> in, span<std::byte> out,
                                        App &app) noexcept {
    const std::size_t each = in[1] == std::byte{1} ? 4U : 18U;
    const auto all = in.subspan(2);
    if (in[1] == std::byte{0} || in[1] > std::byte{2} || all.empty() || all.size() % each != 0) {
      return finish(link, att_error::lost, app);
    }
    std::uint16_t handle = 0;
    for (std::size_t at = 0; at < all.size(); at += each) {
      handle = detail::get16(all, at);
      app.found_descriptor(link, *uuid::from(all.subspan(at + 2U, each - 2U)), handle);
    }
    return go_on(link, handle, out, app);
  }

  question asked_{question::none};
  std::uint16_t mtu_{detail::least_mtu};
  std::uint16_t own_mtu_{detail::least_mtu};
  std::uint16_t first_{0}; // what is left of the range, or the handle
  std::uint16_t last_{0};
  std::size_t offset_{0};
  uuid type_{};
};

} // namespace reloco::ble
