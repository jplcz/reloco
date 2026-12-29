// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lin.hpp
 * @brief LIN, the slow and cheap bus for switches, mirrors and sensors in vehicles (ISO 17987, LIN 2.x): both the
 * commander, or master, and the responders, or slaves. No I/O and no clock.
 *
 * @code
 * reloco::lin::node node;                                   // on every member of the bus
 *
 * // a break came: a zero byte with a framing error, or what the UART says of it
 * (void)node.on_break();                                    // timed_out if the last response was not complete
 *
 * // each byte that came, also those that this one has sent itself, as there is only one wire
 * const auto e = node.push(byte);                           // result<lin::event>
 * if (e && e->what == lin::event::header && e->id == 0x12)
 *   uart_write(node.publish(my_state));                     // up to 8 bytes; and the checksum
 * if (e && e->what == lin::event::header && e->id == 0x20)
 *   node.expect(4);                                         // somebody else answers
 * if (e && e->what == lin::event::received) use(e->id, e->data);
 *
 * // the commander also begins each frame, when its table says so
 * constexpr reloco::array<lin::slot, 2> table{{{0x12, duration::from_millis(10)}, {0x20, duration::from_millis(20)}}};
 * lin::schedule plan(table.as_span());
 * if (auto id = plan.due(now)) { uart_break(); uart_write(lin::header_of(*id).as_span()); }
 * @endcode
 *
 * - The commander sees its own header come back, and then acts as the others do.
 * - `push` compares what comes back with what was sent: `io_error` if it is not the same. Then stop sending: two talk
 *   at once, or the wire is broken.
 * - The checksum covers the id as well (`enhanced`), except for the diagnostic frames 0x3C and 0x3D, and with nodes of
 *   LIN 1.x (`classic`).
 * - Leave a slot at least `frame_time`, and a little more for the clock of the commander.
 */

#include "array.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::lin {

inline constexpr std::byte sync{0x55};
inline constexpr std::uint8_t command_id = 0x3C; ///< A diagnostic request, of 8 bytes.
inline constexpr std::uint8_t answer_id = 0x3D;  ///< The answer to it.

/** @brief An id, 0 to 63, with its two parity bits, as it goes over the wire. */
[[nodiscard]] constexpr std::byte protect(std::uint8_t id) noexcept {
  const unsigned v = id & 0x3FU;
  const unsigned even = (v ^ v >> 1U ^ v >> 2U ^ v >> 4U) & 1U;
  const unsigned odd = ~(v >> 1U ^ v >> 3U ^ v >> 4U ^ v >> 5U) & 1U;
  return static_cast<std::byte>(v | even << 6U | odd << 7U);
}
/** @brief The id in a byte from the wire; none if its parity is wrong. */
[[nodiscard]] constexpr optional<std::uint8_t> id_of(std::byte wire) noexcept {
  const auto id = static_cast<std::uint8_t>(std::to_integer<unsigned>(wire) & 0x3FU);
  return protect(id) == wire ? optional<std::uint8_t>(id) : optional<std::uint8_t>();
}

enum class checksum_kind : std::uint8_t { enhanced, classic };

/** @brief The last byte of a response. */
[[nodiscard]] constexpr std::byte checksum(std::uint8_t id, span<const std::byte> data,
                                           checksum_kind kind = checksum_kind::enhanced) noexcept {
  unsigned sum =
      kind == checksum_kind::classic || (id & 0x3FU) >= command_id ? 0U : std::to_integer<unsigned>(protect(id));
  for (const std::byte b : data) {
    sum += std::to_integer<unsigned>(b);
    sum -= sum > 0xFFU ? 0xFFU : 0U; // the carry is added
  }
  return static_cast<std::byte>(~sum & 0xFFU);
}

/** @brief What the commander sends after a break. */
[[nodiscard]] constexpr array<std::byte, 2> header_of(std::uint8_t id) noexcept { return {sync, protect(id)}; }

/** @brief How long a frame with @p size bytes may take, from the break to the end. */
[[nodiscard]] constexpr duration frame_time(std::size_t size, std::uint32_t bits_per_second) noexcept {
  // 34 bits for the header and 10 for each byte, and 40 % more for slow nodes
  const std::uint64_t tenths = (34U + 10U * (std::uint64_t{size} + 1U)) * 14U;
  return duration::from_nanos(tenths * 100'000'000U / (bits_per_second == 0 ? 1U : bits_per_second));
}

/** @brief What a byte meant. */
struct RELOCO_POINTER event {
  enum kind : std::uint8_t {
    nothing,
    header,   ///< The id was sent: `publish`, `expect`, or nothing if it does not matter here.
    sent,     ///< What `publish` gave came back whole.
    received, ///< `data` has what `expect` waited for.
  };
  kind what{nothing};
  std::uint8_t id{0};
  span<const std::byte> data{};
};

/** @brief One member of the bus; see the file comment. */
class node {
public:
  /** @brief A frame begins. `timed_out` if the last response was expected, but did not come whole. */
  [[nodiscard]] result<void> on_break() noexcept {
    const bool missing = state_ == state::receiving || state_ == state::sending;
    state_ = state::begun;
    return missing ? result<void>(reloco::unexpected(error::timed_out)) : result<void>();
  }

  /**
   * @brief Takes a byte. After a failure, what follows is ignored until the next break: `protocol_error` for a wrong
   * header, `bad_message` for a wrong checksum, `io_error` if something else came back than what was sent.
   */
  [[nodiscard]] result<event> push(std::byte b) noexcept RELOCO_LIFETIMEBOUND {
    switch (state_) {
    case state::begun:
      state_ = b == lin::sync ? state::id : state::idle;
      return b == lin::sync ? result<event>(event{}) : reloco::unexpected(error::protocol_error);
    case state::id: {
      state_ = state::idle;
      const auto id = id_of(b);
      if (!id) {
        return reloco::unexpected(error::protocol_error);
      }
      id_ = *id;
      state_ = state::asked;
      return event{event::header, id_, {}};
    }
    case state::sending:
      if (b != buffer_[at_]) {
        state_ = state::idle;
        return reloco::unexpected(error::io_error);
      }
      if (++at_ <= size_) {
        return event{};
      }
      state_ = state::idle;
      return event{event::sent, id_, {}};
    case state::receiving:
      buffer_[at_] = b;
      if (++at_ <= size_) {
        return event{};
      }
      state_ = state::idle;
      if (b != checksum(id_, buffer_.as_span().first(size_), kind_)) {
        return reloco::unexpected(error::bad_message);
      }
      return event{event::received, id_, buffer_.as_span().first(size_)};
    default:
      return event{};
    }
  }

  /** @brief Answers the header that just came: these bytes are to be sent now. Empty, and nothing is sent, if there
   * was none or @p data has not 1 to 8 bytes. */
  [[nodiscard]] span<const std::byte>
  publish(span<const std::byte> data, checksum_kind kind = checksum_kind::enhanced) noexcept RELOCO_LIFETIMEBOUND {
    if (state_ != state::asked || data.empty() || data.size() > 8) {
      return {};
    }
    size_ = data.size();
    at_ = 0;
    buffer_.as_span().first(size_).copy_from(data);
    buffer_[size_] = checksum(id_, data, kind);
    state_ = state::sending;
    return buffer_.as_span().first(size_ + 1);
  }
  /** @brief Waits for the @p size bytes, 1 to 8, that another node answers the header with. False if there was none. */
  bool expect(std::size_t size, checksum_kind kind = checksum_kind::enhanced) noexcept {
    if (state_ != state::asked || size == 0 || size > 8) {
      return false;
    }
    size_ = size;
    at_ = 0;
    kind_ = kind;
    state_ = state::receiving;
    return true;
  }

private:
  enum class state : std::uint8_t { idle, begun, id, asked, sending, receiving };
  array<std::byte, 9> buffer_{};
  std::size_t size_{0};
  std::size_t at_{0};
  state state_{state::idle};
  std::uint8_t id_{0};
  checksum_kind kind_{checksum_kind::enhanced};
};

/** @brief One line in the table of the commander: the header to send, and how long until the next. */
struct slot {
  std::uint8_t id;
  duration time;
};

/** @brief Goes through a table again and again. */
class RELOCO_POINTER schedule {
public:
  explicit constexpr schedule(span<const slot> table RELOCO_LIFETIMEBOUND) noexcept : table_(table) {}

  /** @brief The id whose header is to be sent now; none if the time has not come. If it is late, the ones after it
   * are as well: no slot is made shorter. */
  [[nodiscard]] optional<std::uint8_t> due(instant now) noexcept {
    if (table_.empty() || (next_.has_value() && now < *next_)) {
      return nullopt;
    }
    const slot &s = table_[at_];
    at_ = at_ + 1 == table_.size() ? 0 : at_ + 1;
    next_ = now + s.time;
    return s.id;
  }
  /** @brief When to call `due` again; none before the first call. */
  [[nodiscard]] optional<instant> next() const noexcept { return next_; }
  /** @brief Goes on with another table when the slot that has begun is over. */
  void change(span<const slot> table RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    table_ = table;
    at_ = 0;
  }

private:
  span<const slot> table_;
  std::size_t at_{0};
  optional<instant> next_;
};

} // namespace reloco::lin
