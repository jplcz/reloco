// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file mqtt.hpp
 * @brief The client's side of MQTT 3.1.1 and 5, in memory the caller provides. No allocation, no clock, and no reading
 * or writing of its own: `io/mqtt.hpp` does that on a reactor.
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
 * With `connect_options::version` set to `version::v5`:
 * - A message can say how long it is worth delivering (`expiry`), what is in it (`content_type`), and where an answer
 *   should go (`response_topic`, `correlation`); see `publish_options`, and the same names in `event`.
 * - `publish_options::alias` sends a topic only once on each connection, and then two bytes instead of it. The session
 *   does that by itself, for up to 16 topics, if the server allows it.
 * - The server says why it refuses something: `event::reason`, and `refusal()` if it did not let us in. It also tells
 *   its limits, which `publish` keeps to: `room()` counts them in, `message_too_large` and `unsupported_operation` say
 *   the rest.
 * - A server that ends the connection can say so before: the event `closing`.
 * - A server that only knows 3.1.1 does not let us in: `protocol_not_supported`. Connect again with `version::v3_1_1`.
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
#include "xxhash.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::mqtt {

enum class version : std::uint8_t { v3_1_1 = 4, v5 = 5 };

/** @brief A name and a value of the program's own (MQTT 5). */
struct RELOCO_POINTER user_property {
  string_view name;
  string_view value;
};

/** @brief How often a message arrives; MQTT's QoS 0, 1 and 2. */
enum class quality : std::uint8_t { at_most_once, at_least_once, exactly_once };

/** @brief A message that the server publishes when the connection ends without `disconnect`. */
struct RELOCO_POINTER will_message {
  string_view topic;
  span<const std::byte> data{};
  quality qos{quality::at_most_once};
  bool retain{false};
  std::uint32_t delay{0}; ///< MQTT 5: seconds that the server waits for us to come back before it publishes this.
};

struct RELOCO_POINTER connect_options {
  mqtt::version version{mqtt::version::v3_1_1};
  string_view client_id{};          ///< Unique on the server. Empty: it makes one up, for a clean session only.
  string_view user{};               ///< Not sent if empty.
  span<const std::byte> password{}; ///< Only with a user.
  optional<will_message> will{};    ///< See there.
  std::uint16_t keep_alive{60};     ///< In seconds: the longest silence. 0: any.
  bool clean_session{true};         ///< Off: the server keeps subscriptions and messages while this is not connected.
  optional<std::uint32_t> session_expiry{}; ///< MQTT 5: for how many seconds, if not for ever.
  std::uint32_t max_packet{0};              ///< MQTT 5: the longest that the server may send; 0: any.
};

struct RELOCO_POINTER publish_options {
  quality qos{quality::at_most_once};
  bool retain{false}; ///< The server keeps it for whoever subscribes later. Without data, it forgets the one it has.
  // The rest is for MQTT 5, and is left out with 3.1.1.
  optional<std::uint32_t> expiry{};       ///< In seconds: whoever has not got it by then will not.
  bool alias{false};                      ///< Sends the topic only once per connection.
  string_view content_type{};             ///< Such as "application/cbor".
  string_view response_topic{};           ///< Where the answer should go.
  span<const std::byte> correlation{};    ///< What the answer should bring back, to tell what it answers.
  span<const user_property> properties{}; ///< Any others.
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
  closing,      ///< MQTT 5: the server ends the connection, for the `reason`.
};

struct RELOCO_POINTER event {
  event_kind kind{event_kind::pong};
  quality qos{quality::at_most_once}; ///< Of a message; for `subscribed`, the best that will come.
  bool retained{false};               ///< The message is an old one that the server had kept.
  bool session_present{false};        ///< For `connected`: the server still knows this client and its subscriptions.
  bool refused{false};                ///< For `subscribed` and (MQTT 5) others: the server does not do it.
  std::uint16_t id{0};                ///< Which `publish`, `subscribe` or `unsubscribe` this is about.
  string_view topic{};
  span<const std::byte> data{};
  // The rest comes with MQTT 5 only.
  std::uint8_t reason{0};               ///< The server's code: 0x80 and more are failures. 0x10: nobody wants it.
  optional<std::uint32_t> expiry{};     ///< Of a message: seconds that are left. For `connected`: of the session.
  optional<std::uint16_t> keep_alive{}; ///< For `connected`: the server wants this instead of ours.
  string_view client_id{};              ///< For `connected`: the one the server made up.
  string_view text{};                   ///< The reason in words, for people.
  string_view content_type{};
  string_view response_topic{};
  span<const std::byte> correlation{};
  span<const std::byte> properties{}; ///< All of them; see `for_each_user_property`.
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
  void varint(std::size_t v) noexcept {
    while (v >= 0x80) {
      byte(static_cast<unsigned>(v & 0x7FU) | 0x80U);
      v >>= 7U;
    }
    byte(static_cast<unsigned>(v));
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

/** @brief What the names of properties are on the wire. */
enum class property : std::uint8_t {
  expiry = 0x02,
  content_type = 0x03,
  response_topic = 0x08,
  correlation = 0x09,
  session_expiry = 0x11,
  client_id = 0x12,
  keep_alive = 0x13,
  will_delay = 0x18,
  reason = 0x1F,
  receive_maximum = 0x21,
  alias_maximum = 0x22,
  alias = 0x23,
  maximum_quality = 0x24,
  retain_available = 0x25,
  user = 0x26,
  maximum_packet = 0x27,
};

struct RELOCO_POINTER property_value {
  property what{};
  std::uint32_t number{0};
  span<const std::byte> bytes{};
  span<const std::byte> more{}; // the value of a user property
};

/** @brief Gives one property after the other. */
class RELOCO_POINTER property_reader {
public:
  explicit property_reader(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : rest_(in) {}

  /** @brief Nothing at the end; `bad_message` for one that MQTT 5 does not have. */
  [[nodiscard]] result<optional<property_value>> next() noexcept {
    if (rest_.empty()) {
      return optional<property_value>();
    }
    property_value v;
    const auto id = std::to_integer<unsigned>(rest_[0]);
    v.what = static_cast<property>(id);
    rest_ = rest_.subspan(1);
    bool good = false;
    switch (id) {
    case 0x01: // one byte
    case 0x17:
    case 0x19:
    case 0x24:
    case 0x25:
    case 0x28:
    case 0x29:
    case 0x2A:
      good = number(1, v.number);
      break;
    case 0x13: // two
    case 0x21:
    case 0x22:
    case 0x23:
      good = number(2, v.number);
      break;
    case 0x02: // four
    case 0x11:
    case 0x18:
    case 0x27:
      good = number(4, v.number);
      break;
    case 0x0B: { // as many as it takes
      std::size_t shift = 0;
      while (!good && shift < 28 && !rest_.empty()) {
        const auto b = std::to_integer<unsigned>(rest_[0]);
        rest_ = rest_.subspan(1);
        v.number |= (b & 0x7FU) << shift;
        shift += 7;
        good = b < 0x80;
      }
      break;
    }
    case 0x03: // text or bytes
    case 0x08:
    case 0x09:
    case 0x12:
    case 0x15:
    case 0x16:
    case 0x1A:
    case 0x1C:
    case 0x1F:
      good = field(v.bytes);
      break;
    case 0x26:
      good = field(v.bytes) && field(v.more);
      break;
    default:
      break;
    }
    return good ? result<optional<property_value>>(optional<property_value>(v))
                : reloco::unexpected(error::bad_message);
  }

private:
  [[nodiscard]] bool number(std::size_t size, std::uint32_t &out) noexcept {
    if (rest_.size() < size) {
      return false;
    }
    for (std::size_t i = 0; i < size; ++i) {
      out = out << 8U | std::to_integer<std::uint32_t>(rest_[i]);
    }
    rest_ = rest_.subspan(size);
    return true;
  }
  [[nodiscard]] bool field(span<const std::byte> &out) noexcept {
    std::uint32_t size = 0;
    if (!number(2, size) || rest_.size() < size) {
      return false;
    }
    out = rest_.first(size);
    rest_ = rest_.subspan(size);
    return true;
  }

  span<const std::byte> rest_;
};

/** @brief Counts, or writes, properties: the same calls twice, as the size comes first. */
class RELOCO_POINTER property_sink {
public:
  property_sink() noexcept = default;
  explicit property_sink(packet_writer &w RELOCO_LIFETIMEBOUND) noexcept : out_(w) {}

  void number(property p, std::size_t bytes, std::uint32_t v) noexcept {
    size_ += 1 + bytes;
    if (out_.has_value()) {
      out_->byte(static_cast<unsigned>(p));
      for (std::size_t i = bytes; i != 0; --i) {
        out_->byte(v >> (8U * (i - 1U)) & 0xFFU);
      }
    }
  }
  void field(property p, span<const std::byte> v) noexcept {
    if (v.empty()) {
      return;
    }
    size_ += 3 + v.size();
    if (out_.has_value()) {
      out_->byte(static_cast<unsigned>(p));
      out_->field(v);
    }
  }
  void user(const user_property &u) noexcept {
    size_ += 5 + u.name.size() + u.value.size();
    if (out_.has_value()) {
      out_->byte(static_cast<unsigned>(property::user));
      out_->field(u.name);
      out_->field(u.value);
    }
  }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }

private:
  optional<packet_writer &> out_{};
  std::size_t size_{0};
};
[[nodiscard]] constexpr std::size_t varint_size(std::size_t v) noexcept {
  return v < 0x80 ? 1 : v < 0x4000 ? 2 : v < 0x20'0000 ? 3 : 4;
}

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

/** @brief Calls @p f with each `user_property` of an event. */
template <typename F> void for_each_user_property(const event &e, F &&f) noexcept {
  detail::property_reader all(e.properties);
  for (;;) {
    const auto p = all.next(); // receive() saw that they are good
    if (!p || !p->has_value()) {
      return;
    }
    if ((*p)->what == detail::property::user) {
      f(user_property{string_view((*p)->bytes.as_chars()), string_view((*p)->more.as_chars())});
    }
  }
}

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
 * The other end has limits too, which only MQTT 5 tells. With 3.1.1, a server may drop messages beyond its own:
 * mosquitto's is 20, unless it is configured. And if it has more unfinished messages for us than `Incoming`, which
 * takes two bytes for each, `receive` gives `capacity_exceeded`.
 */
template <std::size_t InFlight = 16, std::size_t Incoming = 64> class session {
  static_assert(InFlight > 0 && InFlight < 32'768 && Incoming > 0, "mqtt: the numbers have 16 bits");

public:
  /** @brief The first packet of a connection. `invalid_argument` for options that MQTT has no way to say. */
  [[nodiscard]] result<std::size_t> connect(span<std::byte> out, const connect_options &o) noexcept {
    connected_ = false;
    five_ = o.version == version::v5;
    limits_ = {};
    aliases_ = {};
    refusal_ = 0;
    const bool has_user = !o.user.empty();
    if (!detail::is_text(o.client_id) || !detail::is_text(o.user) || o.password.size() > 65'535 ||
        (!o.password.empty() && !has_user) || (o.client_id.empty() && !o.clean_session && !five_)) {
      return reloco::unexpected(error::invalid_argument);
    }
    detail::property_sink count;
    greet(count, o);
    std::size_t size = 10 + 2 + o.client_id.size() + (five_ ? 1U + count.size() : 0U); // fewer than 128
    unsigned flags = o.clean_session ? 2U : 0U;
    if (o.will.has_value()) {
      if (!detail::is_topic(o.will->topic) || o.will->data.size() > 65'535) {
        return reloco::unexpected(error::invalid_argument);
      }
      flags |= 4U | static_cast<unsigned>(o.will->qos) << 3U | (o.will->retain ? 0x20U : 0U);
      size += 4 + o.will->topic.size() + o.will->data.size() + (!five_ ? 0U : o.will->delay != 0 ? 6U : 1U);
    }
    if (has_user) {
      flags |= 0x80U | (o.password.empty() ? 0U : 0x40U);
      size += 2 + o.user.size() + (o.password.empty() ? 0 : 2 + o.password.size());
    }
    detail::packet_writer w(out);
    RELOCO_RETURN_IF_ERROR(w.begin(0x10, size));
    w.field("MQTT");
    w.byte(static_cast<unsigned>(o.version));
    w.byte(flags);
    w.number(o.keep_alive);
    if (five_) {
      w.varint(count.size());
      detail::property_sink put(w);
      greet(put, o);
    }
    w.field(o.client_id);
    if (o.will.has_value()) {
      if (five_) {
        w.varint(o.will->delay != 0 ? 5 : 0);
        if (o.will->delay != 0) {
          detail::property_sink put(w);
          put.number(detail::property::will_delay, 4, o.will->delay);
        }
      }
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
    RELOCO_RETURN_IF_ERROR(allowed(o));
    if (o.qos == quality::at_most_once) {
      const auto n = write_message(out, topic, data, o, 0, false);
      return n ? result<sent>(sent{*n, 0}) : reloco::unexpected(n.error());
    }
    const auto at = free_place();
    if (!at.has_value() || room() == 0) { // the server's limit can be lower than ours
      return reloco::unexpected(error::capacity_exceeded);
    }
    const auto n = write_message(out, topic, data, o, at->id, false);
    if (!n) {
      return reloco::unexpected(n.error());
    }
    take_place(*at, o.qos == quality::at_least_once ? stage::acknowledge : stage::receive);
    return sent{*n, at->id};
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
    RELOCO_RETURN_IF_ERROR(allowed(o));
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
  /** @brief How many more messages may be sent that the server has to answer. */
  [[nodiscard]] std::size_t room() const noexcept {
    std::size_t free = 0;
    std::size_t messages = 0;
    for (const pending &p : pending_) {
      free += p.id == 0 ? 1U : 0U;
      messages += p.id != 0 && p.what < stage::subscribe ? 1U : 0U;
    }
    const std::size_t theirs = limits_.in_flight > messages ? limits_.in_flight - messages : 0;
    return free < theirs ? free : theirs;
  }
  /** @brief The code with which the server did not let us in: with MQTT 5, 0x80 or more. 0 if it did. */
  [[nodiscard]] std::uint8_t refusal() const noexcept { return refusal_; }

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
   * `permission_denied`, `try_again`, `invalid_argument` (the client id) or `protocol_not_supported`; `refusal()` is
   * more exact. */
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
    received r;
    r.consumed = **size;
    const auto news = take(type, in.subspan(head, **size - head), r.event.emplace());
    if (!news) {
      return reloco::unexpected(news.error());
    }
    if (!*news) {
      r.event.reset();
    }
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
      return e.refused ? result<std::size_t>(std::size_t{0}) : write_short(out, 0x62, e.id);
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

  /** @brief What the server told of itself. */
  struct limits {
    std::size_t in_flight{65'535};
    std::uint32_t packet{0xFFFF'FFFF};
    std::uint32_t aliases{0};
    std::uint32_t qos{2};
    bool retain{true};
  };

  static void greet(detail::property_sink &to, const connect_options &o) noexcept {
    // 3.1.1 has no word for the end of a session that is kept.
    const std::uint32_t expiry = o.session_expiry.value_or(o.clean_session ? 0U : 0xFFFF'FFFFU);
    if (expiry != 0) {
      to.number(detail::property::session_expiry, 4, expiry);
    }
    if (Incoming < 65'535) {
      to.number(detail::property::receive_maximum, 2, static_cast<std::uint32_t>(Incoming));
    }
    if (o.max_packet != 0) {
      to.number(detail::property::maximum_packet, 4, o.max_packet);
    }
  }
  [[nodiscard]] static bool is_short(string_view s) noexcept { return s.empty() || detail::is_text(s); }
  [[nodiscard]] result<void> allowed(const publish_options &o) const noexcept {
    if (!five_) {
      return {};
    }
    if (static_cast<std::uint32_t>(o.qos) > limits_.qos || (o.retain && !limits_.retain)) {
      return reloco::unexpected(error::unsupported_operation);
    }
    bool good = is_short(o.content_type) && (o.response_topic.empty() || detail::is_topic(o.response_topic)) &&
                o.correlation.size() <= 65'535;
    for (const user_property &u : o.properties) {
      good = good && is_short(u.name) && is_short(u.value);
    }
    return good ? result<void>() : reloco::unexpected(error::invalid_argument);
  }

  /** @brief Where to remember a packet that will be answered, and its number. */
  struct place {
    std::size_t slot{0};
    std::uint16_t id{0};
  };
  [[nodiscard]] optional<place> free_place() const noexcept {
    std::size_t slot = 0;
    while (slot < InFlight && pending_[slot].id != 0) {
      ++slot;
    }
    if (slot == InFlight) {
      return nullopt;
    }
    std::uint16_t id = last_;
    do {
      id = static_cast<std::uint16_t>(id == 0xFFFFU ? 1U : id + 1U);
    } while (in_use(id));
    return place{slot, id};
  }
  void take_place(const place &at, stage what) noexcept {
    last_ = at.id;
    pending_[at.slot] = {at.id, what};
  }
  [[nodiscard]] bool in_use(std::uint16_t id) const noexcept {
    bool used = false;
    for (const pending &p : pending_) {
      used = used || p.id == id;
    }
    return used;
  }

  static void describe(detail::property_sink &to, const publish_options &o, std::uint32_t alias) noexcept {
    if (o.expiry.has_value()) {
      to.number(detail::property::expiry, 4, *o.expiry);
    }
    if (alias != 0) {
      to.number(detail::property::alias, 2, alias);
    }
    to.field(detail::property::content_type, o.content_type.as_bytes());
    to.field(detail::property::response_topic, o.response_topic.as_bytes());
    to.field(detail::property::correlation, o.correlation);
    for (const user_property &u : o.properties) {
      to.user(u);
    }
  }
  [[nodiscard]] static std::uint64_t topic_hash(string_view topic) noexcept {
    xxh64_hasher h;
    h.write(topic.as_bytes());
    return h.finish();
  }
  /** @brief The number for the topic with the hash @p key, the next free one if it has none yet, or 0. */
  [[nodiscard]] std::uint32_t alias_of(std::uint64_t key) const noexcept {
    for (std::size_t i = 0; i < aliases_.size() && i < limits_.aliases; ++i) {
      if (aliases_[i] == key || aliases_[i] == 0) {
        return static_cast<std::uint32_t>(i + 1U);
      }
    }
    return 0;
  }

  [[nodiscard]] result<std::size_t> write_message(span<std::byte> out, string_view topic, span<const std::byte> data,
                                                  const publish_options &o, std::uint16_t id, bool again) noexcept {
    if (data.size() > 268'435'455U) {
      return reloco::unexpected(error::message_too_large);
    }
    std::size_t size = (id != 0 ? 2U : 0U) + data.size();
    std::uint64_t key = 0;
    std::uint32_t alias = 0;
    bool known = false;
    detail::property_sink count;
    if (five_) {
      if (o.alias) {
        key = topic_hash(topic) | 1U; // 0 is for a free place
        alias = alias_of(key);
        known = alias != 0 && aliases_[alias - 1U] == key;
      }
      describe(count, o, alias);
      size += detail::varint_size(count.size()) + count.size();
    }
    const string_view name = known ? string_view() : topic;
    size += 2 + name.size();
    if (size + 1U + detail::varint_size(size) > limits_.packet) {
      return reloco::unexpected(error::message_too_large);
    }
    detail::packet_writer w(out);
    RELOCO_RETURN_IF_ERROR(
        w.begin(0x30U | (again ? 8U : 0U) | static_cast<unsigned>(o.qos) << 1U | (o.retain ? 1U : 0U), size));
    w.field(name);
    if (id != 0) {
      w.number(id);
    }
    if (five_) {
      w.varint(count.size());
      detail::property_sink put(w);
      describe(put, o, alias);
      if (alias != 0) {
        aliases_[alias - 1U] = key;
      }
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
    const auto at = free_place();
    if (!at.has_value()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const bool in = what == stage::subscribe;
    detail::packet_writer w(out);
    RELOCO_RETURN_IF_ERROR(w.begin(in ? 0x82 : 0xA2, 4 + filter.size() + (in ? 1U : 0U) + (five_ ? 1U : 0U)));
    w.number(at->id);
    if (five_) {
      w.byte(0); // no properties
    }
    w.field(filter);
    if (in) {
      w.byte(static_cast<unsigned>(qos));
    }
    take_place(*at, what);
    return sent{w.size(), at->id};
  }

  [[nodiscard]] static std::uint16_t number_at(span<const std::byte> b, std::size_t at) noexcept {
    return static_cast<std::uint16_t>(std::to_integer<unsigned>(b[at]) << 8U | std::to_integer<unsigned>(b[at + 1U]));
  }

  [[nodiscard]] result<bool> take(unsigned type, span<const std::byte> body RELOCO_LIFETIME_CAPTURE_BY(e),
                                  event &e) noexcept {
    if (connected_ != (type != 0x20)) {
      return reloco::unexpected(error::protocol_error); // CONNACK comes first, and once
    }
    if (type >> 4U == 3) {
      return take_message(type, body, e);
    }
    if (five_ && type != 0xD0) {
      return take_with_reason(type, body, e);
    }
    if (type == 0xD0) {
      if (!body.empty()) {
        return reloco::unexpected(error::bad_message);
      }
      return true;
    }
    if (body.size() != (type == 0x90 ? 3U : 2U)) {
      return reloco::unexpected(error::bad_message);
    }
    if (type == 0x20) {
      return take_welcome(body, e);
    }
    e.id = number_at(body, 0);
    return e.id == 0 ? reloco::unexpected(error::bad_message) : conclude(type, body, e);
  }
  /** @brief What an answer with the number `e.id` means, and whether the program has to hear of it. In @p body,
   * what 3.1.1 has there. */
  [[nodiscard]] result<bool> conclude(unsigned type, span<const std::byte> body, event &e) noexcept {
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
      if (e.refused) { // and that is the end of it
        return finished(e, stage::receive, event_kind::published);
      }
      for (pending &p : pending_) {
        if (p.id == e.id && p.what == stage::receive) {
          p.what = stage::complete;
        }
      }
      e.kind = event_kind::received;
      return true;
    case 0x62:
      for (std::uint16_t &id : known_) {
        id = id == e.id ? std::uint16_t{0} : id;
      }
      e.kind = event_kind::released;
      return true;
    default:
      return reloco::unexpected(error::protocol_error);
    }
  }
  /** @brief Takes the size of the properties and them away from @p rest. */
  [[nodiscard]] static result<span<const std::byte>> take_properties(span<const std::byte> &rest) noexcept {
    std::size_t size = 0;
    for (std::size_t i = 0; i < 4 && i < rest.size(); ++i) {
      const auto b = std::to_integer<std::size_t>(rest[i]);
      size |= (b & 0x7FU) << (7U * i);
      if (b < 0x80) {
        const span<const std::byte> after = rest.subspan(i + 1U);
        if (after.size() < size) {
          break;
        }
        rest = after.subspan(size);
        return after.first(size);
      }
    }
    return reloco::unexpected(error::bad_message);
  }
  /** @brief Puts what @p properties say into @p e and, if they are those of the greeting, into @p of_server. */
  [[nodiscard]] static result<void> read_properties(span<const std::byte> properties RELOCO_LIFETIME_CAPTURE_BY(e),
                                                    event &e, limits &of_server) noexcept {
    e.properties = properties;
    detail::property_reader all(properties);
    for (;;) {
      const auto next = all.next();
      if (!next) {
        return reloco::unexpected(next.error());
      }
      if (!next->has_value()) {
        return {};
      }
      const detail::property_value &v = **next;
      const string_view text(v.bytes.as_chars());
      switch (v.what) {
      case detail::property::expiry:
      case detail::property::session_expiry:
        e.expiry = v.number;
        break;
      case detail::property::content_type:
        e.content_type = text;
        break;
      case detail::property::response_topic:
        e.response_topic = text;
        break;
      case detail::property::correlation:
        e.correlation = v.bytes;
        break;
      case detail::property::client_id:
        e.client_id = text;
        break;
      case detail::property::keep_alive:
        e.keep_alive = static_cast<std::uint16_t>(v.number);
        break;
      case detail::property::reason:
        e.text = text;
        break;
      case detail::property::receive_maximum:
        of_server.in_flight = v.number;
        break;
      case detail::property::alias_maximum:
        of_server.aliases = v.number;
        break;
      case detail::property::maximum_quality:
        of_server.qos = v.number;
        break;
      case detail::property::retain_available:
        of_server.retain = v.number != 0;
        break;
      case detail::property::maximum_packet:
        of_server.packet = v.number;
        break;
      case detail::property::alias: // we did not say that we take any
        return reloco::unexpected(error::protocol_error);
      default:
        break;
      }
      if ((v.what == detail::property::receive_maximum || v.what == detail::property::maximum_packet) &&
          v.number == 0) {
        return reloco::unexpected(error::protocol_error);
      }
    }
  }
  /** @brief The packets that MQTT 5 has added a reason and properties to. */
  [[nodiscard]] result<bool> take_with_reason(unsigned type, span<const std::byte> body RELOCO_LIFETIME_CAPTURE_BY(e),
                                              event &e) noexcept {
    if (type == 0x20 || type == 0xE0) {
      const std::size_t head = type == 0x20 ? 2 : 1;
      if (body.size() < head && type == 0x20) {
        return reloco::unexpected(error::bad_message);
      }
      if (body.size() >= head) {
        e.reason = std::to_integer<std::uint8_t>(body[head - 1U]);
        if (type == 0x20 && body.size() == 2 && e.reason != 0) { // from a server that only knows 3.1.1
          refusal_ = e.reason;
          return reloco::unexpected(error::protocol_not_supported);
        }
        limits theirs{};
        if (body.size() > head) {
          span<const std::byte> rest = body.subspan(head);
          const auto properties = take_properties(rest);
          if (!properties || !rest.empty()) {
            return reloco::unexpected(error::bad_message);
          }
          RELOCO_RETURN_IF_ERROR(read_properties(*properties, e, theirs));
        }
        if (type == 0x20) {
          if (body[0] > std::byte{1}) {
            return reloco::unexpected(error::bad_message);
          }
          e.session_present = body[0] == std::byte{1};
          refusal_ = e.reason;
          if (e.reason != 0) {
            return reloco::unexpected(why(e.reason));
          }
          limits_ = theirs;
          return welcome(e);
        }
      }
      e.kind = event_kind::closing;
      e.refused = e.reason >= 0x80;
      return true;
    }
    if (body.size() < 2 || number_at(body, 0) == 0) {
      return reloco::unexpected(error::bad_message);
    }
    e.id = number_at(body, 0);
    limits none{};
    span<const std::byte> rest = body.subspan(2);
    const bool about_filter = type == 0x90 || type == 0xB0;
    if (!about_filter && !rest.empty()) { // the reason first, and both may be left out
      e.reason = std::to_integer<std::uint8_t>(rest[0]);
      rest = rest.subspan(1);
    }
    if (about_filter || !rest.empty()) {
      const auto properties = take_properties(rest);
      if (!properties || rest.size() != (about_filter ? 1U : 0U)) {
        return reloco::unexpected(error::bad_message);
      }
      RELOCO_RETURN_IF_ERROR(read_properties(*properties, e, none));
    }
    array<std::byte, 3> as_before{};
    if (about_filter) {
      e.reason = std::to_integer<std::uint8_t>(rest[0]);
      as_before[2] = e.reason >= 0x80 ? std::byte{0x80} : rest[0];
    }
    e.refused = e.reason >= 0x80;
    return conclude(type, as_before.as_span(), e);
  }
  [[nodiscard]] static error why(std::uint8_t reason) noexcept {
    switch (reason) {
    case 0x84:
      return error::protocol_not_supported;
    case 0x85:
      return error::invalid_argument;
    case 0x86: // the user or the password
    case 0x87:
    case 0x8A:
    case 0x8C:
      return error::permission_denied;
    case 0x88: // not there, busy, out of quota, too many connections
    case 0x89:
    case 0x97:
    case 0x9F:
      return error::try_again;
    case 0x95:
      return error::message_too_large;
    default:
      return error::protocol_error;
    }
  }

  [[nodiscard]] result<bool> finished(event &e, stage what, event_kind kind) noexcept {
    for (pending &p : pending_) {
      if (p.id == e.id && p.what == what) {
        p.id = 0;
        e.kind = kind;
        return true;
      }
    }
    return false; // an answer that comes twice says nothing new
  }

  [[nodiscard]] result<bool> take_welcome(span<const std::byte> body, event &e) noexcept {
    const auto code = std::to_integer<unsigned>(body[1]);
    if (body[0] > std::byte{1} || code > 5 || (code != 0 && body[0] != std::byte{0})) {
      return reloco::unexpected(error::bad_message);
    }
    refusal_ = static_cast<std::uint8_t>(code);
    if (code != 0) {
      constexpr array<error, 5> reasons{error::protocol_not_supported, error::invalid_argument, error::try_again,
                                        error::permission_denied, error::permission_denied};
      return reloco::unexpected(reasons[code - 1U]);
    }
    e.session_present = body[0] == std::byte{1};
    return welcome(e);
  }
  [[nodiscard]] result<bool> welcome(event &e) noexcept {
    connected_ = true;
    e.kind = event_kind::connected;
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
    return true;
  }

  [[nodiscard]] result<bool> take_message(unsigned type, span<const std::byte> body RELOCO_LIFETIME_CAPTURE_BY(e),
                                          event &e) noexcept {
    const unsigned qos = type >> 1U & 3U;
    const std::size_t numbers = qos != 0 ? 2 : 0;
    if (qos == 3 || body.size() < 2 || body.size() - 2 < numbers + number_at(body, 0)) {
      return reloco::unexpected(error::bad_message);
    }
    const std::size_t topic = number_at(body, 0);
    e.kind = event_kind::message;
    e.qos = static_cast<quality>(qos);
    e.retained = (type & 1U) != 0;
    e.topic = string_view(body.subspan(2, topic).as_chars());
    e.data = body.subspan(2 + topic + numbers);
    if (five_) {
      const auto properties = take_properties(e.data);
      if (!properties) {
        return reloco::unexpected(properties.error());
      }
      limits none{};
      RELOCO_RETURN_IF_ERROR(read_properties(*properties, e, none));
    }
    if (!detail::is_topic(e.topic)) {
      return reloco::unexpected(error::bad_message);
    }
    if (qos == 0) {
      return true;
    }
    e.id = number_at(body, 2 + topic);
    if (e.id == 0) {
      return reloco::unexpected(error::bad_message);
    }
    if (qos == 2) {
      for (const std::uint16_t id : known_) {
        if (id == e.id) {
          e.kind = event_kind::repeated;
          return true;
        }
      }
      for (std::uint16_t &id : known_) {
        if (id == 0) {
          id = e.id;
          return true;
        }
      }
      return reloco::unexpected(error::capacity_exceeded);
    }
    return true;
  }

  array<pending, InFlight> pending_{};
  array<std::uint16_t, Incoming> known_{}; // exactly_once messages that we have, and the server does not know it yet
  array<std::uint64_t, 16> aliases_{};     // the hash of the topic that each number stands for on this connection
  limits limits_{};
  std::uint16_t last_{0};
  std::uint8_t refusal_{0};
  bool five_{false};
  bool connected_{false};
};

} // namespace reloco::mqtt
