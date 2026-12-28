// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sse.hpp
 * @brief Server-sent events (`text/event-stream`): messages that an HTTP server sends one after another in a response
 * that does not end. Browsers read them with `EventSource`.
 *
 * @code
 * reloco::array<char, 4096> room;                          // for the data of one event
 * reloco::sse_parser parser(room.as_span());
 * while (auto e = parser.next(received)) {                 // takes from the front of what came, in pieces of any size
 *   if (!e->has_value()) break;                            // needs more
 *   use((*e)->type, (*e)->data);                           // valid until the next call
 * }
 *
 * reloco::sse_event event;
 * event.type = "temperature";
 * event.data = "21.5";
 * auto bytes = reloco::write_sse_event(out, event);        // result<span<const std::byte>>: to be sent
 * @endcode
 *
 * - Data may have several lines. They end with '\n' for the reader, however they were written.
 * - When the connection breaks, the client connects again after `retry()`, calls `restart()`, and sends `last_id()`, if
 *   there is one, as the header `Last-Event-ID`. The server then goes on after that event.
 * - `sse_comment` is sent now and then when nothing happens, so that nobody takes the connection for a dead one.
 *
 * It allocates nothing and does no I/O; `io/sse.hpp` puts it on HTTP connections.
 */

#include "array.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief The `Content-Type` of such a response, and what a client asks for with `Accept`. */
inline constexpr string_view sse_content_type{"text/event-stream"};
/** @brief A line that readers skip. */
inline constexpr string_view sse_comment{":\n\n"};

struct RELOCO_POINTER sse_event {
  string_view type{"message"};
  string_view data{};
  string_view id{};           ///< Of the parser: the last one that was sent, with this event or before.
  optional<duration> retry{}; ///< To be sent; from the parser: only if it came with this event.
};

/** @brief Finds the events in what a server sends; see the file comment. */
class RELOCO_POINTER sse_parser {
public:
  static constexpr std::size_t max_type = 64;
  static constexpr std::size_t max_id = 128;

  /** @brief The data of an event, with one byte for each line, must have room in @p room. */
  explicit sse_parser(span<char> room RELOCO_LIFETIMEBOUND) noexcept : room_(room) {}

  /**
   * @brief Takes bytes from the front of @p in until an event is complete; nothing if there is none in all of it.
   * `message_too_large` for an event that is longer than the room, or has a type or an id that is too long: it is
   * skipped, and the next call goes on after it.
   */
  [[nodiscard]] result<optional<sse_event>> next(span<const std::byte> &in) noexcept {
    if (given_) {
      forget_event();
    }
    while (!in.empty()) {
      const char c = static_cast<char>(in[0]);
      in = in.subspan(1);
      if (start_ < byte_order_mark.size()) {
        if (c == byte_order_mark[start_]) {
          ++start_;
          continue;
        }
        if (start_ != 0) {
          put_name('?');
        }
        start_ = byte_order_mark.size(); // a part of the mark begins the name of a field that nobody knows
      }
      if (c == '\n' && after_return_) {
        after_return_ = false;
        continue;
      }
      after_return_ = c == '\r';
      if (c != '\n' && c != '\r') {
        take(c);
        continue;
      }
      if (part_ != part::name || name_size_ != 0) {
        end_line();
        continue;
      }
      const bool lost = lost_;
      if (lost || has_data_) {
        given_ = true;
        if (lost) {
          return reloco::unexpected(error::message_too_large);
        }
        return optional<sse_event>(sse_event{type_size_ == 0 ? string_view("message") : view(type_, type_size_),
                                             string_view(span<const char>(room_).first(size_ - 1)), last_id(),
                                             new_retry_ ? retry_ : optional<duration>()});
      }
      forget_event();
    }
    return optional<sse_event>();
  }

  /** @brief The id to go on after; empty if the server sent none. */
  [[nodiscard]] string_view last_id() const noexcept RELOCO_LIFETIMEBOUND { return view(ids_[id_], id_size_); }
  /** @brief How long to wait before connecting again, if the server said. */
  [[nodiscard]] optional<duration> retry() const noexcept { return retry_; }

  /** @brief For a new connection: forgets the event that was cut short, not `last_id` and `retry`. */
  void restart() noexcept {
    forget_event();
    part_ = part::name;
    name_size_ = 0;
    start_ = 0;
    after_return_ = false;
  }

private:
  enum class part : std::uint8_t { name, space, value };
  enum class field : std::uint8_t { other, data, type, id, retry };
  static constexpr string_view byte_order_mark{"\xEF\xBB\xBF"};
  static constexpr std::size_t max_name = 6; // one more than any that is known

  [[nodiscard]] static string_view view(const array<char, max_type> &a RELOCO_LIFETIMEBOUND, std::size_t n) noexcept {
    return string_view(a.as_span().first(n));
  }
  [[nodiscard]] static string_view view(const array<char, max_id> &a RELOCO_LIFETIMEBOUND, std::size_t n) noexcept {
    return string_view(a.as_span().first(n));
  }

  void forget_event() noexcept {
    given_ = false;
    lost_ = false;
    new_retry_ = false;
    size_ = 0;
    has_data_ = false;
    type_size_ = 0;
  }

  void put_name(char c) noexcept {
    if (name_size_ < max_name) {
      name_[name_size_] = c;
      ++name_size_;
    }
  }
  void take(char c) noexcept {
    if (part_ == part::name) {
      if (c == ':') {
        begin_value();
        part_ = part::space;
      } else {
        put_name(c);
      }
      return;
    }
    if (part_ == part::space) {
      part_ = part::value;
      if (c == ' ') {
        return;
      }
    }
    switch (field_) {
    case field::data:
      put_data(c);
      break;
    case field::type:
      if (type_size_ == type_.size()) {
        lost_ = true;
      } else {
        type_[type_size_] = c;
        ++type_size_;
      }
      break;
    case field::id:
      if (c == '\0') {
        good_ = false;
      } else if (count_ == max_id) {
        lost_ = true;
        good_ = false;
      } else {
        ids_[1U - id_][count_] = c;
        ++count_;
      }
      break;
    case field::retry:
      good_ = good_ && c >= '0' && c <= '9' && count_ < 10;
      if (good_) {
        number_ = number_ * 10 + static_cast<std::uint64_t>(c - '0');
        ++count_;
      }
      break;
    case field::other:
      break;
    }
  }
  void put_data(char c) noexcept {
    if (size_ == room_.size()) {
      lost_ = true;
      return;
    }
    room_[size_] = c;
    ++size_;
  }

  void begin_value() noexcept {
    const string_view name = string_view(name_.as_span().first(name_size_));
    field_ = name == "data"    ? field::data
             : name == "event" ? field::type
             : name == "id"    ? field::id
             : name == "retry" ? field::retry
                               : field::other;
    count_ = 0;
    number_ = 0;
    good_ = true;
    if (field_ == field::type) {
      type_size_ = 0;
    }
  }
  void end_line() noexcept {
    if (part_ == part::name) {
      begin_value(); // a name without a colon: the value is empty
    }
    if (field_ == field::data) {
      put_data('\n');
      has_data_ = true;
    } else if (field_ == field::id && good_) {
      id_ = 1U - id_;
      id_size_ = count_;
    } else if (field_ == field::retry && good_ && count_ != 0) {
      retry_ = duration::from_millis(number_);
      new_retry_ = true;
    }
    part_ = part::name;
    name_size_ = 0;
  }

  span<char> room_;
  std::size_t size_{0};
  std::size_t count_{0}; // digits, or characters of an id
  std::uint64_t number_{0};
  optional<duration> retry_{};
  array<char, max_type> type_{};
  std::size_t type_size_{0};
  array<array<char, max_id>, 2> ids_{}; // the last one, and one that is not complete
  std::size_t id_size_{0};
  std::size_t id_{0};
  std::size_t start_{0}; // how much of a byte order mark was there
  array<char, max_name> name_{};
  std::size_t name_size_{0};
  part part_{part::name};
  field field_{field::other};
  bool has_data_{false};
  bool good_{false};
  bool new_retry_{false};
  bool lost_{false};
  bool given_{false};
  bool after_return_{false};
};

namespace detail {
/** @brief Writes text into a buffer, and remembers if it did not fit. */
class RELOCO_POINTER sse_output {
public:
  explicit sse_output(span<char> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}
  void put(string_view text) noexcept {
    full_ = full_ || text.size() > out_.size() - size_;
    if (!full_) {
      out_.subspan(size_, text.size()).copy_from(span<const char>(text));
      size_ += text.size();
    }
  }
  void field(string_view name, string_view value) noexcept {
    put(name);
    put(": ");
    put(value);
    put("\n");
  }
  [[nodiscard]] result<span<const std::byte>> bytes() const noexcept {
    if (full_) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return string_view(span<const char>(out_).first(size_)).as_bytes();
  }

private:
  span<char> out_;
  std::size_t size_{0};
  bool full_{false};
};
} // namespace detail

/** @brief Writes @p event into @p out; the bytes to send, which are in there. `capacity_exceeded` if there is no room,
 * `invalid_argument` if the type or the id has a line break, or the id a zero byte. */
[[nodiscard]] inline result<span<const std::byte>> write_sse_event(span<char> out RELOCO_LIFETIMEBOUND,
                                                                   const sse_event &event) noexcept {
  if (event.type.find_first_of("\n\r") != string_view::npos ||
      event.id.find_first_of(string_view("\n\r\0", 3)) != string_view::npos) {
    return reloco::unexpected(error::invalid_argument);
  }
  detail::sse_output w(out);
  if (event.type != "message" && !event.type.empty()) {
    w.field("event", event.type);
  }
  if (!event.id.empty()) {
    w.field("id", event.id);
  }
  if (event.retry.has_value()) {
    array<char, 20> digits{};
    std::size_t at = digits.size();
    std::uint64_t n = event.retry->as_millis();
    do {
      --at;
      digits[at] = static_cast<char>('0' + n % 10);
      n /= 10;
    } while (n != 0);
    w.field("retry", string_view(digits.as_span().subspan(at)));
  }
  string_view rest = event.data;
  for (;;) {
    const std::size_t n = rest.find_first_of("\r\n");
    if (n == string_view::npos) {
      w.field("data", rest);
      break;
    }
    w.field("data", rest.substr(0, n));
    rest = rest.substr(rest.substr(n, 2) == "\r\n" ? n + 2 : n + 1);
  }
  w.put("\n");
  return w.bytes();
}

} // namespace reloco
