// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ble_host.hpp
 * @brief Bluetooth Low Energy for a device with a controller that speaks HCI: it is found by phones, finds others, and
 * talks with them about values (`ble_gatt.hpp`). No I/O, and no allocation.
 *
 * @code
 * ble::options mine;
 * mine.me = {"Pulse", 0x0340};
 * ble::host<> host(mine, services);                         // services and my_app: as in ble_gatt.hpp
 * my_app app;
 *
 * ble::advertisement ad;
 * ad.flags().name("Pulse").service(0x180D);
 * (void)host.advertise(ad);                                 // once the controller works; and until somebody connects
 *
 * ble::h4_reader<> reader;
 * for (;;) {
 *   while (auto p = host.poll(app, now())) { uart.write(static_cast<std::byte>(p->type)); uart.write(p->bytes); }
 *   auto bytes = uart.read_until(host.wake_at());
 *   while (auto p = reader.take(bytes)) { host.received(*p, app); }
 *   if (beat) (void)host.notify(app.link, rate, *beat);     // false: nobody wants to know
 *   if (app.gone) (void)host.advertise(ad);
 * }
 * @endcode
 *
 * The other way round, `scan` and `connect` lead to a device, and then `find_services`, `find_characteristics`, `read`,
 * `write` and `subscribe` ask it, one after the other: each ends with `done`, and only then can the next one begin.
 *
 * - The functions of the application are called from within `received` and `poll`, and cannot call the host: they note
 *   what is to be done afterwards.
 * - `host<Links, Mtu, Queue, Subscriptions, Security>`: how many connections at once; the longest message, for which
 *   each connection has room 4 + `Queue` times; how many notifications can wait; for how many values a connection can
 *   ask to be told; and whether devices can pair (`ble_security.hpp`). 23 is the least for `Mtu`, and 247 fits into one
 * packet on the air.
 * - It needs a controller of Bluetooth 4.0 or newer, and uses what all of them have.
 * - Nothing is encrypted, and pairing is refused, unless `Security` says otherwise: see `ble_security.hpp`.
 * - Not here: L2CAP channels, extended and periodic advertising, audio, lists of devices that may connect.
 */

#include "array.hpp"
#include "ble.hpp"
#include "ble_gatt.hpp"
#include "ble_security.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::ble {

/** @brief What a host borrows and how it behaves. */
struct RELOCO_POINTER options {
  identity me{};
  /** @brief Advertise and connect with this address (`address::from_random`), and not with that of the controller. Some
   * controllers have none of their own. */
  optional<address> random_address{};
  span<std::byte> long_write{};   ///< Room for values that others write in parts, for all connections.
  std::uint16_t data_length{251}; ///< So many bytes in a packet on the air, if both controllers can; 27 is the least.
  security_options pairing{};     ///< For a host with `security`.
};
/** @brief How often two devices meet, and when they give up. */
struct connection_parameters {
  std::uint16_t least_interval{24}; ///< In units of 1.25 ms; 6 to 3200.
  std::uint16_t most_interval{40};
  std::uint16_t latency{0};   ///< So many times the peripheral may stay away, to save power.
  std::uint16_t timeout{400}; ///< In units of 10 ms, without hearing anything.

  [[nodiscard]] constexpr bool is_valid() const noexcept {
    return least_interval >= 6U && least_interval <= most_interval && most_interval <= 3200U && latency < 500U &&
           timeout >= 10U && timeout <= 3200U &&
           std::uint32_t{timeout} * 4U > (std::uint32_t{latency} + 1U) * most_interval; // in 2.5 ms
  }
};
struct advertise_parameters {
  std::uint16_t least_interval{160}; ///< In units of 0.625 ms; 32 to 16384.
  std::uint16_t most_interval{240};
  bool connectable{true};
};
struct scan_parameters {
  std::uint16_t interval{96}; ///< In units of 0.625 ms; 4 to 16384.
  std::uint16_t window{48};   ///< Of that, so long it listens.
  bool active{true};          ///< Asks each one for more.
  bool repeat{false};         ///< Reports the same device each time it is heard.
};

template <std::size_t Links = 1, std::uint16_t Mtu = 247, std::size_t Queue = 3, std::size_t Subscriptions = 8,
          typename Security = no_security>
class RELOCO_OWNER host {
  static_assert(Links >= 1 && Links <= 32, "host: 1 to 32 connections");
  static_assert(Mtu >= detail::least_mtu && Mtu <= 517, "host: an MTU is from 23 to 517 bytes");
  static_assert(Queue >= 1, "host: a notification has to wait somewhere");
  static_assert(!Security::on || Mtu >= 65, "host: to pair, messages of 65 bytes are needed");

  static constexpr std::size_t head = 4; // of L2CAP
  static constexpr std::uint16_t att_channel = 4;
  static constexpr std::uint16_t signal_channel = 5;
  static constexpr std::uint16_t security_channel = 6;

  enum : std::uint16_t {
    disconnect_command = 0x0406,
    event_mask_command = 0x0C01,
    reset_command = 0x0C03,
    read_buffer_command = 0x1005,
    read_address_command = 0x1009,
    le_event_mask_command = 0x2001,
    le_read_buffer_command = 0x2002,
    le_random_address_command = 0x2005,
    le_advertise_parameters_command = 0x2006,
    le_advertise_data_command = 0x2008,
    le_scan_response_command = 0x2009,
    le_advertise_command = 0x200A,
    le_scan_parameters_command = 0x200B,
    le_scan_command = 0x200C,
    le_connect_command = 0x200D,
    le_cancel_connect_command = 0x200E,
    le_update_command = 0x2013,
    le_encrypt_command = 0x2019,
    le_give_key_command = 0x201A,
    le_refuse_key_command = 0x201B,
    le_data_length_command = 0x2022,
  };
  /** @brief A message with its L2CAP head, on its way out. */
  template <std::size_t Size> struct message {
    array<std::byte, head + Size> bytes{};
    std::size_t size{0}; // 0: none

    [[nodiscard]] span<std::byte> content() noexcept RELOCO_LIFETIMEBOUND { return bytes.as_span().subspan(head); }
    void set(std::uint16_t channel, std::size_t n) noexcept {
      detail::put16(bytes, 0, static_cast<std::uint16_t>(n));
      detail::put16(bytes, 2, channel);
      size = n == 0 ? 0 : head + n;
    }
  };
  /** @brief A packet on its way to the controller. */
  struct packet_room {
    array<std::byte, 8U + Mtu + 16U> bytes{}; // a command has at most 35

    /** @brief Begins a command with @p size bytes, which are zero. */
    [[nodiscard]] span<std::byte> command(std::uint16_t opcode, std::size_t size) noexcept RELOCO_LIFETIMEBOUND {
      detail::put16(bytes, 0, opcode);
      bytes[2] = static_cast<std::byte>(size);
      const auto out = bytes.as_span().subspan(3, size);
      out.fill(std::byte{0});
      return out;
    }
    /** @brief The command to end a connection; its size. */
    [[nodiscard]] std::size_t disconnect(link_id id, std::uint8_t reason) noexcept {
      const auto out = command(disconnect_command, 3);
      detail::put16(out, 0, id);
      out[2] = static_cast<std::byte>(reason);
      return 6;
    }
    [[nodiscard]] span<const std::byte> first(std::size_t n) const noexcept RELOCO_LIFETIMEBOUND {
      return span<const std::byte>(bytes).first(n);
    }
  };
  enum class source : std::uint8_t { nothing, signal, security, confirm, reply, question, queue };
  struct connection {
    bool used{false};
    bool drop{false};    // it is to be disconnected
    bool dropped{false}; // the controller was told
    bool longer{false};  // longer packets are to be agreed on
    bool told{false};    // the application knows of it
    std::uint8_t reason{0x13};
    link_info info{};
    gatt_peer<Subscriptions> peer{};
    gatt_client client{};
    optional<connection_parameters> update{};
    optional<std::uint16_t> indicated{};
    optional<instant> asked_at{};     // a question to the other side
    optional<instant> indicated_at{}; // an indication
    std::uint16_t in_flight{0};       // packets that the controller has

    message<Mtu> reply{};
    message<Mtu> question{};
    message<28> signal{};
    array<message<Mtu>, Queue> queue{};
    std::size_t queue_first{0};
    std::size_t queue_size{0};
    bool was_full{false};
    array<std::byte, detail::least_mtu> early{}; // a question from before the application knew of the connection
    std::size_t early_size{0};
    bool confirm{false};
    source sending{source::nothing};
    std::size_t sent{0};
    typename Security::link secure{};
  };
  /** @brief A message that comes in packets. */
  struct inbound {
    array<std::byte, head + Mtu> bytes{}; // what came so far
    std::size_t size{0};
    std::size_t all{0};  // 0: none has begun
    std::size_t skip{0}; // so much is left of one that is too long

    /** @brief Takes a packet; whether a message is complete. */
    [[nodiscard]] bool take(span<const std::byte> part, bool begins) noexcept {
      if (begins) {
        size = 0;
        all = head;
        skip = 0;
      }
      while (!part.empty()) {
        if (skip != 0 || all == 0) {
          skip -= std::min(skip, part.size());
          return false;
        }
        const std::size_t n = std::min(all - size, part.size());
        bytes.as_span().subspan(size, n).copy_from(part.first(n));
        size += n;
        part = part.subspan(n);
        if (size == head && all == head) {
          all = head + detail::get16(bytes, 0);
          if (all > bytes.size()) {
            skip = all - head;
            all = 0;
          }
        }
        if (all != 0 && size == all) {
          all = 0;
          return size > head;
        }
      }
      return false;
    }
    [[nodiscard]] std::uint16_t channel() const noexcept { return detail::get16(bytes, 2); }
    [[nodiscard]] span<const std::byte> content() const noexcept RELOCO_LIFETIMEBOUND {
      return span<const std::byte>(bytes).subspan(head, size - head);
    }
  };

public:
  host(const options &o, span<const service> services RELOCO_LIFETIMEBOUND) noexcept
      : options_(o), server_(gatt_table(services), o.me, o.long_write, Mtu) {}

  // ---- with the controller ----

  /** @brief The next packet for the controller, which stays as it is until the next call; nothing if there is none. */
  template <typename App> [[nodiscard]] optional<hci_packet> poll(App &app, instant now) noexcept RELOCO_LIFETIMEBOUND {
    if (waiting_ && now >= waiting_until_) { // it does not answer: from the beginning
      const std::uint16_t command = *waiting_;
      restart(app);
      app.failed(command, 0xFF);
    }
    for (connection &l : links_) {
      if (l.used &&
          ((l.asked_at && now >= *l.asked_at + patience) || (l.indicated_at && now >= *l.indicated_at + patience))) {
        l.drop = true; // ATT: nothing can be asked any more
      }
      if constexpr (Security::on) {
        if (l.used && !l.drop && l.told) {
          secure_turn(l, app, now);
        }
      }
    }
    if (!waiting_ && commands_ != 0) {
      const std::size_t n = next_command();
      if (n != 0) {
        --commands_;
        waiting_ = detail::get16(packet_.bytes, 0);
        waiting_until_ = now + duration::from_secs(3);
        return hci_packet{hci_type::command, packet_.first(n)};
      }
    }
    for (std::size_t i = 0; i < Links && free_ != 0; ++i) {
      turn_ = (turn_ + 1U) % Links; // each gets its turn
      const std::size_t n = next_part(turn_, app, now);
      if (n != 0) {
        --free_;
        return hci_packet{hci_type::acl, packet_.first(n)};
      }
    }
    return nullopt;
  }
  /** @brief When `poll` has to be called even if nothing comes; nothing: not at all. */
  [[nodiscard]] optional<instant> wake_at() const noexcept {
    optional<instant> at;
    if (waiting_) {
      sooner(at, waiting_until_);
    }
    for (const connection &l : links_) {
      if (l.used && !l.drop && l.asked_at) {
        sooner(at, *l.asked_at + patience);
      }
      if (l.used && !l.drop && l.indicated_at) {
        sooner(at, *l.indicated_at + patience);
      }
      if constexpr (Security::on) {
        if (const auto until = l.secure.pair.until(); l.used && !l.drop && until) {
          sooner(at, *until);
        }
      }
    }
    return at;
  }
  /** @brief Takes a packet from the controller, and tells the application what it means. */
  template <typename App> void received(const hci_packet &p, App &app) noexcept {
    if (p.type == hci_type::event && p.bytes.size() >= 2U) {
      event(std::to_integer<unsigned>(p.bytes[0]), p.bytes.subspan(2), app);
    } else if (p.type == hci_type::acl && p.bytes.size() >= 4U) {
      data(p.bytes, app);
    }
  }

  /** @brief Begins again with the controller, such as after `bad_message` from `h4_reader`. All connections are over;
   * what was wanted otherwise stays wanted. It does so by itself if the controller fails or does not answer. */
  template <typename App> void restart(App &app) noexcept {
    for (std::size_t i = 0; i < Links; ++i) {
      if (links_[i].used) {
        over(links_[i].peer.link, 0x1F, app);
      }
    }
    setup_ = setup::reset;
    waiting_ = nullopt;
    commands_ = 1;
    stray_ = nullopt;
    advertising_.again();
    scanning_.again();
    connecting_.again();
  }

  /** @brief Whether the controller works. What is asked for before that is done then. */
  [[nodiscard]] bool is_ready() const noexcept { return setup_ == setup::done; }
  /** @brief The address that others see; nothing before the controller works. */
  [[nodiscard]] optional<address> own_address() const noexcept {
    return options_.random_address ? options_.random_address : public_address_;
  }

  // ---- finding each other ----

  /** @brief Lets others find this device, until one connects or `stop_advertising`. Calling it again changes what is
   * said. `capacity_exceeded` if nobody else can connect, or @p ad had no room for something. */
  [[nodiscard]] result<void> advertise(const advertisement &ad, const advertisement &when_asked = {},
                                       const advertise_parameters &how = {}) noexcept {
    if (how.least_interval < 32U || how.least_interval > how.most_interval || how.most_interval > 16384U) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (!ad.complete() || !when_asked.complete() || (how.connectable && !room_for_one())) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    ad_ = ad;
    when_asked_ = when_asked;
    advertise_how_ = how;
    advertising_.start();
    return {};
  }
  void stop_advertising() noexcept { advertising_.wanted = false; }
  /** @brief Whether others can find it, or soon will. */
  [[nodiscard]] bool is_advertising() const noexcept { return advertising_.wanted; }

  /** @brief Listens for others: `advertised` for each. */
  [[nodiscard]] result<void> scan(const scan_parameters &how = {}) noexcept {
    if (how.interval < 4U || how.interval > 16384U || how.window < 4U || how.window > how.interval) {
      return reloco::unexpected(error::invalid_argument);
    }
    scan_how_ = how;
    scanning_.start();
    return {};
  }
  void stop_scanning() noexcept { scanning_.wanted = false; }

  /** @brief Connects with a device as soon as it is heard, and stops scanning: then `connected`, or `failed`. `busy`
   * while another one is waited for. */
  [[nodiscard]] result<void> connect(const address &peer, const connection_parameters &how = {}) noexcept {
    if (!how.is_valid()) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (connecting_.wanted || connecting_.on || waiting_ == std::uint16_t{le_connect_command}) {
      return reloco::unexpected(error::busy);
    }
    if (!room_for_one()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    connect_to_ = peer;
    connect_how_ = how;
    scanning_.wanted = false;
    connecting_.start();
    return {};
  }
  void cancel_connect() noexcept { connecting_.wanted = false; }

  // ---- connections ----

  [[nodiscard]] result<void> disconnect(link_id id) noexcept {
    return with(id, [](connection &l) noexcept {
      l.drop = true;
      return result<void>();
    });
  }
  /** @brief Asks for other times to meet. A central decides; a peripheral asks it to. */
  [[nodiscard]] result<void> set_parameters(link_id id, const connection_parameters &how) noexcept {
    if (!how.is_valid()) {
      return reloco::unexpected(error::invalid_argument);
    }
    return with(id, [&how](connection &l) noexcept -> result<void> {
      if (l.info.central) {
        l.update = how;
        return {};
      }
      if (l.signal.size != 0) {
        return reloco::unexpected(error::try_again);
      }
      const auto out = l.signal.content();
      out[0] = std::byte{0x12};
      out[1] = std::byte{1};
      detail::put16(out, 2, 8);
      detail::put16(out, 4, how.least_interval);
      detail::put16(out, 6, how.most_interval);
      detail::put16(out, 8, how.latency);
      detail::put16(out, 10, how.timeout);
      l.signal.set(signal_channel, 12);
      return {};
    });
  }
  /** @brief Wants the connection to be encrypted, with the key that is remembered, or by pairing. Then `secured`, or
   * `not_secured`. A peripheral can only ask for it, and nothing may come of that. */
  [[nodiscard]] result<void> secure(link_id id) noexcept {
    static_assert(Security::on, "host: this one has no security (see ble_security.hpp)");
    return with(id, [](connection &l) noexcept {
      l.secure.wanted = true;
      return result<void>();
    });
  }
  /** @brief After `compare_number`: whether both devices show the same. `invalid_state` if nobody asks any more. */
  [[nodiscard]] result<void> same_number(link_id id, bool same) noexcept {
    static_assert(Security::on, "host: this one has no security (see ble_security.hpp)");
    return with(id, [same](connection &l) noexcept { return l.secure.pair.same_number(same); });
  }
  /** @brief After `enter_number`: what the other device shows, or nothing if the user gave up. */
  [[nodiscard]] result<void> enter_number(link_id id, optional<std::uint32_t> number) noexcept {
    static_assert(Security::on, "host: this one has no security (see ble_security.hpp)");
    if (number && *number > 999'999U) {
      return reloco::unexpected(error::invalid_argument);
    }
    return with(id, [number](connection &l) noexcept -> result<void> {
      if (!l.secure.pair.waits_for_number()) {
        return reloco::unexpected(error::invalid_state);
      }
      l.secure.typed = number;
      return {};
    });
  }
  /** @brief What the connection is worth now. */
  [[nodiscard]] protection protection_of(link_id id) const noexcept {
    for (const connection &l : links_) {
      if (l.used && l.peer.link == id) {
        return l.peer.has;
      }
    }
    return protection::none;
  }
  /** @brief How long a message with the other side can be; a notification has room for 3 bytes less. */
  [[nodiscard]] optional<std::uint16_t> mtu(link_id id) const noexcept {
    for (const connection &l : links_) {
      if (l.used && l.peer.link == id) {
        return l.peer.mtu;
      }
    }
    return nullopt;
  }

  // ---- the values of this device ----

  /** @brief Tells the other side the new value of a characteristic: false if it did not ask for that. `try_again` if
   * too much is on its way: `writable` says when there is room. `message_too_large` if the connection's messages are
   * too short. */
  [[nodiscard]] result<bool> notify(link_id link, std::uint16_t id, span<const std::byte> value) noexcept {
    return tell(link, id, value, false);
  }
  /** @brief The same, and `confirmed` when the other side has it; `busy` until then for the next one. */
  [[nodiscard]] result<bool> indicate(link_id link, std::uint16_t id, span<const std::byte> value) noexcept {
    return tell(link, id, value, true);
  }

  // ---- the values of the other one ----

  /** @brief All services, or those of one type: `found_service` for each. These functions fail with `busy` until `done`
   * was called for the last one. */
  [[nodiscard]] result<void> find_services(link_id link) noexcept {
    return ask(link, [](gatt_client &c, span<std::byte> out) noexcept { return c.find_services(out); });
  }
  [[nodiscard]] result<void> find_services(link_id link, const uuid &type) noexcept {
    return ask(link, [&type](gatt_client &c, span<std::byte> out) noexcept { return c.find_services(type, out); });
  }
  /** @brief The characteristics in a service, by its first and last handle. */
  [[nodiscard]] result<void> find_characteristics(link_id link, std::uint16_t first, std::uint16_t last) noexcept {
    return ask(link, [first, last](gatt_client &c, span<std::byte> out) noexcept {
      return c.find_characteristics(first, last, out);
    });
  }
  /** @brief What belongs to a characteristic: what is behind its handle, up to the next one or the end of the service.
   * One of type 0x2902 is for `subscribe`. */
  [[nodiscard]] result<void> find_descriptors(link_id link, std::uint16_t first, std::uint16_t last) noexcept {
    return ask(link, [first, last](gatt_client &c, span<std::byte> out) noexcept {
      return c.find_descriptors(first, last, out);
    });
  }
  /** @brief A value of any length: `value` for each part. */
  [[nodiscard]] result<void> read(link_id link, std::uint16_t handle) noexcept {
    return ask(link, [handle](gatt_client &c, span<std::byte> out) noexcept { return c.read(handle, out); });
  }
  [[nodiscard]] result<void> write(link_id link, std::uint16_t handle, span<const std::byte> value) noexcept {
    return ask(link,
               [handle, &value](gatt_client &c, span<std::byte> out) noexcept { return c.write(handle, value, out); });
  }
  /** @brief Asks to be told of changes, by the handle of a descriptor of type 0x2902: 1 with notifications, 2 with
   * indications, 0 no more. They come to `notified`. */
  [[nodiscard]] result<void> subscribe(link_id link, std::uint16_t handle, unsigned how) noexcept {
    const array<std::byte, 2> value{{static_cast<std::byte>(how & 3U), std::byte{0}}};
    return write(link, handle, value);
  }
  /** @brief Writes without an answer, also while another question is open. `try_again` as for `notify`. */
  [[nodiscard]] result<void> write_without_response(link_id link, std::uint16_t handle,
                                                    span<const std::byte> value) noexcept {
    return with(link, [handle, &value](connection &l) noexcept -> result<void> {
      if (l.queue_size == Queue) {
        l.was_full = true;
        return reloco::unexpected(error::try_again);
      }
      message<Mtu> &m = l.queue[(l.queue_first + l.queue_size) % Queue];
      RELOCO_ASSIGN_OR_RETURN(const std::size_t n, l.client.write_without_response(handle, value, m.content()));
      m.set(att_channel, n);
      ++l.queue_size;
      return {};
    });
  }

private:
  static constexpr duration patience = duration::from_secs(30);

  enum class setup : std::uint8_t { reset, le_buffer, buffer, address, mask, le_mask, random_address, done };
  /** @brief Something that the controller does until it is told to stop. */
  struct activity {
    bool wanted{false};
    bool on{false};
    bool changed{false};    // it is wanted in another way than the controller was told
    bool turning_on{false}; // what the last command to begin or to end it was
    std::uint8_t step{0};   // of the commands before it can begin
    void start() noexcept { wanted = changed = true; }
    /** @brief Whether it has to end, at least for now. */
    [[nodiscard]] bool has_to_end() const noexcept { return on && (!wanted || changed); }
    /** @brief Whether it has to begin; then `step` is the command for that. */
    [[nodiscard]] bool has_to_begin() noexcept {
      if (wanted && !on && changed) {
        changed = false;
        step = 0;
      }
      return wanted && !on;
    }
    /** @brief A command before the beginning was done. */
    void stepped(bool good) noexcept {
      if (good) {
        ++step; // if something has changed since, it begins at the first one anyway
      } else {
        over();
      }
    }
    /** @brief The command to begin or to end was done: false if it could not begin. */
    [[nodiscard]] bool turned(bool good) noexcept {
      on = turning_on && good;
      step = 0;
      wanted = wanted && (on || !turning_on);
      return good || !turning_on;
    }
    void over() noexcept { *this = activity{}; }
    void again() noexcept {
      const bool still = wanted;
      over();
      wanted = still;
    }
  };

  static void sooner(optional<instant> &at, const instant &t) noexcept { at = at && *at < t ? *at : t; }

  // ---- commands ----

  /** @brief What is to be done next, as a command in `packet_`: its size, or 0. */
  [[nodiscard]] std::size_t next_command() noexcept {
    switch (setup_) {
    case setup::reset:
      (void)packet_.command(reset_command, 0);
      return 3;
    case setup::le_buffer:
      (void)packet_.command(le_read_buffer_command, 0);
      return 3;
    case setup::buffer:
      (void)packet_.command(read_buffer_command, 0);
      return 3;
    case setup::address:
      (void)packet_.command(read_address_command, 0);
      return 3;
    case setup::mask: {
      const auto out = packet_.command(event_mask_command, 8);   // disconnections, errors, and all for LE
      out[0] = Security::on ? std::byte{0x90} : std::byte{0x10}; // and encryption
      out[1] = std::byte{0x80};
      out[5] = Security::on ? std::byte{0x80} : std::byte{0};
      out[7] = std::byte{0x20};
      return 11;
    }
    case setup::le_mask: // connections, advertisements, other times to meet, and that a key is needed
      packet_.command(le_event_mask_command, 8)[0] = Security::on ? std::byte{0x17} : std::byte{0x07};
      return 11;
    case setup::random_address:
      options_.random_address.value_or(ble::address{}).put(packet_.command(le_random_address_command, 6), 0);
      return 9;
    case setup::done:
      break;
    }
    if (stray_) {
      return packet_.disconnect(*std::exchange(stray_, nullopt), 0x13);
    }
    for (connection &l : links_) {
      if (!l.used || l.dropped) {
        continue;
      }
      if (l.drop) {
        l.dropped = true;
        return packet_.disconnect(l.peer.link, l.reason);
      }
      if constexpr (Security::on) {
        if (const std::size_t n = key_command(l, packet_); n != 0) {
          return n;
        }
      }
      if (l.longer) {
        l.longer = false;
        const auto out = packet_.command(le_data_length_command, 6);
        detail::put16(out, 0, l.peer.link);
        detail::put16(out, 2, options_.data_length);
        detail::put16(out, 4, static_cast<std::uint16_t>((options_.data_length + 14U) * 8U)); // how long that takes
        return 9;
      }
      if (l.update) {
        const connection_parameters how = *std::exchange(l.update, nullopt);
        const auto out = packet_.command(le_update_command, 14);
        detail::put16(out, 0, l.peer.link);
        put_parameters(out, 2, how);
        return 17;
      }
    }
    if (scanning_.has_to_end()) {
      scanning_.turning_on = false;
      (void)packet_.command(le_scan_command, 2);
      return 5;
    }
    if (advertising_.has_to_end()) {
      advertising_.turning_on = false;
      (void)packet_.command(le_advertise_command, 1);
      return 4;
    }
    if (connecting_.on && !connecting_.wanted && !cancelled_) {
      cancelled_ = true;
      (void)packet_.command(le_cancel_connect_command, 0);
      return 3;
    }
    if (connecting_.has_to_begin()) {
      cancelled_ = false;
      return put_connect();
    }
    if (advertising_.has_to_begin()) {
      return put_advertise();
    }
    if (scanning_.has_to_begin()) {
      return put_scan();
    }
    return 0;
  }
  // ---- security ----

  /** @brief What has to be done for an encrypted connection, before anything is sent. */
  template <typename App> static void secure_turn(connection &l, App &app, instant now) noexcept {
    using step = typename decltype(l.secure)::step;
    auto &s = l.secure;
    const link_id id = l.peer.link;
    if (const auto typed = std::exchange(s.typed, nullopt)) {
      s.pair.typed(id, *typed, app);
    }
    s.pair.tick(id, now, app);
    const bool asked = s.pair.take_asked();
    if ((s.wanted || asked) && !s.pair.is_busy() && s.next == step::nothing) {
      if (l.info.central && s.find(l.info.peer, app.bonds())) {
        s.next = step::encrypt;
      } else if (std::exchange(s.wanted, false)) {
        s.pair.start();
      } else {
        app.asked_to_secure(id);
      }
      s.wanted = false;
    }
    if (s.pair.take_encrypt()) {
      s.take_new_key();
      s.next = step::encrypt;
    }
    if (s.size == 0) {
      const std::size_t n = s.pair.next(s.bytes.as_span().subspan(head));
      detail::put16(s.bytes, 0, static_cast<std::uint16_t>(n));
      detail::put16(s.bytes, 2, security_channel);
      s.size = n == 0 ? 0 : head + n;
    }
  }
  /** @brief What the controller has to know of keys, as a command in @p packet: its size, or 0. */
  [[nodiscard]] static std::size_t key_command(connection &l, packet_room &packet) noexcept {
    using step = typename decltype(l.secure)::step;
    const step what = std::exchange(l.secure.next, step::nothing);
    switch (what) {
    case step::nothing:
      return 0;
    case step::refuse_key:
      detail::put16(packet.command(le_refuse_key_command, 2), 0, l.peer.link);
      return 5;
    case step::encrypt:
    case step::give_key:
      break;
    }
    const bool begins = what == step::encrypt; // then there are 10 bytes more, which are for the old keys
    const auto out = packet.command(begins ? le_encrypt_command : le_give_key_command, begins ? 28 : 18);
    detail::put16(out, 0, l.peer.link);
    out.last(16).copy_from(l.secure.key);
    secure_wipe(l.secure.key);
    return begins ? 31 : 21;
  }
  /** @brief The controller of a peripheral asks for the key. */
  template <typename App> void key_wanted(span<const std::byte> in, App &app) noexcept {
    for (connection &l : links_) {
      if (!l.used || l.info.central || l.peer.link != (detail::get16(in, 0) & 0x0FFFU)) {
        continue;
      }
      using step = typename decltype(l.secure)::step;
      const auto older = in.subspan(2, 10); // what the older keys are known by
      const bool good = std::all_of(older.begin(), older.end(), [](std::byte b) noexcept { return b == std::byte{0}; });
      if (good && l.secure.pair.has_key()) {
        l.secure.take_new_key();
        l.secure.next = step::give_key;
      } else {
        l.secure.next = good && l.secure.find(l.info.peer, app.bonds()) ? step::give_key : step::refuse_key;
      }
      return;
    }
  }
  /** @brief The connection is encrypted, or was to be. */
  template <typename App> void encryption(link_id id, std::uint8_t status, bool on, App &app) noexcept {
    for (connection &l : links_) {
      if (!l.used || !l.told || l.peer.link != id) {
        continue;
      }
      auto &s = l.secure;
      const bool pairs = s.key_is_new && s.pair.has_key();
      if (status != 0 || !on) {
        const auto why = status == 0x06 ? security_error::key_missing : security_error::unspecified;
        if (!on && status == 0) {
          l.peer.has = protection::none;
          l.drop = true; // what comes now is not protected, and nobody may end that
        }
        pairs ? s.pair.not_encrypted(id, why, app) : app.not_secured(id, why);
        return;
      }
      l.peer.has = s.key_is_authenticated ? protection::authenticated : protection::encrypted;
      app.secured(id, l.peer.has);
      if (pairs) {
        s.pair.encrypted(id, app);
      }
      return;
    }
  }

  static void put_parameters(span<std::byte> out, std::size_t at, const connection_parameters &how) noexcept {
    detail::put16(out, at, how.least_interval);
    detail::put16(out, at + 2U, how.most_interval);
    detail::put16(out, at + 4U, how.latency);
    detail::put16(out, at + 6U, how.timeout);
  }
  [[nodiscard]] std::byte own_type() const noexcept { return bit(options_.random_address.has_value()); }
  [[nodiscard]] static constexpr std::byte bit(bool set) noexcept { return set ? std::byte{1} : std::byte{0}; }
  [[nodiscard]] std::size_t put_connect() noexcept {
    const std::byte mine = own_type();
    const auto out = packet_.command(le_connect_command, 25);
    detail::put16(out, 0, 96); // it listens all the time
    detail::put16(out, 2, 96);
    out[5] = bit(connect_to_.random);
    connect_to_.put(out, 6);
    out[12] = mine;
    put_parameters(out, 13, connect_how_);
    return 28;
  }
  [[nodiscard]] std::size_t put_advertise() noexcept {
    const std::byte mine = own_type();
    if (advertising_.step == 0) {
      const auto out = packet_.command(le_advertise_parameters_command, 15);
      detail::put16(out, 0, advertise_how_.least_interval);
      detail::put16(out, 2, advertise_how_.most_interval);
      out[4] = advertise_how_.connectable ? std::byte{0} : when_asked_.bytes().empty() ? std::byte{3} : std::byte{2};
      out[5] = mine;
      out[13] = std::byte{7}; // on all three channels
      return 18;
    }
    if (advertising_.step == 3) {
      advertising_.turning_on = true;
      packet_.command(le_advertise_command, 1)[0] = std::byte{1};
      return 4;
    }
    const auto bytes = advertising_.step == 1 ? ad_.bytes() : when_asked_.bytes();
    const auto out = packet_.command(advertising_.step == 1 ? le_advertise_data_command : le_scan_response_command, 32);
    out[0] = static_cast<std::byte>(bytes.size());
    out.subspan(1, bytes.size()).copy_from(bytes);
    return 35;
  }
  [[nodiscard]] std::size_t put_scan() noexcept {
    const std::byte mine = own_type();
    if (scanning_.step == 0) {
      const auto out = packet_.command(le_scan_parameters_command, 7);
      out[0] = bit(scan_how_.active);
      detail::put16(out, 1, scan_how_.interval);
      detail::put16(out, 3, scan_how_.window);
      out[5] = mine;
      return 10;
    }
    scanning_.turning_on = true;
    const auto out = packet_.command(le_scan_command, 2);
    out[0] = std::byte{1};
    out[1] = bit(!scan_how_.repeat);
    return 5;
  }

  // ---- events ----

  template <typename App> void event(unsigned code, span<const std::byte> in, App &app) noexcept {
    switch (code) {
    case 0x05: // a connection is over
      if (in.size() >= 4U && in[0] == std::byte{0}) {
        over(detail::get16(in, 1), std::to_integer<std::uint8_t>(in[3]), app);
      }
      return;
    case 0x08: // encryption has begun
      if constexpr (Security::on) {
        if (in.size() >= 4U) {
          encryption(detail::get16(in, 1) & 0x0FFFU, std::to_integer<std::uint8_t>(in[0]), in[3] != std::byte{0}, app);
        }
      }
      return;
    case 0x30: // and again, with another key
      if constexpr (Security::on) {
        if (in.size() >= 3U) {
          encryption(detail::get16(in, 1) & 0x0FFFU, std::to_integer<std::uint8_t>(in[0]), true, app);
        }
      }
      return;
    case 0x0E: // a command was done
      if (in.size() >= 3U) {
        commands_ = std::to_integer<std::uint8_t>(in[0]);
        answered(detail::get16(in, 1), in.subspan(3), app);
      }
      return;
    case 0x0F: // it is being done, or not
      if (in.size() >= 4U) {
        commands_ = std::to_integer<std::uint8_t>(in[1]);
        answered(detail::get16(in, 2), in.first(1), app);
      }
      return;
    case 0x10: // the controller has lost itself
      restart(app);
      return;
    case 0x13: // packets were sent
      for (std::size_t at = 1; in.size() >= 5U && at + 4U <= in.size(); at += 4U) {
        for (connection &l : links_) {
          if (l.used && l.peer.link == (detail::get16(in, at) & 0x0FFFU)) {
            const std::uint16_t n = std::min(l.in_flight, detail::get16(in, at + 2U));
            l.in_flight = static_cast<std::uint16_t>(l.in_flight - n);
            free_ = static_cast<std::uint16_t>(free_ + n);
          }
        }
      }
      return;
    case 0x3E:
      if (in.size() >= 2U) {
        le_event(std::to_integer<unsigned>(in[0]), in.subspan(1), app);
      }
      return;
    default:
      return;
    }
  }
  template <typename App> void le_event(unsigned code, span<const std::byte> in, App &app) noexcept {
    if (setup_ != setup::done) {
      return; // from before the controller was reset
    }
    if (code == 1U && in.size() >= 18U) {
      connection_made(in, app);
    } else if (code == 5U && in.size() >= 12U) {
      if constexpr (Security::on) {
        key_wanted(in, app);
      }
    } else if (code == 2U) {
      // Several reports in one event are rare, and come one after the other.
      for (auto rest = in.subspan(1); rest.size() >= 10U;) {
        const auto size = std::to_integer<std::size_t>(rest[8]);
        if (rest.size() < size + 10U) {
          return;
        }
        const auto type = std::to_integer<unsigned>(rest[0]);
        report r;
        r.from = address::from(rest.subspan(2, 6), (std::to_integer<unsigned>(rest[1]) & 1U) != 0);
        r.connectable = type == 0U || type == 1U;
        r.scan_response = type == 4U;
        r.data = rest.subspan(9, size);
        r.rssi = static_cast<std::int8_t>(std::to_integer<std::uint8_t>(rest[9U + size]));
        if (scanning_.wanted) {
          app.advertised(r);
        }
        rest = rest.subspan(size + 10U);
      }
    }
  }
  /** @brief A command has an answer; `in` begins with the status. */
  template <typename App> void answered(std::uint16_t opcode, span<const std::byte> in, App &app) noexcept {
    if (waiting_ != opcode) {
      return; // or none: the controller says that it takes commands
    }
    waiting_ = nullopt;
    const std::uint8_t status = in.empty() ? std::uint8_t{0xFF} : std::to_integer<std::uint8_t>(in[0]);
    bool good = status == 0;
    if (setup_ != setup::done) {
      if (good && set_up(opcode, in)) {
        if (setup_ == setup::done) {
          app.ready();
        }
      } else {
        setup_ = setup::reset; // it is tried again when `poll` is called next
        app.failed(opcode, status);
      }
      return;
    }
    switch (opcode) {
    case le_advertise_parameters_command:
    case le_advertise_data_command:
    case le_scan_response_command:
      advertising_.stepped(good);
      break;
    case le_advertise_command:
      good = advertising_.turned(good);
      break;
    case le_scan_parameters_command:
      scanning_.stepped(good);
      break;
    case le_scan_command:
      good = scanning_.turned(good);
      break;
    case le_connect_command:
      connecting_.on = good;
      if (!good) {
        connecting_.over();
      }
      break;
    case le_data_length_command:
    case le_cancel_connect_command:
      return; // an old controller cannot, or it was connected already
    default:
      break;
    }
    if (!good) {
      app.failed(opcode, status);
    }
  }
  /** @brief The next step of the beginning; false if an answer is too short. */
  [[nodiscard]] bool set_up(std::uint16_t opcode, span<const std::byte> in) noexcept {
    switch (opcode) {
    case reset_command:
      setup_ = setup::le_buffer;
      return true;
    case le_read_buffer_command:
      if (in.size() < 4U) {
        return false;
      }
      part_ = detail::get16(in, 1);
      free_ = std::to_integer<std::uint16_t>(in[3]);
      setup_ = part_ == 0 || free_ == 0 ? setup::buffer : setup::address;
      return true;
    case read_buffer_command: // those of classic Bluetooth are for both
      if (in.size() < 8U) {
        return false;
      }
      part_ = detail::get16(in, 1);
      free_ = detail::get16(in, 4);
      setup_ = setup::address;
      return part_ >= 27U && free_ != 0;
    case read_address_command:
      if (in.size() < 7U) {
        return false;
      }
      public_address_ = address::from(in.subspan(1, 6), false);
      setup_ = setup::mask;
      return true;
    case event_mask_command:
      setup_ = setup::le_mask;
      return true;
    case le_event_mask_command:
      setup_ = options_.random_address ? setup::random_address : setup::done;
      return true;
    default:
      setup_ = setup::done;
      return true;
    }
  }
  [[nodiscard]] bool room_for_one() const noexcept {
    return std::any_of(links_.begin(), links_.end(), [](const connection &l) noexcept { return !l.used; });
  }
  template <typename App> void connection_made(span<const std::byte> in, App &app) noexcept {
    const auto status = std::to_integer<std::uint8_t>(in[0]);
    const link_id id = detail::get16(in, 1) & 0x0FFFU;
    const bool central = in[3] == std::byte{0};
    if (status != 0) {
      const bool wanted = connecting_.wanted;
      if (connecting_.on) {
        connecting_.over();
        if (wanted) {
          app.failed(le_connect_command, status);
        }
      } else {
        advertising_.over(); // nobody came
      }
      return;
    }
    (central ? connecting_ : advertising_).over();
    over(id, 0x1F, app); // if there was one of that number, it must have ended
    [[maybe_unused]] const address me = own_address().value_or(address{});
    for (std::size_t i = 0; i < Links; ++i) {
      connection &l = links_[i];
      if (l.used) {
        continue;
      }
      inbound_[i].all = 0;
      inbound_[i].skip = 0;
      l = connection{};
      l.used = true;
      l.peer.link = id;
      l.info.peer = address::from(in.subspan(5, 6), (std::to_integer<unsigned>(in[4]) & 1U) != 0);
      l.info.central = central;
      l.longer = options_.data_length > 27U;
      if constexpr (Security::on) {
        l.secure.pair.begin(central, me, l.info.peer, options_.pairing);
      }
      if (central && Mtu > detail::least_mtu) { // first how long messages may be
        const auto n = l.client.exchange_mtu(Mtu, l.question.content());
        l.question.set(att_channel, n.value_or(0U));
      } else {
        l.told = true;
        app.connected(id, l.info);
      }
      return;
    }
    stray_ = id; // there is no room for it
  }
  template <typename App> void over(link_id id, std::uint8_t reason, App &app) noexcept {
    for (connection &l : links_) {
      if (!l.used || l.peer.link != id) {
        continue;
      }
      free_ = static_cast<std::uint16_t>(free_ + l.in_flight); // the controller has thrown them away
      server_.forget(id);
      const bool told = l.told;
      l.used = false;
      if (told) {
        app.disconnected(id, reason);
      } else {
        app.failed(le_connect_command, reason);
      }
      return;
    }
  }

  // ---- data ----

  template <typename App> void data(span<const std::byte> in, App &app) noexcept {
    const std::uint16_t first = detail::get16(in, 0);
    const auto part = in.subspan(4);
    for (std::size_t i = 0; i < Links; ++i) {
      if (links_[i].used && links_[i].peer.link == (first & 0x0FFFU) && part.size() == detail::get16(in, 2) &&
          inbound_[i].take(part, (first >> 12U & 3U) != 1U)) {
        message_in(server_, links_[i], inbound_[i].channel(), inbound_[i].content(), app);
      }
    }
  }
  template <typename App>
  static void message_in(gatt_server &server, connection &l, std::uint16_t channel, span<const std::byte> in,
                         App &app) noexcept {
    if (channel == signal_channel) {
      signal_in(l, in);
    } else if (channel == security_channel) {
      if constexpr (Security::on) {
        l.secure.pair.received(l.peer.link, in, app);
        return;
      }
      const auto what = std::to_integer<unsigned>(in[0]);
      if ((what == 0x01U || what == 0x0BU) && l.signal.size == 0) { // pairing: not here
        l.signal.content()[0] = std::byte{0x05};
        l.signal.content()[1] = std::byte{0x05};
        l.signal.set(security_channel, 2);
      }
    } else if (channel == att_channel && in.size() <= l.peer.mtu) {
      att_in(server, l, in, app);
    }
  }
  template <typename App>
  static void att_in(gatt_server &server, connection &l, span<const std::byte> in, App &app) noexcept {
    const auto opcode = std::to_integer<std::uint8_t>(in[0]);
    if (opcode == static_cast<std::uint8_t>(detail::att::confirmation)) {
      if (l.indicated) {
        const std::uint16_t id = *l.indicated;
        l.indicated = nullopt;
        l.indicated_at = nullopt;
        app.confirmed(l.peer.link, id);
      }
      return;
    }
    if (!l.told && detail::is_for_server(opcode) && opcode != static_cast<std::uint8_t>(detail::att::mtu_request)) {
      if (opcode < 0x40U && in.size() <= l.early.size()) { // it asks one thing at a time, and no longer ones yet
        l.early.as_span().first(in.size()).copy_from(in);
        l.early_size = in.size();
      }
      return;
    }
    if (detail::is_for_server(opcode)) {
      if (l.reply.size != 0) {
        return; // it must not ask before it has the last answer
      }
      const std::uint16_t before = l.peer.mtu;
      const std::size_t n = server.answer(l.peer, in, l.reply.content(), app);
      l.reply.set(att_channel, n);
      if (l.peer.mtu != before) {
        l.client.agreed(l.peer.mtu);
      }
      return;
    }
    if (opcode == static_cast<std::uint8_t>(detail::att::indication)) {
      array<std::byte, detail::least_mtu> yes{};
      application nobody;
      l.confirm = (l.told ? l.client.received(l.peer.link, in, yes, app)
                          : l.client.received(l.peer.link, in, yes, nobody)) != 0;
      return;
    }
    if (opcode == static_cast<std::uint8_t>(detail::att::notification)) {
      array<std::byte, detail::least_mtu> none{};
      if (l.told) {
        (void)l.client.received(l.peer.link, in, none, app);
      }
      return;
    }
    if (!l.asked_at) {
      return; // an answer to what was not sent yet
    }
    if (!l.told) { // how long messages may be, which the application did not ask for
      application nobody;
      (void)l.client.received(l.peer.link, in, l.question.content(), nobody);
      l.asked_at = nullopt;
      l.peer.mtu = l.client.mtu();
      l.told = true;
      app.connected(l.peer.link, l.info);
      if (l.early_size != 0 && l.reply.size == 0) {
        const std::size_t n =
            server.answer(l.peer, span<const std::byte>(l.early).first(l.early_size), l.reply.content(), app);
        l.reply.set(att_channel, n);
      }
      return;
    }
    l.asked_at = nullopt;
    const std::size_t n = l.client.received(l.peer.link, in, l.question.content(), app);
    l.question.set(att_channel, n);
  }
  static void signal_in(connection &l, span<const std::byte> in) noexcept {
    if (in.size() < 4U || in.size() - 4U < detail::get16(in, 2) || l.signal.size != 0) {
      return;
    }
    const auto code = std::to_integer<unsigned>(in[0]);
    const auto out = l.signal.content();
    out[1] = in[1];
    if (code == 0x12U && l.info.central && in.size() >= 12U) { // other times to meet
      const connection_parameters how{detail::get16(in, 4), detail::get16(in, 6), detail::get16(in, 8),
                                      detail::get16(in, 10)};
      if (how.is_valid()) {
        l.update = how;
      }
      out[0] = std::byte{0x13};
      detail::put16(out, 2, 2);
      detail::put16(out, 4, how.is_valid() ? 0 : 1);
      l.signal.set(signal_channel, 6);
    } else if (code == 0x14U) { // a channel: there are none
      out.first(14).fill(std::byte{0});
      out[0] = std::byte{0x15};
      out[1] = in[1];
      detail::put16(out, 2, 10);
      detail::put16(out, 12, 2);
      l.signal.set(signal_channel, 14);
    } else if (code % 2U == 0 && code != 0x16U) { // any other question: not understood
      out[0] = std::byte{0x01};
      detail::put16(out, 2, 2);
      detail::put16(out, 4, 0);
      l.signal.set(signal_channel, 6);
    }
  }
  [[nodiscard]] static bool has_security_message([[maybe_unused]] const connection &l) noexcept {
    if constexpr (Security::on) {
      return l.secure.size != 0;
    } else {
      return false;
    }
  }
  /** @brief The next packet of a connection, in `packet_`: its size, or 0. */
  template <typename App> [[nodiscard]] std::size_t next_part(std::size_t which, App &app, instant now) noexcept {
    connection &l = links_[which];
    if (!l.used || l.dropped) {
      return 0;
    }
    if (l.sending == source::nothing) {
      l.sending = l.signal.size != 0        ? source::signal
                  : has_security_message(l) ? source::security
                  : l.confirm               ? source::confirm
                  : l.reply.size != 0       ? source::reply
                  : l.question.size != 0    ? source::question
                  : l.queue_size != 0       ? source::queue
                                            : source::nothing;
      l.sent = 0;
    }
    array<std::byte, head + 1> yes{{std::byte{1}, std::byte{0}, std::byte{4}, std::byte{0}, std::byte{0x1E}}};
    span<const std::byte> all;
    switch (l.sending) {
    case source::nothing:
      return 0;
    case source::signal:
      all = span<const std::byte>(l.signal.bytes).first(l.signal.size);
      break;
    case source::security:
      if constexpr (Security::on) {
        all = span<const std::byte>(l.secure.bytes).first(l.secure.size);
      }
      break;
    case source::confirm:
      all = yes;
      break;
    case source::reply:
      all = span<const std::byte>(l.reply.bytes).first(l.reply.size);
      break;
    case source::question:
      all = span<const std::byte>(l.question.bytes).first(l.question.size);
      break;
    case source::queue:
      all = span<const std::byte>(l.queue[l.queue_first].bytes).first(l.queue[l.queue_first].size);
      break;
    }
    const std::size_t n = std::min<std::size_t>(all.size() - l.sent, part_);
    detail::put16(packet_.bytes, 0, static_cast<std::uint16_t>(l.peer.link | (l.sent == 0 ? 0U : 0x1000U)));
    detail::put16(packet_.bytes, 2, static_cast<std::uint16_t>(n));
    packet_.bytes.as_span().subspan(4, n).copy_from(all.subspan(l.sent, n));
    l.sent += n;
    ++l.in_flight;
    if (l.sent == all.size()) {
      sent(l, app, now);
    }
    return 4U + n;
  }
  /** @brief All of a message was given to the controller. */
  template <typename App> static void sent(connection &l, App &app, instant now) noexcept {
    switch (std::exchange(l.sending, source::nothing)) {
    case source::nothing:
      break;
    case source::signal:
      l.signal.size = 0;
      break;
    case source::security:
      if constexpr (Security::on) {
        l.secure.size = 0;
      }
      break;
    case source::confirm:
      l.confirm = false;
      break;
    case source::reply:
      l.reply.size = 0;
      break;
    case source::question:
      l.question.size = 0;
      l.asked_at = now;
      break;
    case source::queue:
      if (l.queue[l.queue_first].bytes[head] == static_cast<std::byte>(detail::att::indication)) {
        l.indicated_at = now;
      }
      l.queue_first = (l.queue_first + 1U) % Queue;
      --l.queue_size;
      if (std::exchange(l.was_full, false)) {
        app.writable(l.peer.link);
      }
      break;
    }
  }

  // ---- what the program asks for ----

  template <typename F> [[nodiscard]] result<void> with(link_id id, F f) noexcept {
    for (connection &l : links_) {
      if (l.used && !l.drop && l.peer.link == id) {
        return f(l);
      }
    }
    return reloco::unexpected(error::not_connected);
  }
  template <typename F> [[nodiscard]] result<void> ask(link_id id, F f) noexcept {
    return with(id, [&f](connection &l) noexcept -> result<void> {
      if (l.question.size != 0 || l.asked_at || !l.told) {
        return reloco::unexpected(error::busy);
      }
      RELOCO_ASSIGN_OR_RETURN(const std::size_t n, f(l.client, l.question.content()));
      l.question.set(att_channel, n);
      return {};
    });
  }
  [[nodiscard]] result<bool> tell(link_id id, std::uint16_t what, span<const std::byte> value,
                                  bool indication) noexcept {
    const auto place = server_.table().find_id(what);
    if (!place || !place->order) {
      return reloco::unexpected(error::not_found);
    }
    const std::uint16_t order = *place->order;
    const std::uint16_t handle = place->value.handle;
    bool wanted = false;
    RELOCO_RETURN_IF_ERROR(with(id, [&](connection &l) noexcept -> result<void> {
      wanted = order < Subscriptions && (l.peer.wants[order] & (indication ? 2U : 1U)) != 0;
      if (!wanted) {
        return {};
      }
      if (indication && l.indicated) {
        return reloco::unexpected(error::busy);
      }
      if (l.queue_size == Queue) {
        l.was_full = true;
        return reloco::unexpected(error::try_again);
      }
      message<Mtu> &m = l.queue[(l.queue_first + l.queue_size) % Queue];
      const std::size_t n = gatt_server::tell(l.peer, handle, value, indication, m.content());
      if (n == 0) {
        return reloco::unexpected(error::message_too_large);
      }
      m.set(att_channel, n);
      ++l.queue_size;
      if (indication) {
        l.indicated = what;
      }
      return {};
    }));
    return wanted;
  }

  options options_;
  gatt_server server_;
  optional<address> public_address_{};
  setup setup_{setup::reset};
  optional<std::uint16_t> waiting_{}; // the command that has no answer yet
  instant waiting_until_{};
  std::uint8_t commands_{1};  // so many the controller takes
  std::uint16_t part_{27};    // the longest packet that it takes
  std::uint16_t free_{0};     // and how many
  optional<link_id> stray_{}; // a connection that there is no room for
  bool cancelled_{false};     // the controller was told not to connect any more

  activity advertising_{};
  activity scanning_{};
  activity connecting_{};
  advertisement ad_{};
  advertisement when_asked_{};
  advertise_parameters advertise_how_{};
  scan_parameters scan_how_{};
  address connect_to_{};
  connection_parameters connect_how_{};

  array<connection, Links> links_{};
  array<inbound, Links> inbound_{};
  std::size_t turn_{0};
  packet_room packet_{};
};

} // namespace reloco::ble
