// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file serial_link.hpp
 * @brief Packets over a serial line that loses and damages bytes, each delivered once and in order, both ways.
 *
 * @code
 * reloco::serial_link<128> link(boot_id, reloco::duration::from_millis(50));   // the same on the other end
 *
 * (void)link.send(packet);                                          // up to 4 on their way, then try_again
 *
 * reloco::array<std::byte, link.max_frame> wire;                    // whenever the line can take more
 * while (auto n = link.transmit(wire.as_span(), now)) uart_write(wire.as_span().first(n));
 *
 * for (auto left = received; !left.empty();) {                      // whatever the line gave
 *   const auto got = link.receive(left, now);
 *   left = left.subspan(got.consumed);
 *   if (got.restarted) forget_what_the_peer_knew();
 *   if (got.packet.has_value()) use(*got.packet);                   // valid until the next call
 * }
 * sleep_until(link.next_timeout());                                 // or until the line or the program has something
 * @endcode
 *
 * It does no I/O and has no clock, so it works in an interrupt handler, under any system, and in tests. All memory is
 * in the object: `Window` packets that wait for the other end to have them, and one that is being received.
 *
 * - Frames are those of `cobs.hpp`: COBS with a CRC. Each says which packet came last from the other end; what is
 *   missing is sent again, at once if a later packet shows the gap, or else after `timeout`, which doubles up to 16
 *   times that while nothing comes back. It has to be longer than a full window, and the answer to it, take on the
 * line.
 * - The ends greet each other first; `send` may be used before. When one end restarts, the other notices from the
 *   greeting, gives `restarted`, and drops what it had not delivered: it cannot know which of it the peer still had.
 *   `boot_id` helps with that if it differs from one start to the next: a random number, or a count of them.
 * - It goes on trying for ever. `attempts` says how often it did in vain: a program that wants to give up looks at it.
 * - The line has to keep the order of what it does deliver, as wires do. For datagrams this is the wrong protocol.
 * - It is not for enemies: a CRC finds damage, not forgery. Put `aead.hpp` inside the packets for that.
 */

#include "array.hpp"
#include "cobs.hpp"
#include "crc.hpp"
#include "detail/assert.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief What `serial_link::receive` made of its input. */
struct RELOCO_POINTER link_part {
  std::size_t consumed{0}; ///< The bytes of the input that are done with.
  optional<span<const std::byte>> packet{};
  bool restarted{false}; ///< The other end lost all it knew; packets not yet delivered are gone.
};

/** @brief One end of a reliable link; see the file comment. @p MaxPacket and @p Crc are the same on both ends. */
template <std::size_t MaxPacket = 128, std::size_t Window = 4, typename Crc = crc32> class serial_link {
  static_assert(MaxPacket != 0 && Window != 0 && Window <= 64, "serial_link: Window is 1 to 64");

  static constexpr std::size_t head_size = 3;     // kind, number, the number wanted next
  static constexpr std::size_t greeting_size = 9; // kind, two ids
  static constexpr std::size_t body_size =
      MaxPacket + head_size > greeting_size ? MaxPacket + head_size : greeting_size;

public:
  static constexpr std::size_t max_packet = MaxPacket;
  /** @brief The room `transmit` needs. */
  static constexpr std::size_t max_frame = frame_bound<Crc>(body_size);

  explicit serial_link(std::uint32_t boot_id, duration timeout) noexcept : timeout_(timeout), id_(boot_id) {
    RELOCO_ASSERT(!timeout.is_zero(), "serial_link: a timeout is needed");
  }
  serial_link(const serial_link &) = delete;
  serial_link &operator=(const serial_link &) = delete;

  /** @brief Takes a copy of @p packet, which `transmit` sends. `try_again` while `Window` packets are on their way;
   * `message_too_large`. */
  [[nodiscard]] result<void> send(span<const std::byte> packet) noexcept {
    if (packet.size() > MaxPacket) {
      return reloco::unexpected(error::message_too_large);
    }
    if (count_ == Window) {
      return reloco::unexpected(error::try_again);
    }
    slot &s = slots_[(first_ + count_) % Window];
    s.size = packet.size();
    s.bytes.as_span().first(packet.size()).copy_from(packet);
    ++count_;
    return {};
  }

  /** @brief Writes the next frame to send into @p out, which has `max_frame` bytes; its size, 0 if there is none now.
   * Call it again until it gives 0, whenever something was sent or received and at `next_timeout`. */
  [[nodiscard]] std::size_t transmit(span<std::byte> out, instant now) noexcept {
    RELOCO_ASSERT(out.size() >= max_frame, "serial_link: transmit needs max_frame bytes");
    if (!connected_) {
      if (begun_ && now < deadline_) {
        return 0;
      }
      wait_from(now);
      attempts_ += begun_ ? 1U : 0U;
      begun_ = true;
      return greet(out, kind::hello);
    }
    if (welcome_due_) {
      welcome_due_ = false;
      return greet(out, kind::welcome);
    }
    if (gap_due_) {
      gap_due_ = false;
      ack_due_ = false;
      return write(out, kind::gap, 0, {});
    }
    if (on_their_way() != 0 && now >= deadline_) {
      next_ = base_;
      ++attempts_;
      wait_from(now);
    }
    if (const std::size_t at = distance(base_, next_); at < count_) {
      if (at == 0) {
        wait_from(now);
      }
      const std::uint8_t number = next_;
      ++next_;
      if (at == on_their_way()) {
        sent_ = next_;
      }
      ack_due_ = false;
      const slot &s = slots_[(first_ + at) % Window];
      return write(out, kind::data, number, s.bytes.as_span().first(s.size));
    }
    if (ack_due_) {
      ack_due_ = false;
      return write(out, kind::ack, 0, {});
    }
    return 0;
  }

  /** @brief Looks at @p in up to the end of a packet, or all of it. The packet is a view into the link, until the next
   * call. */
  [[nodiscard]] link_part receive(span<const std::byte> in, instant now) noexcept RELOCO_LIFETIMEBOUND {
    link_part out;
    while (out.consumed < in.size()) {
      const frame_part part = frames_.next(in.subspan(out.consumed), storage_.as_span());
      const std::size_t size = part.packet.has_value() ? part.packet->size() : 0; // it is at the start of the storage
      out.consumed += part.consumed;
      if (size == 0) {
        continue;
      }
      const outcome o = take(size, now);
      if (o == outcome::packet) {
        out.packet = span<const std::byte>(storage_.as_span().first(size)).subspan(head_size);
        break;
      }
      if (o == outcome::restarted) {
        out.restarted = true;
        break;
      }
    }
    return out;
  }

  /** @brief When to call `transmit` again if nothing else happens; nothing if there is nothing to wait for. */
  [[nodiscard]] optional<instant> next_timeout() const noexcept {
    if (connected_ ? on_their_way() != 0 : begun_) {
      return deadline_;
    }
    return nullopt;
  }

  /** @brief The other end has answered. */
  [[nodiscard]] bool connected() const noexcept { return connected_; }
  /** @brief How many more packets `send` takes. */
  [[nodiscard]] std::size_t room() const noexcept { return Window - count_; }
  /** @brief The other end has every packet. */
  [[nodiscard]] bool idle() const noexcept { return count_ == 0; }
  /** @brief How many times in a row nothing came back in time. */
  [[nodiscard]] std::size_t attempts() const noexcept { return attempts_; }
  /** @brief How many frames came damaged. */
  [[nodiscard]] std::size_t dropped() const noexcept { return frames_.dropped(); }

private:
  enum class kind : std::uint8_t { data = 0x11, ack = 0x12, gap = 0x13, hello = 0x14, welcome = 0x15 };
  enum class outcome : std::uint8_t { nothing, packet, restarted };
  struct slot {
    std::size_t size{0};
    array<std::byte, MaxPacket> bytes{};
  };

  [[nodiscard]] static std::size_t distance(std::uint8_t from, std::uint8_t to) noexcept {
    return static_cast<std::uint8_t>(to - from);
  }
  /** @brief Packets that were sent and not acknowledged. */
  [[nodiscard]] std::size_t on_their_way() const noexcept { return distance(base_, sent_); }

  void wait_from(instant now) noexcept {
    deadline_ = now.saturating_add(timeout_.saturating_mul(1U << (attempts_ < 4 ? attempts_ : 4U)));
  }

  [[nodiscard]] static std::size_t encode(span<std::byte> out, span<const std::byte> head,
                                          span<const std::byte> packet) noexcept {
    const auto size = write_frame<Crc>(head, packet, out);
    RELOCO_ASSERT(size.has_value(), "serial_link: max_frame is too small");
    return *size;
  }
  [[nodiscard]] std::size_t write(span<std::byte> out, kind k, std::uint8_t number,
                                  span<const std::byte> packet) const noexcept {
    const array<std::byte, head_size> head{static_cast<std::byte>(k), std::byte{number}, std::byte{wanted_}};
    return encode(out, head.as_span(), packet);
  }
  [[nodiscard]] std::size_t greet(span<std::byte> out, kind k) const noexcept {
    array<std::byte, greeting_size> head{static_cast<std::byte>(k)};
    const std::uint64_t ids = std::uint64_t{peer_} << 32U | id_;
    for (std::size_t i = 0; i < 8; ++i) {
      head[i + 1U] = static_cast<std::byte>(ids >> (8U * i) & 0xFFU);
    }
    return encode(out, head.as_span(), {});
  }
  [[nodiscard]] static std::uint32_t id_at(span<const std::byte> frame, std::size_t at) noexcept {
    std::uint32_t out = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      out |= std::to_integer<std::uint32_t>(frame[at + i]) << (8U * i);
    }
    return out;
  }

  /** @brief Both ends number their packets from 0 again. */
  void begin(std::uint32_t peer) noexcept {
    connected_ = true;
    peer_ = peer;
    heard_ = false;
    base_ = 0;
    next_ = 0;
    sent_ = 0;
    wanted_ = 0;
    attempts_ = 0;
    ack_due_ = false;
    gap_due_ = false;
    gap_told_ = false;
  }
  void forget_packets() noexcept {
    first_ = 0;
    count_ = 0;
  }

  /** @brief Deals with the frame in the first @p size bytes of the storage. */
  [[nodiscard]] outcome take(std::size_t size, instant now) noexcept {
    const span<const std::byte> frame = storage_.as_span().first(size);
    const auto k = static_cast<kind>(frame[0]);
    const bool whole = size >= head_size;
    const std::uint8_t number = whole ? std::to_integer<std::uint8_t>(frame[1]) : std::uint8_t{0};
    const std::uint8_t acknowledged = whole ? std::to_integer<std::uint8_t>(frame[2]) : std::uint8_t{0};
    if (k == kind::hello || k == kind::welcome) {
      if (size != greeting_size) {
        return outcome::nothing;
      }
      const std::uint32_t from = id_at(frame, 1);
      const std::uint32_t to = id_at(frame, 5);
      return greeted(k, from, to);
    }
    if (!connected_ || !whole || (k != kind::data && k != kind::ack && k != kind::gap)) {
      return outcome::nothing;
    }
    heard_ = true;
    const std::size_t arrived = distance(base_, acknowledged);
    if (arrived > on_their_way()) { // it has packets that were never sent: we are not talking about the same ones
      connected_ = false;
      begun_ = false;
      attempts_ = 0;
      forget_packets();
      return outcome::restarted;
    }
    if (arrived != 0) {
      const bool behind = distance(base_, next_) < arrived;
      base_ = static_cast<std::uint8_t>(base_ + arrived);
      next_ = behind ? base_ : next_;
      first_ = (first_ + arrived) % Window;
      count_ -= arrived;
      attempts_ = 0;
      wait_from(now);
    }
    if (k == kind::gap) {
      next_ = base_;
    }
    if (k != kind::data) {
      return outcome::nothing;
    }
    const std::size_t ahead = distance(wanted_, number);
    if (ahead == 0) {
      ++wanted_;
      ack_due_ = true;
      gap_told_ = false;
      return outcome::packet;
    }
    if (ahead >= 128) { // one that came before: the answer to it was lost
      ack_due_ = true;
    } else if (!gap_told_) {
      gap_told_ = true;
      gap_due_ = true;
    }
    return outcome::nothing;
  }

  [[nodiscard]] outcome greeted(kind k, std::uint32_t from, std::uint32_t to) noexcept {
    if (k == kind::welcome) {
      if (!connected_ && to == id_) {
        begin(from);
      }
      return outcome::nothing;
    }
    welcome_due_ = true;
    // An end greets only before anything else. After it sent something else, or with another id, it is a new one.
    if (connected_ && from == peer_ && !heard_) {
      return outcome::nothing; // the answer to its greeting was lost
    }
    const bool restarted = connected_;
    if (restarted) {
      forget_packets();
    }
    begin(from);
    return restarted ? outcome::restarted : outcome::nothing;
  }

  array<slot, Window> slots_{};
  array<std::byte, body_size + sizeof(typename Crc::value_type)> storage_{};
  detail::frame_scanner<Crc> frames_{};
  duration timeout_;
  instant deadline_{};
  std::size_t first_{0}; // the slot of packet base_
  std::size_t count_{0};
  std::size_t attempts_{0};
  std::uint32_t id_;
  std::uint32_t peer_{0};
  std::uint8_t base_{0};   // the oldest packet that the other end may not have
  std::uint8_t next_{0};   // the next to send
  std::uint8_t sent_{0};   // after the last that was ever sent
  std::uint8_t wanted_{0}; // the next to receive
  bool connected_{false};
  bool begun_{false};
  bool heard_{false}; // something other than greetings came from this peer
  bool welcome_due_{false};
  bool ack_due_{false};
  bool gap_due_{false};
  bool gap_told_{false};
};

} // namespace reloco
