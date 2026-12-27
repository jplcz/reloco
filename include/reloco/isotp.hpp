// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file isotp.hpp
 * @brief CAN frames, and messages of up to 4095 bytes over them: ISO-TP (ISO 15765-2), which vehicle diagnostics (UDS,
 * OBD) and many others use.
 *
 * @code
 * reloco::isotp_options options;
 * options.send_id = 0x7E0;
 * options.receive_id = 0x7E8;
 * reloco::isotp_link<512> link(options);                   // messages of up to 512 bytes, one at a time each way
 *
 * (void)link.send(request);                                // busy while the last one is not done
 *
 * while (auto f = link.transmit(now)) can_send(*f);        // whenever the bus can take a frame
 *
 * auto got = link.receive(frame, now);                     // each frame that came; those with other ids are ignored
 * if (got && got->has_value()) use(**got);                 // a whole message, valid until the next call
 *
 * sleep_until(link.next_timeout());                        // or until a frame comes; then transmit again
 * @endcode
 *
 * It does no I/O and has no clock, so it works in an interrupt handler, under any system, and in tests; all memory is
 * in the object. Classic CAN, with 8 bytes in a frame, and "normal" addressing, where the id says it all.
 *
 * - The other end says how fast a long message may come (`block_size`, `separation`), and this side tells it the same.
 * - `status` says how the last message that was sent ended: `busy` while it goes on; `timed_out` if the other end does
 *   not answer, `message_too_large` if it has no room, `protocol_error` if it says nonsense.
 * - That the frames are out does not mean that the other end has understood them; the protocol above has answers.
 */

#include "array.hpp"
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

namespace reloco {

/** @brief A classic CAN frame. */
struct can_frame {
  std::uint32_t id{0};  ///< 11 bits, or 29 if `extended`.
  bool extended{false}; ///< The id has 29 bits.
  bool remote{false};   ///< Asks for the data with this id, and has none.
  std::uint8_t size{0}; ///< 0 to 8.
  array<std::byte, 8> data{};

  [[nodiscard]] span<const std::byte> bytes() const noexcept RELOCO_LIFETIMEBOUND {
    return data.as_span().first(std::min<std::size_t>(size, data.size()));
  }
};

struct isotp_options {
  std::uint32_t send_id{0};
  std::uint32_t receive_id{0};
  bool extended{false};                          ///< Both ids have 29 bits.
  std::uint8_t block_size{0};                    ///< We say "go on" after so many frames; 0: only once.
  duration separation{};                         ///< The other end leaves so much time between two: up to 127 ms.
  optional<std::byte> padding{std::byte{0xCC}};  ///< Frames always have 8 bytes; nothing: only as many as needed.
  duration timeout{duration::from_millis(1000)}; ///< For the other end to go on, or to say that we may.
};

/** @brief One end of a conversation of two; see the file comment. @p MaxMessage is for each way. */
template <std::size_t MaxMessage = 256> class isotp_link {
  static_assert(MaxMessage >= 7 && MaxMessage <= 4095, "isotp_link: a message has at most 4095 bytes");

public:
  explicit isotp_link(const isotp_options &options) noexcept : options_(options) {}

  /** @brief Forgets both messages, for a new conversation. */
  void reset() noexcept {
    out_state_ = out_state::idle;
    outcome_ = {};
    in_wanted_ = 0;
    reply_ = reply::none;
  }

  /** @brief Takes @p message to be sent. `busy` while the last one is not done, `message_too_large`,
   * `invalid_argument` if it is empty. */
  [[nodiscard]] result<void> send(span<const std::byte> message) noexcept {
    if (sending()) {
      return reloco::unexpected(error::busy);
    }
    if (message.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (message.size() > MaxMessage) {
      return reloco::unexpected(error::message_too_large);
    }
    out_.as_span().first(message.size()).copy_from(message);
    out_size_ = message.size();
    out_at_ = 0;
    outcome_ = {};
    out_state_ = out_state::first;
    return {};
  }
  /** @brief How the last `send` ended; `busy` if it has not. */
  [[nodiscard]] result<void> status() const noexcept {
    return sending() ? result<void>(reloco::unexpected(error::busy)) : outcome_;
  }

  /** @brief The next frame for the bus, if there is one now. Notices what took too long. */
  [[nodiscard]] optional<can_frame> transmit(instant now) noexcept {
    if (in_wanted_ != 0 && now >= in_due_) {
      in_wanted_ = 0; // the rest will not come
    }
    if (reply_ != reply::none) {
      return flow_control(now);
    }
    switch (out_state_) {
    case out_state::first:
      return begin(now);
    case out_state::waiting:
      if (now >= out_due_) {
        end(reloco::unexpected(error::timed_out));
      }
      return nullopt;
    case out_state::going:
      return now >= out_due_ ? optional<can_frame>(consecutive(now)) : optional<can_frame>();
    default:
      return nullopt;
    }
  }

  /**
   * @brief Takes a frame that came; the message, if it was the last one of it. `bad_message` for a frame that is none
   * of ISO-TP, `protocol_error` if one is missing: then the message is lost, and the next begins anew.
   */
  [[nodiscard]] result<optional<span<const std::byte>>> receive(const can_frame &frame,
                                                                instant now) noexcept RELOCO_LIFETIMEBOUND {
    using none = optional<span<const std::byte>>;
    if (frame.id != options_.receive_id || frame.extended != options_.extended || frame.remote) {
      return none();
    }
    const span<const std::byte> data = frame.bytes();
    if (data.empty()) {
      return reloco::unexpected(error::bad_message);
    }
    const auto head = std::to_integer<unsigned>(data[0]);
    switch (head >> 4U) {
    case 0: {
      const std::size_t size = head & 0x0FU;
      if (size == 0 || size > data.size() - 1) {
        return reloco::unexpected(error::bad_message);
      }
      in_wanted_ = 0; // a new message ends an old one that was not complete
      in_.as_span().first(size).copy_from(data.subspan(1, size));
      return none(span<const std::byte>(in_.as_span().first(size)));
    }
    case 1: {
      if (data.size() != 8) {
        return reloco::unexpected(error::bad_message);
      }
      const std::size_t size = std::size_t{head & 0x0FU} << 8U | std::to_integer<std::size_t>(data[1]);
      in_wanted_ = 0;
      if (size < 8) {
        return reloco::unexpected(error::bad_message);
      }
      if (size > MaxMessage) {
        reply_ = reply::overflow;
        return none();
      }
      in_.as_span().first(6).copy_from(data.subspan(2));
      in_at_ = 6;
      in_wanted_ = size;
      in_number_ = 1;
      in_block_ = 0;
      in_due_ = now + options_.timeout;
      reply_ = reply::go_on;
      return none();
    }
    case 2:
      return next_part(head & 0x0FU, data.subspan(1), now);
    case 3:
      flow(head & 0x0FU, data, now);
      return none();
    default:
      return reloco::unexpected(error::bad_message);
    }
  }

  /** @brief When `transmit` should be called at the latest; nothing: only after `send` or `receive`. */
  [[nodiscard]] optional<instant> next_timeout() const noexcept {
    optional<instant> out;
    if (out_state_ == out_state::waiting || out_state_ == out_state::going) {
      out = out_due_;
    }
    if (in_wanted_ != 0 && (!out.has_value() || in_due_ < *out)) {
      out = in_due_;
    }
    return out;
  }

private:
  enum class out_state : std::uint8_t { idle, first, waiting, going };
  enum class reply : std::uint8_t { none, go_on, overflow };

  [[nodiscard]] bool sending() const noexcept { return out_state_ != out_state::idle; }
  void end(result<void> how) noexcept {
    out_state_ = out_state::idle;
    outcome_ = std::move(how);
  }

  [[nodiscard]] static can_frame make(const isotp_options &o, span<const std::byte> head,
                                      span<const std::byte> rest) noexcept {
    can_frame f;
    f.id = o.send_id;
    f.extended = o.extended;
    const span<std::byte> to = f.data.as_span();
    to.first(head.size()).copy_from(head);
    to.subspan(head.size(), rest.size()).copy_from(rest);
    std::size_t size = head.size() + rest.size();
    if (o.padding.has_value()) {
      to.subspan(size).fill(*o.padding);
      size = 8;
    }
    f.size = static_cast<std::uint8_t>(size);
    return f;
  }
  [[nodiscard]] can_frame begin(instant now) noexcept {
    const span<const std::byte> all = out_.as_span().first(out_size_);
    if (out_size_ <= 7) {
      const array<std::byte, 1> head{static_cast<std::byte>(out_size_)};
      const can_frame f = make(options_, head.as_span(), all);
      end({});
      return f;
    }
    const array<std::byte, 2> head{static_cast<std::byte>(0x10U | out_size_ >> 8U),
                                   static_cast<std::byte>(out_size_ & 0xFFU)};
    const can_frame f = make(options_, head.as_span(), all.first(6));
    out_at_ = 6;
    out_number_ = 1;
    out_state_ = out_state::waiting;
    out_due_ = now + options_.timeout;
    return f;
  }
  [[nodiscard]] can_frame consecutive(instant now) noexcept {
    const std::size_t n = std::min<std::size_t>(7, out_size_ - out_at_);
    const array<std::byte, 1> head{static_cast<std::byte>(0x20U | out_number_)};
    const can_frame f = make(options_, head.as_span(), out_.as_span().subspan(out_at_, n));
    out_at_ += n;
    out_number_ = (out_number_ + 1U) & 0x0FU;
    if (out_at_ == out_size_) {
      end({});
    } else if (out_left_ == 1) { // the last one of a block
      out_state_ = out_state::waiting;
      out_due_ = now + options_.timeout;
    } else {
      out_left_ -= out_left_ != 0 ? 1U : 0U;
      out_due_ = now + out_pause_;
    }
    return f;
  }
  [[nodiscard]] can_frame flow_control(instant now) noexcept {
    const bool good = reply_ == reply::go_on;
    reply_ = reply::none;
    if (good) {
      in_due_ = now + options_.timeout;
    }
    const array<std::byte, 3> head{good ? std::byte{0x30} : std::byte{0x32},
                                   static_cast<std::byte>(options_.block_size), encode(options_.separation)};
    return make(options_, head.as_span(), {});
  }

  /** @brief The other end's word on what we send. */
  void flow(unsigned what, span<const std::byte> data, instant now) noexcept {
    if (out_state_ != out_state::waiting) {
      return; // about something that is over
    }
    if (what == 0 && data.size() >= 3) {
      out_left_ = std::to_integer<unsigned>(data[1]);
      out_pause_ = decode(std::to_integer<unsigned>(data[2]));
      out_state_ = out_state::going;
      out_due_ = now;
    } else if (what == 1) { // wait
      out_due_ = now + options_.timeout;
    } else {
      end(reloco::unexpected(what == 2 ? error::message_too_large : error::protocol_error));
    }
  }
  [[nodiscard]] result<optional<span<const std::byte>>> next_part(unsigned number, span<const std::byte> data,
                                                                  instant now) noexcept RELOCO_LIFETIMEBOUND {
    using none = optional<span<const std::byte>>;
    if (in_wanted_ == 0) {
      return none(); // of a message that we did not take
    }
    const std::size_t n = std::min<std::size_t>(7, in_wanted_ - in_at_);
    if (number != in_number_ || data.size() < n || now >= in_due_) {
      in_wanted_ = 0;
      return reloco::unexpected(error::protocol_error);
    }
    in_.as_span().subspan(in_at_, n).copy_from(data.first(n));
    in_at_ += n;
    in_number_ = (in_number_ + 1U) & 0x0FU;
    in_due_ = now + options_.timeout;
    if (in_at_ == in_wanted_) {
      in_wanted_ = 0;
      return none(span<const std::byte>(in_.as_span().first(in_at_)));
    }
    ++in_block_;
    if (options_.block_size != 0 && in_block_ == options_.block_size) {
      in_block_ = 0;
      reply_ = reply::go_on;
    }
    return none();
  }

  /** @brief 0 to 127 ms, or 0xF1 to 0xF9: 100 to 900 us. */
  [[nodiscard]] static std::byte encode(duration d) noexcept {
    const std::uint64_t us = (d.as_nanos() + 999U) / 1000U;
    if (us != 0 && us <= 900) {
      return static_cast<std::byte>(0xF0U + (us + 99U) / 100U);
    }
    return static_cast<std::byte>(std::min<std::uint64_t>((us + 999U) / 1000U, 127));
  }
  [[nodiscard]] static duration decode(unsigned v) noexcept {
    if (v > 0xF0 && v <= 0xF9) {
      return duration::from_micros((v - 0xF0U) * 100U);
    }
    return duration::from_millis(std::min(v, 127U)); // what is reserved means the longest
  }

  isotp_options options_;

  array<std::byte, MaxMessage> out_{};
  std::size_t out_size_{0};
  std::size_t out_at_{0};
  unsigned out_number_{0};
  unsigned out_left_{0}; // frames until the other end speaks; 0: it will not
  duration out_pause_{};
  instant out_due_{};
  out_state out_state_{out_state::idle};
  result<void> outcome_{};

  array<std::byte, MaxMessage> in_{};
  std::size_t in_wanted_{0}; // the size of the message; 0: none has begun
  std::size_t in_at_{0};
  unsigned in_number_{0};
  unsigned in_block_{0};
  instant in_due_{};
  reply reply_{reply::none};
};

} // namespace reloco
