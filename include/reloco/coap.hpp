// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file coap.hpp
 * @brief CoAP messages (RFC 7252), as sensors and other small devices speak it: HTTP's methods and answers in a few
 * bytes, over UDP. This reads and writes them; `io/coap.hpp` sends them on a reactor.
 *
 * @code
 * // a request
 * coap::message_writer w(buffer);
 * w.begin(coap::type::confirmable, coap::code::get, id, token);
 * w.uri_path("sensors/temperature");
 * w.accept(coap::content_format::cbor);
 * auto request = w.finish();                                  // result<span<const std::byte>>
 *
 * // an answer with CBOR in it
 * w.begin(coap::type::acknowledgement, coap::code::content, m->id(), m->token());
 * w.content(coap::content_format::cbor);
 * auto n = write_cbor(reading, w.payload_room());
 * auto answer = w.finish(*n);
 *
 * auto m = coap::message::parse(datagram);                    // result<message>: views into the datagram
 * if (m->path_is("sensors/temperature")) { ... }
 * @endcode
 *
 * - Options go in the order of their numbers: `uri_host`, `observe`, `uri_path`, `content`, `uri_query`, `accept`,
 *   `block2`, `block1`. The first mistake, of the order or of room, is kept, and `finish` gives it.
 * - `parse` checks the form of a message. What it means is for the program: an unknown option with an odd number makes
 *   a request one that must be refused (`has_unknown_critical`, `code::bad_option`).
 * - Larger things travel in blocks (RFC 7959): `block_option`.
 * - CoAP itself protects nothing. Use it in a network that you trust, inside DTLS, or with `aead.hpp` in the payload.
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::coap {

enum class type : std::uint8_t {
  confirmable,     ///< Sent again until it is acknowledged.
  non_confirmable, ///< Sent once.
  acknowledgement,
  reset, ///< "I do not know what this is about."
};

/** @brief What a message asks for or says: a class of 3 bits, a dot, and 5 bits, so 0x45 is "2.05". */
enum class code : std::uint8_t {
  empty = 0x00, ///< Only acknowledges, resets, or asks whether anybody is there.
  get = 0x01,
  post = 0x02,
  put = 0x03,
  remove = 0x04,
  fetch = 0x05,
  patch = 0x06,
  ipatch = 0x07,
  created = 0x41,
  deleted = 0x42,
  valid = 0x43,
  changed = 0x44,
  content = 0x45,
  continue_ = 0x5F,
  bad_request = 0x80,
  unauthorized = 0x81,
  bad_option = 0x82,
  forbidden = 0x83,
  not_found = 0x84,
  method_not_allowed = 0x85,
  not_acceptable = 0x86,
  request_entity_incomplete = 0x88,
  precondition_failed = 0x8C,
  request_entity_too_large = 0x8D,
  unsupported_content_format = 0x8F,
  internal_server_error = 0xA0,
  not_implemented = 0xA1,
  bad_gateway = 0xA2,
  service_unavailable = 0xA3,
  gateway_timeout = 0xA4,
  proxying_not_supported = 0xA5,
};
[[nodiscard]] constexpr bool is_request(code c) noexcept {
  return c != code::empty && static_cast<std::uint8_t>(c) < 0x20;
}
[[nodiscard]] constexpr bool is_response(code c) noexcept { return static_cast<std::uint8_t>(c) >= 0x40; }
/** @brief 2.xx. */
[[nodiscard]] constexpr bool is_success(code c) noexcept { return static_cast<std::uint8_t>(c) >> 5U == 2U; }

enum class option : std::uint16_t {
  if_match = 1,
  uri_host = 3,
  etag = 4,
  if_none_match = 5,
  observe = 6,
  uri_port = 7,
  location_path = 8,
  uri_path = 11,
  content_format = 12,
  max_age = 14,
  uri_query = 15,
  accept = 17,
  location_query = 20,
  block2 = 23,
  block1 = 27,
  size2 = 28,
  proxy_uri = 35,
  proxy_scheme = 39,
  size1 = 60,
};

enum class content_format : std::uint16_t {
  text = 0,
  link_format = 40,
  xml = 41,
  octet_stream = 42,
  exi = 47,
  json = 50,
  cbor = 60,
  senml_json = 110,
  senml_cbor = 112,
  lwm2m_tlv = 11542, ///< See `lwm2m_content.hpp`.
};

/** @brief 0 to 8 bytes that tell which request an answer belongs to; the server only gives them back. */
class token {
public:
  constexpr token() noexcept = default;
  /** @brief The first 8 bytes of @p bytes, if there are more. */
  explicit token(span<const std::byte> bytes) noexcept : size_(bytes.size() < 8 ? bytes.size() : 8) {
    bytes_.as_span().first(size_).copy_from(bytes.first(size_));
  }
  /** @brief The 4 bytes of a number: a random one keeps others from guessing it. */
  [[nodiscard]] static token of(std::uint32_t v) noexcept {
    const array<std::byte, 4> b{static_cast<std::byte>(v >> 24U), static_cast<std::byte>(v >> 16U & 0xFFU),
                                static_cast<std::byte>(v >> 8U & 0xFFU), static_cast<std::byte>(v & 0xFFU)};
    return token(b.as_span());
  }
  [[nodiscard]] span<const std::byte> bytes() const noexcept RELOCO_LIFETIMEBOUND {
    return bytes_.as_span().first(size_);
  }
  friend bool operator==(const token &a, const token &b) noexcept { return a.size_ == b.size_ && a.bytes_ == b.bytes_; }
  friend bool operator!=(const token &a, const token &b) noexcept { return !(a == b); }

private:
  array<std::byte, 8> bytes_{};
  std::size_t size_{0};
};

/** @brief One piece of something large: its number, whether more follow, and its size, 16 << `exponent` bytes. */
struct block_option {
  std::uint32_t number{0};  ///< Up to 2^20 - 1.
  bool more{false};         ///< In `block2` of a request: not used.
  std::uint8_t exponent{6}; ///< 0 to 6: 16 to 1024 bytes. All pieces but the last have that size.

  [[nodiscard]] constexpr std::size_t size() const noexcept { return std::size_t{16} << exponent; }
  /** @brief Where the piece begins. */
  [[nodiscard]] constexpr std::uint64_t offset() const noexcept { return std::uint64_t{number} * size(); }
  [[nodiscard]] constexpr std::uint32_t encode() const noexcept { return number << 4U | (more ? 8U : 0U) | exponent; }
  [[nodiscard]] static constexpr optional<block_option> decode(std::uint32_t v) noexcept {
    if ((v & 7U) == 7U || v >> 24U != 0) {
      return nullopt;
    }
    return block_option{v >> 4U, (v & 8U) != 0, static_cast<std::uint8_t>(v & 7U)};
  }
};

/** @brief An option of a message. */
struct RELOCO_POINTER option_view {
  option number{};
  span<const std::byte> value{};

  [[nodiscard]] string_view text() const noexcept { return string_view(value.as_chars()); }
  /** @brief The value as a number, which has its highest byte first and may leave out zeros; nothing if it is longer
   * than 4 bytes. */
  [[nodiscard]] optional<std::uint32_t> number_value() const noexcept {
    if (value.size() > 4) {
      return nullopt;
    }
    std::uint32_t v = 0;
    for (const std::byte b : value) {
      v = v << 8U | std::to_integer<std::uint32_t>(b);
    }
    return v;
  }
};

/** @brief Gives the options of a message one after the other. */
class RELOCO_POINTER option_reader {
public:
  explicit option_reader(span<const std::byte> options RELOCO_LIFETIMEBOUND) noexcept : rest_(options) {}

  /** @brief The next one; nothing at the end, which is where the payload begins, or `bad_message`. */
  [[nodiscard]] result<optional<option_view>> next() noexcept {
    if (rest_.empty() || rest_[0] == std::byte{0xFF}) {
      return optional<option_view>();
    }
    const auto head = std::to_integer<unsigned>(rest_[0]);
    rest_ = rest_.subspan(1);
    const auto delta = extended(head >> 4U);
    const auto size = extended(head & 0x0FU);
    if (!delta || !size || saturating_sum(number_, *delta) > 0xFFFFU || *size > rest_.size()) {
      return reloco::unexpected(error::bad_message);
    }
    number_ += *delta;
    option_view out;
    out.number = static_cast<option>(number_);
    out.value = rest_.first(*size);
    rest_ = rest_.subspan(*size);
    return optional<option_view>(out);
  }
  /** @brief What was not read yet. */
  [[nodiscard]] span<const std::byte> rest() const noexcept { return rest_; }

private:
  [[nodiscard]] result<std::uint32_t> extended(unsigned v) noexcept {
    if (v < 13) {
      return v;
    }
    const std::size_t more = v - 12U; // 13 has one byte more, 14 two
    if (v == 15 || rest_.size() < more) {
      return reloco::unexpected(error::bad_message);
    }
    std::uint32_t out = 0;
    for (std::size_t i = 0; i < more; ++i) {
      out = out << 8U | std::to_integer<std::uint32_t>(rest_[i]);
    }
    rest_ = rest_.subspan(more);
    return out + (v == 13 ? 13U : 269U);
  }

  span<const std::byte> rest_;
  std::uint32_t number_{0};
};

/** @brief A message that came, as views into its datagram. */
class RELOCO_POINTER message {
public:
  /** @brief `bad_message` if @p datagram is none; also for another version of the protocol. */
  [[nodiscard]] static result<message> parse(span<const std::byte> datagram RELOCO_LIFETIMEBOUND) noexcept {
    if (datagram.size() < 4 || std::to_integer<unsigned>(datagram[0]) >> 6U != 1) {
      return reloco::unexpected(error::bad_message);
    }
    const auto first = std::to_integer<unsigned>(datagram[0]);
    const std::size_t token_size = first & 0x0FU;
    message m;
    m.type_ = static_cast<coap::type>(first >> 4U & 3U);
    m.code_ = static_cast<coap::code>(std::to_integer<std::uint8_t>(datagram[1]));
    m.id_ = static_cast<std::uint16_t>(std::to_integer<unsigned>(datagram[2]) << 8U |
                                       std::to_integer<unsigned>(datagram[3]));
    if (token_size > 8 || datagram.size() - 4 < token_size || (m.code_ == coap::code::empty && datagram.size() != 4)) {
      return reloco::unexpected(error::bad_message);
    }
    m.token_ = coap::token(datagram.subspan(4, token_size));
    const span<const std::byte> body = datagram.subspan(4 + token_size);
    option_reader all(body);
    for (;;) {
      const auto o = all.next();
      if (!o) {
        return reloco::unexpected(o.error());
      }
      if (!o->has_value()) {
        break;
      }
    }
    m.options_ = body.first(body.size() - all.rest().size());
    if (!all.rest().empty()) {
      m.payload_ = all.rest().subspan(1);
      if (m.payload_.empty()) {
        return reloco::unexpected(error::bad_message);
      }
    }
    return m;
  }

  [[nodiscard]] coap::type type() const noexcept { return type_; }
  [[nodiscard]] coap::code code() const noexcept { return code_; }
  /** @brief Of the message: an acknowledgement or reset has that of what it is about. */
  [[nodiscard]] std::uint16_t id() const noexcept { return id_; }
  [[nodiscard]] const coap::token &token() const noexcept RELOCO_LIFETIMEBOUND { return token_; }
  [[nodiscard]] span<const std::byte> payload() const noexcept { return payload_; }
  [[nodiscard]] option_reader options() const noexcept { return option_reader(options_); }

  /** @brief The first option @p number. */
  [[nodiscard]] optional<option_view> find(option number) const noexcept {
    option_reader all = options();
    for (;;) {
      const auto o = all.next(); // parse() saw that they are good
      if (!o || !o->has_value() || (*o)->number > number) {
        return nullopt;
      }
      if ((*o)->number == number) {
        return **o;
      }
    }
  }
  [[nodiscard]] optional<std::uint32_t> find_number(option number) const noexcept {
    const auto o = find(number);
    return o.has_value() ? o->number_value() : optional<std::uint32_t>();
  }
  /** @brief `block1` or `block2`; nothing also if it makes no sense. */
  [[nodiscard]] optional<block_option> find_block(option number) const noexcept {
    const auto v = find_number(number);
    return v.has_value() ? block_option::decode(*v) : optional<block_option>();
  }
  [[nodiscard]] bool has_format(content_format f) const noexcept {
    const auto v = find_number(option::content_format);
    return v.has_value() && *v == static_cast<std::uint32_t>(f);
  }

  /** @brief Whether the segments of the path are those of @p path, which has a `/` between them. */
  [[nodiscard]] bool path_is(string_view path) const noexcept {
    option_reader all = options();
    bool first = true;
    for (;;) {
      const auto o = all.next();
      if (!o || !o->has_value()) {
        return path.empty();
      }
      if ((*o)->number != option::uri_path) {
        continue;
      }
      if (!first) {
        if (!path.starts_with('/')) {
          return false;
        }
        path = path.substr(1);
      }
      first = false;
      const string_view segment = (*o)->text();
      if (!path.starts_with(segment)) {
        return false;
      }
      path = path.substr(segment.size());
    }
  }

  /** @brief Whether there is an option that whoever does not know it must not ignore, other than those of `option`. */
  [[nodiscard]] bool has_unknown_critical() const noexcept {
    option_reader all = options();
    for (;;) {
      const auto o = all.next();
      if (!o || !o->has_value()) {
        return false;
      }
      switch ((*o)->number) {
      case option::if_match:
      case option::uri_host:
      case option::if_none_match:
      case option::uri_port:
      case option::uri_path:
      case option::uri_query:
      case option::accept:
      case option::block2:
      case option::block1:
      case option::proxy_uri:
      case option::proxy_scheme:
        break;
      default:
        if ((static_cast<unsigned>((*o)->number) & 1U) != 0) {
          return true;
        }
      }
    }
  }

private:
  message() noexcept = default;

  span<const std::byte> options_{};
  span<const std::byte> payload_{};
  coap::token token_{};
  std::uint16_t id_{0};
  coap::type type_{coap::type::confirmable};
  coap::code code_{coap::code::empty};
};

/** @brief Writes a message; see the file comment. It can be used for one after the other. */
class RELOCO_POINTER message_writer {
public:
  explicit message_writer(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  void begin(coap::type t, coap::code c, std::uint16_t id, const coap::token &token = {}) noexcept {
    at_ = 0;
    last_ = 0;
    marked_ = false;
    status_ = {};
    const span<const std::byte> mark = token.bytes();
    const array<std::byte, 4> head{
        static_cast<std::byte>(0x40U | static_cast<unsigned>(t) << 4U | static_cast<unsigned>(mark.size())),
        static_cast<std::byte>(c), static_cast<std::byte>(id >> 8U), static_cast<std::byte>(id & 0xFFU)};
    put(head.as_span());
    put(mark);
  }

  /** @brief Any option. `invalid_argument` if one with a higher number came before. */
  void add(option number, span<const std::byte> value) noexcept {
    const auto n = static_cast<std::uint32_t>(number);
    if (n < last_ || marked_ || value.size() > 65'000) {
      fail(error::invalid_argument);
      return;
    }
    const std::uint32_t delta = n - last_;
    const auto size = static_cast<std::uint32_t>(value.size());
    put_byte(nibble(delta) << 4U | nibble(size));
    put_extended(delta);
    put_extended(size);
    put(value);
    last_ = n;
  }
  void add(option number, string_view value) noexcept { add(number, value.as_bytes()); }
  void add_number(option number, std::uint32_t value) noexcept {
    array<std::byte, 4> bytes{};
    std::size_t size = 0;
    for (std::uint32_t shift = 32; shift != 0;) {
      shift -= 8;
      if (size != 0 || value >> shift != 0) {
        bytes[size] = static_cast<std::byte>(value >> shift & 0xFFU);
        ++size;
      }
    }
    add(number, bytes.as_span().first(size));
  }

  /** @brief The segments of @p path, which has a `/` between them; one before the first is left out. */
  void uri_path(string_view path) noexcept { add_parts(option::uri_path, path, '/'); }
  /** @brief The parts of @p query, such as "a=1&b=2". */
  void uri_query(string_view query) noexcept { add_parts(option::uri_query, query, '&'); }
  void content(content_format f) noexcept { add_number(option::content_format, static_cast<std::uint32_t>(f)); }
  void accept(content_format f) noexcept { add_number(option::accept, static_cast<std::uint32_t>(f)); }
  void block1(const block_option &b) noexcept { add_number(option::block1, b.encode()); }
  void block2(const block_option &b) noexcept { add_number(option::block2, b.encode()); }
  /** @brief 0 to hear of each change from now on, 1 to stop that (RFC 7641); in a response, a count. */
  void observe(std::uint32_t v) noexcept { add_number(option::observe, v); }

  /** @brief Where a payload can be written, after the last option: then `finish` with its size. Empty after an error.
   */
  [[nodiscard]] span<std::byte> payload_room() noexcept RELOCO_LIFETIMEBOUND {
    if (!marked_) {
      put_byte(0xFF);
      marked_ = true;
    }
    return status_ ? out_.subspan(at_) : span<std::byte>();
  }
  /** @brief The message, with the payload that was written to `payload_room`, of @p size bytes. */
  [[nodiscard]] result<span<const std::byte>> finish(std::size_t size = 0) noexcept RELOCO_LIFETIMEBOUND {
    if (!status_) {
      return reloco::unexpected(status_.error());
    }
    if (size > out_.size() - at_ || (size != 0 && !marked_)) {
      return reloco::unexpected(error::invalid_argument);
    }
    const std::size_t end = size == 0 && marked_ ? at_ - 1U : at_ + size; // no mark without a payload
    return span<const std::byte>(out_.first(end));
  }
  [[nodiscard]] result<span<const std::byte>> finish(span<const std::byte> payload) noexcept RELOCO_LIFETIMEBOUND {
    if (payload.empty()) {
      return finish();
    }
    const std::size_t room = payload_room().size();
    if (status_ && room < payload.size()) {
      fail(error::capacity_exceeded);
    }
    if (!status_) {
      return reloco::unexpected(status_.error());
    }
    payload_room().first(payload.size()).copy_from(payload);
    return finish(payload.size());
  }

private:
  [[nodiscard]] static unsigned nibble(std::uint32_t v) noexcept { return v < 13 ? v : v < 269 ? 13U : 14U; }
  void put_extended(std::uint32_t v) noexcept {
    if (v >= 269) {
      put_byte((v - 269U) >> 8U);
      put_byte((v - 269U) & 0xFFU);
    } else if (v >= 13) {
      put_byte(v - 13U);
    }
  }
  void add_parts(option number, string_view text, char between) noexcept {
    if (text.starts_with(between)) {
      text = text.substr(1);
    }
    while (!text.empty()) {
      const std::size_t end = text.find(between);
      if (end == string_view::npos) {
        add(number, text);
        return;
      }
      add(number, text.substr(0, end));
      text = text.substr(end + 1U);
      if (text.empty()) {
        add(number, text); // "a/" has an empty segment at the end
      }
    }
  }
  void put_byte(unsigned v) noexcept {
    const array<std::byte, 1> b{static_cast<std::byte>(v)};
    put(b.as_span());
  }
  void put(span<const std::byte> bytes) noexcept {
    if (!status_) {
      return;
    }
    if (out_.size() - at_ < bytes.size()) {
      fail(error::capacity_exceeded);
      return;
    }
    out_.subspan(at_, bytes.size()).copy_from(bytes);
    at_ += bytes.size();
  }
  void fail(error e) noexcept {
    if (status_) {
      status_ = reloco::unexpected(e);
    }
  }

  span<std::byte> out_;
  std::size_t at_{0};
  std::uint32_t last_{0};
  bool marked_{false};
  result<void> status_{};
};

/** @brief The 4 bytes that acknowledge or reset the message @p id, and nothing more. */
[[nodiscard]] inline array<std::byte, 4> empty_message(coap::type t, std::uint16_t id) noexcept {
  return {static_cast<std::byte>(0x40U | static_cast<unsigned>(t) << 4U), std::byte{0},
          static_cast<std::byte>(id >> 8U), static_cast<std::byte>(id & 0xFFU)};
}

} // namespace reloco::coap
