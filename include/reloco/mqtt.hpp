// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file mqtt.hpp
 * @brief The client's side of MQTT 3.1.1, in memory the caller provides. No allocation, no clock, and no reading or
 * writing of its own: `io/mqtt.hpp` does that on a reactor.
 *
 * @code
 * reloco::mqtt::session<8> s;                               // up to 8 messages that wait for the server's word
 * send(s.connect(out, options));                            // each function writes one packet and gives its size
 *
 * const auto got = s.receive(in);                           // in: what came, from the beginning of a packet
 * if (got->event.has_value()) {
 *   const mqtt::event &e = *got->event;
 *   if (e.kind == mqtt::event_kind::connected) send(s.subscribe(out, "sensors/+/temperature")->size);
 *   if (e.kind == mqtt::event_kind::message) use(e.topic, e.data);        // valid as long as `in` is
 *   send(s.answer(out, e));                                 // after every event; 0 if there is nothing to say
 * }
 * in = in.subspan(got->consumed);                           // 0: the packet is not complete yet
 * @endcode
 *
 * - `quality` says what happens to a message when the connection breaks: `at_most_once` may lose it, `at_least_once`
 * may deliver it twice, `exactly_once` neither. For the last two the program keeps the message until the event
 *   `published`, and gives it to `publish_again` on the next connection. The session does not store messages, only
 * their numbers, so keep the object from one connection to the next.
 * - The event for a message is answered after the program has dealt with it, so what it had no time for comes again
 *   (with `clean_session` off, the server keeps it).
 * - The server closes a connection that is silent for longer than `keep_alive`: send a `ping` in time.
 * - Password and data are readable on the way: use TLS.
 *
 * Errors: `bad_message` and `protocol_error` for a server that breaks the rules, after which there is nothing to do but
 * to disconnect; `capacity_exceeded` if there is no room, in the output or in the session.
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::mqtt {

/** @brief How often a message arrives; MQTT's QoS 0, 1 and 2. */
enum class quality : std::uint8_t { at_most_once, at_least_once, exactly_once };

/** @brief A message that the server publishes when the connection ends without `disconnect`. */
struct RELOCO_POINTER will_message {
  string_view topic;
  span<const std::byte> data{};
  quality qos{quality::at_most_once};
  bool retain{false};
};

struct RELOCO_POINTER connect_options {
  string_view client_id{};          ///< Unique on the server. Empty: it makes one up, for a clean session only.
  string_view user{};               ///< Not sent if empty.
  span<const std::byte> password{}; ///< Only with a user.
  optional<will_message> will{};    ///< See there.
  std::uint16_t keep_alive{60};     ///< In seconds: the longest silence. 0: any.
  bool clean_session{true};         ///< Off: the server keeps subscriptions and messages while this is not connected.
};

struct publish_options {
  quality qos{quality::at_most_once};
  bool retain{false}; ///< The server keeps it for whoever subscribes later. Without data, it forgets the one it has.
};

enum class event_kind : std::uint8_t {
  connected,    ///< The server has let us in: from here on one can publish and subscribe.
  message,      ///< A message for us.
  repeated,     ///< One that we have had already (`exactly_once`): nothing to do but to answer.
  published,    ///< The server has the message `id`: it need not be kept any longer.
  received,     ///< The first half of that for `exactly_once`: nothing to do but to answer.
  released,     ///< The server knows that we have the message `id`: nothing to do but to answer.
  subscribed,   ///< The answer to `subscribe`; see `refused`.
  unsubscribed, ///< The answer to `unsubscribe`.
  pong,         ///< The answer to `ping`.
};

struct RELOCO_POINTER event {
  event_kind kind{event_kind::pong};
  quality qos{quality::at_most_once}; ///< Of a message; for `subscribed`, the best that will come.
  bool retained{false};               ///< The message is an old one that the server had kept.
  bool session_present{false};        ///< For `connected`: the server still knows this client and its subscriptions.
  bool refused{false};                ///< For `subscribed`: we may not.
  std::uint16_t id{0};                ///< Which `publish`, `subscribe` or `unsubscribe` this is about.
  string_view topic{};
  span<const std::byte> data{};
};

/** @brief What `receive` got. */
struct RELOCO_POINTER received {
  std::size_t consumed{0}; ///< 0: the packet is not complete.
  optional<mqtt::event> event{};
};
/** @brief A packet that the server will answer. */
struct sent {
  std::size_t size;
  std::uint16_t id; ///< What the answer says it is about; 0 for `at_most_once`, which gets none.
};

namespace detail {

/** @brief Writes one packet whose size is known before. */
class RELOCO_POINTER packet_writer {
public:
  explicit packet_writer(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  /** @brief The fixed header of a packet with @p size more bytes; whether all of it fits. */
  [[nodiscard]] result<void> begin(unsigned type, std::size_t size) noexcept {
    if (size > 268'435'455U) {
      return reloco::unexpected(error::message_too_large);
    }
    std::size_t head = 2;
    for (std::size_t rest = size >> 7U; rest != 0; rest >>= 7U) {
      ++head;
    }
    if (out_.size() < head || out_.size() - head < size) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    byte(type);
    do {
      const std::size_t more = size >> 7U;
      byte(static_cast<unsigned>(size & 0x7FU) | (more != 0 ? 0x80U : 0U));
      size = more;
    } while (size != 0);
    return {};
  }
  void byte(unsigned v) noexcept {
    out_[at_] = static_cast<std::byte>(v);
    ++at_;
  }
  void number(std::size_t v) noexcept {
    byte(static_cast<unsigned>(v >> 8U & 0xFFU));
    byte(static_cast<unsigned>(v & 0xFFU));
  }
  void bytes(span<const std::byte> v) noexcept {
    out_.subspan(at_, v.size()).copy_from(v);
    at_ += v.size();
  }
  void field(span<const std::byte> v) noexcept {
    number(v.size());
    bytes(v);
  }
  void field(string_view v) noexcept { field(v.as_bytes()); }
  [[nodiscard]] std::size_t size() const noexcept { return at_; }

private:
  span<std::byte> out_;
  std::size_t at_{0};
};

[[nodiscard]] inline bool is_text(string_view s) noexcept {
  return s.size() <= 65'535 && s.find('\0') == string_view::npos && s.is_valid_utf8();
}
[[nodiscard]] inline bool is_topic(string_view s) noexcept {
  return !s.empty() && is_text(s) && s.find('+') == string_view::npos && s.find('#') == string_view::npos;
}
/** @brief `+` stands for one level, and `#` at the end for all that follow. */
[[nodiscard]] inline bool is_filter(string_view s) noexcept {
  if (s.empty() || !is_text(s)) {
    return false;
  }
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '+' && s[i] != '#') {
      continue;
    }
    const bool last = i + 1U == s.size();
    if ((i != 0 && s[i - 1U] != '/') || (!last && (s[i] == '#' || s[i + 1U] != '/'))) {
      return false;
    }
  }
  return true;
}

} // namespace detail

/** @brief Whether the server gives a subscriber to @p filter the messages of @p topic: to tell which of several
 * subscriptions a message belongs to. */
[[nodiscard]] inline bool topic_matches(string_view filter, string_view topic) noexcept {
  if (topic.starts_with('$') && (filter.starts_with('+') || filter.starts_with('#'))) {
    return false; // the server's own topics have to be asked for by name
  }
  std::size_t at = 0;
  for (std::size_t i = 0; i < filter.size();) {
    if (filter[i] == '#') {
      return true;
    }
    if (filter[i] == '+') {
      while (at < topic.size() && topic[at] != '/') {
        ++at;
      }
      ++i;
    } else if (at < topic.size() && topic[at] == filter[i]) {
      ++at;
      ++i;
    } else {
      return at == topic.size() && filter.substr(i) == "/#"; // which includes the level above
    }
  }
  return at == topic.size();
}

/**
 * @brief What a client has to know of its conversation with the server: which numbers are in use, and for what. At most
 * @p InFlight packets of ours are unfinished at any time, and @p Incoming `exactly_once` messages for us.
 *
 * The other end has limits too, which MQTT 3.1.1 does not tell. A server may drop messages beyond its own: mosquitto's
 * is 20, unless it is configured. And if it has more unfinished messages for us than `Incoming`, which takes two bytes
 * for each, `receive` gives `capacity_exceeded`.
 */
template <std::size_t InFlight = 16, std::size_t Incoming = 64> class session {
  static_assert(InFlight > 0 && InFlight < 32'768 && Incoming > 0, "mqtt: the numbers have 16 bits");

public:
  /** @brief The first packet of a connection. `invalid_argument` for options that MQTT has no way to say. */
  [[nodiscard]] result<std::size_t> connect(span<std::byte> out, const connect_options &o) noexcept {
    connected_ = false;
    const bool has_user = !o.user.empty();
    if (!detail::is_text(o.client_id) || !detail::is_text(o.user) || o.password.size() > 65'535 ||
        (!o.password.empty() && !has_user) || (o.client_id.empty() && !o.clean_session)) {
      return reloco::unexpected(error::invalid_argument);
    }
    std::size_t size = 10 + 2 + o.client_id.size();
    unsigned flags = o.clean_session ? 2U : 0U;
    if (o.will.has_value()) {
      if (!detail::is_topic(o.will->topic) || o.will->data.size() > 65'535) {
        return reloco::unexpected(error::invalid_argument);
      }
      flags |= 4U | static_cast<unsigned>(o.will->qos) << 3U | (o.will->retain ? 0x20U : 0U);
      size += 4 + o.will->topic.size() + o.will->data.size();
    }
    if (has_user) {
      flags |= 0x80U | (o.password.empty() ? 0U : 0x40U);
      size += 2 + o.user.size() + (o.password.empty() ? 0 : 2 + o.password.size());
    }
    detail::packet_writer w(out);
    RELOCO_RETURN_IF_ERROR(w.begin(0x10, size));
    w.field("MQTT");
    w.byte(4); // 3.1.1
    w.byte(flags);
    w.number(o.keep_alive);
    w.field(o.client_id);
    if (o.will.has_value()) {
      w.field(o.will->topic);
      w.field(o.will->data);
    }
    if (has_user) {
      w.field(o.user);
      if (!o.password.empty()) {
        w.field(o.password);
      }
    }
    return w.size();
  }

  /** @brief A message. `invalid_argument` if @p topic is empty or has wildcards, `not_connected` before the event
   * `connected`, `capacity_exceeded` if `room()` is 0 and it is to be answered. */
  [[nodiscard]] result<sent> publish(span<std::byte> out, string_view topic, span<const std::byte> data,
                                     const publish_options &o = {}) noexcept {
    if (!detail::is_topic(topic)) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (!connected_) {
      return reloco::unexpected(error::not_connected);
    }
    if (o.qos == quality::at_most_once) {
      const auto n = write_message(out, topic, data, o, 0, false);
      return n ? result<sent>(sent{*n, 0}) : reloco::unexpected(n.error());
    }
    return with_number(o.qos == quality::at_least_once ? stage::acknowledge : stage::receive,
                       [&](std::uint16_t id) noexcept { return write_message(out, topic, data, o, id, false); });
  }

  /** @brief On a new connection, sends the message @p id again, whose event `published` had not come yet; it has to be
   * the same. `not_found` if it has come, or is not needed as the server had the message. */
  [[nodiscard]] result<std::size_t> publish_again(span<std::byte> out, std::uint16_t id, string_view topic,
                                                  span<const std::byte> data, const publish_options &o) noexcept {
    if (!detail::is_topic(topic) || o.qos == quality::at_most_once) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (!connected_) {
      return reloco::unexpected(error::not_connected);
    }
    for (const pending &p : pending_) {
      if (id != 0 && p.id == id) {
        if (p.what == stage::complete) {
          return write_short(out, 0x62, id);
        }
        if (p.what == (o.qos == quality::at_least_once ? stage::acknowledge : stage::receive)) {
          return write_message(out, topic, data, o, id, true);
        }
        return reloco::unexpected(error::invalid_argument);
      }
    }
    return reloco::unexpected(error::not_found);
  }
  /** @brief Whether the message @p id still has to be kept. */
  [[nodiscard]] bool unacknowledged(std::uint16_t id) const noexcept {
    bool found = false;
    for (const pending &p : pending_) {
      found = found || (id != 0 && p.id == id && p.what < stage::subscribe);
    }
    return found;
  }

  /** @brief Asks for the messages of all topics that @p filter fits, with at most the quality @p qos. */
  [[nodiscard]] result<sent> subscribe(span<std::byte> out, string_view filter,
                                       quality qos = quality::at_most_once) noexcept {
    return about_filter(out, filter, stage::subscribe, qos);
  }
  [[nodiscard]] result<sent> unsubscribe(span<std::byte> out, string_view filter) noexcept {
    return about_filter(out, filter, stage::unsubscribe, quality::at_most_once);
  }
  /** @brief Says that we are still there; the server answers. */
  [[nodiscard]] result<std::size_t> ping(span<std::byte> out) const noexcept { return write_empty(out, 0xC0); }
  /** @brief The last packet: the server forgets the will, and closes the connection. */
  [[nodiscard]] result<std::size_t> disconnect(span<std::byte> out) noexcept {
    const auto n = write_empty(out, 0xE0);
    connected_ = connected_ && !n;
    return n;
  }
  /** @brief The connection is gone. What was not answered stays unanswered. */
  void lost() noexcept { connected_ = false; }

  /** @brief Between the event `connected` and `disconnect`, `lost` or the next `connect`. */
  [[nodiscard]] bool connected() const noexcept { return connected_; }
  /** @brief How many more packets may be sent that the server has to answer. */
  [[nodiscard]] std::size_t room() const noexcept {
    std::size_t n = 0;
    for (const pending &p : pending_) {
      n += p.id == 0 ? 1U : 0U;
    }
    return n;
  }

  /** @brief How long the packet at the beginning of @p in is, once its head is there. */
  [[nodiscard]] static result<optional<std::size_t>> packet_size(span<const std::byte> in) noexcept {
    std::size_t size = 0;
    for (std::size_t i = 1; i < in.size(); ++i) {
      const auto b = std::to_integer<std::size_t>(in[i]);
      size |= (b & 0x7FU) << (7U * (i - 1U));
      if (b < 0x80) {
        return optional<std::size_t>(i + 1U + size);
      }
      if (i == 4) {
        return reloco::unexpected(error::bad_message);
      }
    }
    return optional<std::size_t>();
  }

  /** @brief Takes the packet at the beginning of @p in. If the server does not let us in, that is an error:
   * `permission_denied`, `try_again`, `invalid_argument` (the client id) or `protocol_not_supported`. */
  [[nodiscard]] result<received> receive(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
    const auto size = packet_size(in);
    if (!size) {
      return reloco::unexpected(size.error());
    }
    if (!size->has_value() || in.size() < **size) {
      return received();
    }
    std::size_t head = 2;
    while ((in[head - 1U] & std::byte{0x80}) != std::byte{0}) {
      ++head;
    }
    const auto type = std::to_integer<unsigned>(in[0]);
    auto e = take(type, in.subspan(head, **size - head));
    if (!e) {
      return reloco::unexpected(e.error());
    }
    received r;
    r.consumed = **size;
    r.event = *e;
    return r;
  }

  /** @brief Writes what the server has to hear about @p e, once the program is done with it; 0 if nothing. */
  [[nodiscard]] result<std::size_t> answer(span<std::byte> out, const event &e) const noexcept {
    switch (e.kind) {
    case event_kind::message:
    case event_kind::repeated:
      if (e.qos != quality::at_most_once) {
        return write_short(out, e.qos == quality::at_least_once ? 0x40 : 0x50, e.id);
      }
      break;
    case event_kind::received:
      return write_short(out, 0x62, e.id);
    case event_kind::released:
      return write_short(out, 0x70, e.id);
    default:
      break;
    }
    return std::size_t{0};
  }

private:
  /** @brief What we wait for: PUBACK; PUBREC and then PUBCOMP; SUBACK; UNSUBACK. */
  enum class stage : std::uint8_t { acknowledge, receive, complete, subscribe, unsubscribe };
  struct pending {
    std::uint16_t id{0};
    stage what{stage::acknowledge};
  };

  template <typename Write> [[nodiscard]] result<sent> with_number(stage what, const Write &write) noexcept {
    std::size_t slot = 0;
    while (slot < InFlight && pending_[slot].id != 0) {
      ++slot;
    }
    if (slot == InFlight) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    std::uint16_t id = last_;
    do {
      id = static_cast<std::uint16_t>(id == 0xFFFFU ? 1U : id + 1U);
    } while (in_use(id));
    const result<std::size_t> n = write(id);
    if (!n) {
      return reloco::unexpected(n.error());
    }
    last_ = id;
    pending_[slot] = {id, what};
    return sent{*n, id};
  }
  [[nodiscard]] bool in_use(std::uint16_t id) const noexcept {
    bool used = false;
    for (const pending &p : pending_) {
      used = used || p.id == id;
    }
    return used;
  }

  [[nodiscard]] static result<std::size_t> write_message(span<std::byte> out, string_view topic,
                                                         span<const std::byte> data, const publish_options &o,
                                                         std::uint16_t id, bool again) noexcept {
    if (data.size() > 268'435'455U) {
      return reloco::unexpected(error::message_too_large);
    }
    detail::packet_writer w(out);
    RELOCO_RETURN_IF_ERROR(
        w.begin(0x30U | (again ? 8U : 0U) | static_cast<unsigned>(o.qos) << 1U | (o.retain ? 1U : 0U),
                2 + topic.size() + (id != 0 ? 2U : 0U) + data.size()));
    w.field(topic);
    if (id != 0) {
      w.number(id);
    }
    w.bytes(data);
    return w.size();
  }
  [[nodiscard]] static result<std::size_t> write_short(span<std::byte> out, unsigned type, std::uint16_t id) noexcept {
    detail::packet_writer w(out);
    RELOCO_RETURN_IF_ERROR(w.begin(type, 2));
    w.number(id);
    return w.size();
  }
  [[nodiscard]] static result<std::size_t> write_empty(span<std::byte> out, unsigned type) noexcept {
    detail::packet_writer w(out);
    RELOCO_RETURN_IF_ERROR(w.begin(type, 0));
    return w.size();
  }
  [[nodiscard]] result<sent> about_filter(span<std::byte> out, string_view filter, stage what, quality qos) noexcept {
    if (!detail::is_filter(filter)) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (!connected_) {
      return reloco::unexpected(error::not_connected);
    }
    return with_number(what, [&](std::uint16_t id) noexcept -> result<std::size_t> {
      const bool in = what == stage::subscribe;
      detail::packet_writer w(out);
      RELOCO_RETURN_IF_ERROR(w.begin(in ? 0x82 : 0xA2, 4 + filter.size() + (in ? 1U : 0U)));
      w.number(id);
      w.field(filter);
      if (in) {
        w.byte(static_cast<unsigned>(qos));
      }
      return w.size();
    });
  }

  [[nodiscard]] static std::uint16_t number_at(span<const std::byte> b, std::size_t at) noexcept {
    return static_cast<std::uint16_t>(std::to_integer<unsigned>(b[at]) << 8U | std::to_integer<unsigned>(b[at + 1U]));
  }

  [[nodiscard]] result<optional<event>> take(unsigned type, span<const std::byte> body RELOCO_LIFETIMEBOUND) noexcept {
    if (connected_ != (type != 0x20)) {
      return reloco::unexpected(error::protocol_error); // CONNACK comes first, and once
    }
    if (type >> 4U == 3) {
      return take_message(type, body);
    }
    event e;
    if (type == 0xD0) {
      if (!body.empty()) {
        return reloco::unexpected(error::bad_message);
      }
      return optional<event>(e);
    }
    if (body.size() != (type == 0x90 ? 3U : 2U)) {
      return reloco::unexpected(error::bad_message);
    }
    if (type == 0x20) {
      return take_welcome(body);
    }
    e.id = number_at(body, 0);
    if (e.id == 0) {
      return reloco::unexpected(error::bad_message);
    }
    switch (type) {
    case 0x40:
      return finished(e, stage::acknowledge, event_kind::published);
    case 0x70:
      return finished(e, stage::complete, event_kind::published);
    case 0xB0:
      return finished(e, stage::unsubscribe, event_kind::unsubscribed);
    case 0x90: {
      const auto code = std::to_integer<unsigned>(body[2]);
      if (code > 2 && code != 0x80) {
        return reloco::unexpected(error::bad_message);
      }
      e.refused = code == 0x80;
      e.qos = e.refused ? quality::at_most_once : static_cast<quality>(code);
      return finished(e, stage::subscribe, event_kind::subscribed);
    }
    case 0x50: // answered even if we do not know the number, or the server would never be done with it
      for (pending &p : pending_) {
        if (p.id == e.id && p.what == stage::receive) {
          p.what = stage::complete;
        }
      }
      e.kind = event_kind::received;
      return optional<event>(e);
    case 0x62:
      for (std::uint16_t &id : known_) {
        id = id == e.id ? std::uint16_t{0} : id;
      }
      e.kind = event_kind::released;
      return optional<event>(e);
    default:
      return reloco::unexpected(error::protocol_error);
    }
  }
  [[nodiscard]] result<optional<event>> finished(event e RELOCO_LIFETIMEBOUND, stage what, event_kind kind) noexcept {
    for (pending &p : pending_) {
      if (p.id == e.id && p.what == what) {
        p.id = 0;
        e.kind = kind;
        return optional<event>(e);
      }
    }
    return optional<event>(); // an answer that comes twice says nothing new
  }

  [[nodiscard]] result<optional<event>> take_welcome(span<const std::byte> body) noexcept {
    const auto code = std::to_integer<unsigned>(body[1]);
    if (body[0] > std::byte{1} || code > 5 || (code != 0 && body[0] != std::byte{0})) {
      return reloco::unexpected(error::bad_message);
    }
    if (code != 0) {
      constexpr array<error, 5> why{error::protocol_not_supported, error::invalid_argument, error::try_again,
                                    error::permission_denied, error::permission_denied};
      return reloco::unexpected(why[code - 1U]);
    }
    connected_ = true;
    event e;
    e.kind = event_kind::connected;
    e.session_present = body[0] == std::byte{1};
    for (pending &p : pending_) {
      // Subscriptions are not repeated. A server that has forgotten us has nothing left to complete: it had the
      // message.
      if (p.what >= stage::subscribe || (p.what == stage::complete && !e.session_present)) {
        p.id = 0;
      }
    }
    if (!e.session_present) {
      known_ = {};
    }
    return optional<event>(e);
  }

  [[nodiscard]] result<optional<event>> take_message(unsigned type,
                                                     span<const std::byte> body RELOCO_LIFETIMEBOUND) noexcept {
    const unsigned qos = type >> 1U & 3U;
    const std::size_t numbers = qos != 0 ? 2 : 0;
    if (qos == 3 || body.size() < 2 || body.size() - 2 < numbers + number_at(body, 0)) {
      return reloco::unexpected(error::bad_message);
    }
    const std::size_t topic = number_at(body, 0);
    event e;
    e.kind = event_kind::message;
    e.qos = static_cast<quality>(qos);
    e.retained = (type & 1U) != 0;
    e.topic = string_view(body.subspan(2, topic).as_chars());
    e.data = body.subspan(2 + topic + numbers);
    if (!detail::is_topic(e.topic)) {
      return reloco::unexpected(error::bad_message);
    }
    if (qos == 0) {
      return optional<event>(e);
    }
    e.id = number_at(body, 2 + topic);
    if (e.id == 0) {
      return reloco::unexpected(error::bad_message);
    }
    if (qos == 2) {
      for (const std::uint16_t id : known_) {
        if (id == e.id) {
          e.kind = event_kind::repeated;
          return optional<event>(e);
        }
      }
      for (std::uint16_t &id : known_) {
        if (id == 0) {
          id = e.id;
          return optional<event>(e);
        }
      }
      return reloco::unexpected(error::capacity_exceeded);
    }
    return optional<event>(e);
  }

  array<pending, InFlight> pending_{};
  array<std::uint16_t, Incoming> known_{}; // exactly_once messages that we have, and the server does not know it yet
  std::uint16_t last_{0};
  bool connected_{false};
};

} // namespace reloco::mqtt
