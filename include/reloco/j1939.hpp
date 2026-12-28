// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file j1939.hpp
 * @brief SAE J1939, which trucks, tractors (ISOBUS), ships (NMEA 2000) and generators speak on CAN: parameter groups
 * with a number, a priority, a source and a destination; messages of up to 1785 bytes; and how devices get their
 * addresses.
 *
 * @code
 * reloco::j1939::node_options options;
 * options.name = my_name;                                  // unique in the world: see j1939::name
 * options.address = 0x80;                                  // the one we would like
 * reloco::j1939::node<256> node(options);                  // messages of up to 256 bytes, one at a time each way
 * node.start(now);                                         // claims the address
 *
 * reloco::j1939::header h;
 * h.pgn = 0xFEEE;                                          // engine temperatures, which go to everybody
 * (void)node.send(h, data);
 *
 * while (auto f = node.transmit(now)) can_send(*f);        // whenever the bus can take a frame
 *
 * auto got = node.receive(frame, now);                     // each frame that came
 * if (got && got->has_value()) use((*got)->pgn, (*got)->source, (*got)->data);       // valid until the next call
 *
 * sleep_until(node.next_timeout());                        // or until a frame comes; then transmit again
 * @endcode
 *
 * It does no I/O and has no clock, so it works in an interrupt handler, under any system, and in tests; all memory is
 * in the object.
 *
 * - Up to 8 bytes are one frame. More to everybody go out in frames 50 ms apart (BAM); more to one device go as fast as
 *   that one takes them (RTS and CTS). `status` says how the last long one ended.
 * - Another device with the same address and a smaller name takes the address from us. The node then looks for another
 *   one from 128 to 247, if `can_change` (as its name must say as well), or stays silent: `address` is
 *   `no_address`, and `send` fails with `not_connected`.
 * - `request` asks others for a group. The node answers those for our own address claim, and gives you the rest: a
 *   message with `pgn_request`, whose data `requested` reads.
 * - The claims of others are given to you as well, so that you can keep a list of who is where.
 * - One long message is received at a time from one device, and one to everybody.
 */

#include "array.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "isotp.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::j1939 {

inline constexpr std::uint8_t everybody = 255;
inline constexpr std::uint8_t no_address = 254;

inline constexpr std::uint32_t pgn_acknowledgment = 0xE800;
inline constexpr std::uint32_t pgn_request = 0xEA00;
inline constexpr std::uint32_t pgn_transport_data = 0xEB00;
inline constexpr std::uint32_t pgn_transport = 0xEC00;
inline constexpr std::uint32_t pgn_address_claim = 0xEE00;

/** @brief What the 29 bits of a frame's id say. */
struct header {
  std::uint32_t pgn{0};                ///< 18 bits. If its second byte is below 240, the last one is 0.
  std::uint8_t priority{6};            ///< 0, the most urgent, to 7.
  std::uint8_t source{0};              ///< Set by `node`.
  std::uint8_t destination{everybody}; ///< Of groups below 240 only: the others are for everybody.

  friend constexpr bool operator==(const header &a, const header &b) noexcept {
    return a.pgn == b.pgn && a.priority == b.priority && a.source == b.source && a.destination == b.destination;
  }
  friend constexpr bool operator!=(const header &a, const header &b) noexcept { return !(a == b); }
};

/** @brief Whether a group is sent to one device (or `everybody`), and not always to all. */
[[nodiscard]] constexpr bool has_destination(std::uint32_t pgn) noexcept { return (pgn >> 8U & 0xFFU) < 240; }

/** @brief The id of the frame. `invalid_argument` if there is no such group, or it cannot go to one device. */
[[nodiscard]] inline result<std::uint32_t> make_id(const header &h) noexcept {
  const bool one = has_destination(h.pgn);
  if (h.pgn > 0x3FFFF || h.priority > 7 || (one ? (h.pgn & 0xFFU) != 0 : h.destination != everybody)) {
    return reloco::unexpected(error::invalid_argument);
  }
  return std::uint32_t{h.priority} << 26U | (h.pgn | (one ? h.destination : 0U)) << 8U | h.source;
}
[[nodiscard]] constexpr header read_id(std::uint32_t id) noexcept {
  header h;
  h.priority = static_cast<std::uint8_t>(id >> 26U & 7U);
  h.source = static_cast<std::uint8_t>(id & 0xFFU);
  h.pgn = id >> 8U & 0x3FFFFU;
  if (has_destination(h.pgn)) {
    h.destination = static_cast<std::uint8_t>(h.pgn & 0xFFU);
    h.pgn &= 0x3FF00U;
  }
  return h;
}

/** @brief The 64-bit name of a device. With two that want the same address, the smaller one gets it. */
struct name {
  std::uint32_t identity{0};         ///< 21 bits: a serial number.
  std::uint16_t manufacturer{0};     ///< 11 bits, given by SAE.
  std::uint8_t ecu_instance{0};      ///< 3 bits.
  std::uint8_t function_instance{0}; ///< 5 bits.
  std::uint8_t function{0};
  std::uint8_t vehicle_system{0};  ///< 7 bits.
  std::uint8_t system_instance{0}; ///< 4 bits.
  std::uint8_t industry{0};        ///< 3 bits: 0 all, 1 road, 2 agriculture, 3 construction, 4 ships, 5 industry.
  bool can_change{false};          ///< It takes another address if it loses its own.

  [[nodiscard]] constexpr std::uint64_t value() const noexcept {
    return (std::uint64_t{identity} & 0x1FFFFFU) | (std::uint64_t{manufacturer} & 0x7FFU) << 21U |
           (std::uint64_t{ecu_instance} & 7U) << 32U | (std::uint64_t{function_instance} & 0x1FU) << 35U |
           std::uint64_t{function} << 40U | (std::uint64_t{vehicle_system} & 0x7FU) << 49U |
           (std::uint64_t{system_instance} & 0xFU) << 56U | (std::uint64_t{industry} & 7U) << 60U |
           std::uint64_t{can_change ? 1U : 0U} << 63U;
  }
  [[nodiscard]] static constexpr name of(std::uint64_t v) noexcept {
    name n;
    n.identity = static_cast<std::uint32_t>(v & 0x1FFFFFU);
    n.manufacturer = static_cast<std::uint16_t>(v >> 21U & 0x7FFU);
    n.ecu_instance = static_cast<std::uint8_t>(v >> 32U & 7U);
    n.function_instance = static_cast<std::uint8_t>(v >> 35U & 0x1FU);
    n.function = static_cast<std::uint8_t>(v >> 40U & 0xFFU);
    n.vehicle_system = static_cast<std::uint8_t>(v >> 49U & 0x7FU);
    n.system_instance = static_cast<std::uint8_t>(v >> 56U & 0xFU);
    n.industry = static_cast<std::uint8_t>(v >> 60U & 7U);
    n.can_change = (v >> 63U) != 0;
    return n;
  }
};

/** @brief A message as `node::receive` gives it. */
struct RELOCO_POINTER message {
  std::uint32_t pgn{0};
  std::uint8_t priority{6};
  std::uint8_t source{0};
  std::uint8_t destination{everybody};
  span<const std::byte> data{};
};

namespace detail {
[[nodiscard]] inline std::uint32_t read_pgn(span<const std::byte> three) noexcept {
  return std::to_integer<std::uint32_t>(three[0]) | std::to_integer<std::uint32_t>(three[1]) << 8U |
         std::to_integer<std::uint32_t>(three[2]) << 16U;
}
inline void write_pgn(span<std::byte> three, std::uint32_t pgn) noexcept {
  for (std::size_t i = 0; i < 3; ++i) {
    three[i] = static_cast<std::byte>(pgn >> (8U * i) & 0xFFU);
  }
}
} // namespace detail

/** @brief The group that a message with `pgn_request` asks for; `bad_message` if it is too short. */
[[nodiscard]] inline result<std::uint32_t> requested(span<const std::byte> data) noexcept {
  if (data.size() < 3) {
    return reloco::unexpected(error::bad_message);
  }
  return detail::read_pgn(data);
}

struct node_options {
  std::uint64_t name{0};            ///< `j1939::name::value`.
  std::uint8_t address{128};        ///< The one to claim first, up to 253.
  bool can_change{false};           ///< Take another one if a device with a smaller name has it.
  std::uint8_t packets_at_once{16}; ///< Of a long message to us, before we say "go on".
};

/** @brief One device on the bus; see the file comment. @p MaxMessage is for each way. */
template <std::size_t MaxMessage = 256> class node {
  static_assert(MaxMessage >= 9 && MaxMessage <= 1785, "j1939::node: a message has at most 1785 bytes");

public:
  explicit node(const node_options &options) noexcept : options_(options) {
    if (options_.address > 253) {
      options_.address = 128;
    }
  }

  /** @brief Claims the address, also anew after it was lost. What is sent before it is ours waits. */
  void start(instant now) noexcept {
    for (std::uint64_t &w : used_) {
      w = 0;
    }
    drop_all(error::not_connected);
    claim(options_.address, now);
  }
  /** @brief Our address, once we have one; else `no_address`. */
  [[nodiscard]] std::uint8_t address() const noexcept { return state_ == state::ready ? address_ : no_address; }

  /**
   * @brief Takes a message to be sent; `h.source` is set by the node. `busy` while the last short or long one is not
   * out, `message_too_large`, `invalid_argument` for what cannot be sent, `not_connected` before `start` or if we have
   * lost the address.
   */
  [[nodiscard]] result<void> send(const header &h, span<const std::byte> data) noexcept {
    if (state_ == state::stopped || state_ == state::silent) {
      return reloco::unexpected(error::not_connected);
    }
    if (h.destination == no_address || (h.destination != everybody && h.destination == address_) || h.pgn > 0x3FFFF ||
        h.priority > 7 || (has_destination(h.pgn) && (h.pgn & 0xFFU) != 0)) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (data.size() <= 8) {
      if (const auto id = make_id(h); !id) {
        return reloco::unexpected(id.error());
      }
      if (short_waits_) {
        return reloco::unexpected(error::busy);
      }
      short_ = h;
      short_data_.as_span().first(data.size()).copy_from(data);
      short_size_ = static_cast<std::uint8_t>(data.size());
      short_waits_ = true;
      return {};
    }
    if (out_state_ != out_state::idle) {
      return reloco::unexpected(error::busy);
    }
    if (data.size() > MaxMessage) {
      return reloco::unexpected(error::message_too_large);
    }
    out_.as_span().first(data.size()).copy_from(data);
    out_size_ = static_cast<std::uint16_t>(data.size());
    out_head_ = h;
    out_next_ = 1;
    out_repeats_ = 0;
    outcome_ = {};
    out_state_ = out_state::first;
    return {};
  }
  /** @brief Asks @p from, or `everybody`, for the group @p pgn. */
  [[nodiscard]] result<void> request(std::uint32_t pgn, std::uint8_t from = everybody) noexcept {
    array<std::byte, 3> data{};
    detail::write_pgn(data.as_span(), pgn);
    header h;
    h.pgn = pgn_request;
    h.destination = from;
    return send(h, data.as_span());
  }
  /** @brief How the last message of more than 8 bytes ended; `busy` if it has not. `timed_out`, `connection_aborted` if
   * the other end did not want it, `not_connected` if we lost the address. */
  [[nodiscard]] result<void> status() const noexcept {
    return out_state_ != out_state::idle ? result<void>(reloco::unexpected(error::busy)) : outcome_;
  }

  /** @brief The next frame for the bus, if there is one now. Notices what took too long. */
  [[nodiscard]] optional<can_frame> transmit(instant now) noexcept {
    if (state_ == state::stopped) {
      return nullopt;
    }
    notice_time(now);
    if (claim_waits_ && now >= claim_due_) {
      claim_waits_ = false;
      claim_due_ = now + claim_time;
      const std::uint8_t from = state_ == state::silent ? no_address : address_;
      array<std::byte, 8> bytes{};
      for (std::size_t i = 0; i < 8; ++i) {
        bytes[i] = static_cast<std::byte>(options_.name >> (8U * i) & 0xFFU);
      }
      return frame(pgn_address_claim, 6, from, everybody, bytes.as_span());
    }
    if (state_ != state::ready) {
      return nullopt;
    }
    if (const auto r = replies_.next(); r.has_value()) {
      return frame(pgn_transport, 7, address_, r->to, r->data.as_span());
    }
    if (short_waits_) {
      short_waits_ = false;
      return frame(short_.pgn, short_.priority, address_, short_.destination, short_data_.as_span().first(short_size_));
    }
    return next_part(now);
  }

  /**
   * @brief Takes a frame that came; the message, if it was the last one of it. `bad_message` for a frame that makes no
   * sense, `protocol_error` if one is missing: then a long message is lost.
   */
  [[nodiscard]] result<optional<message>> receive(const can_frame &f, instant now) noexcept RELOCO_LIFETIMEBOUND {
    if (!f.extended || f.remote || state_ == state::stopped) {
      return optional<message>();
    }
    const header h = read_id(f.id);
    const span<const std::byte> data = f.bytes();
    if (h.source < no_address) {
      mark_used(h.source);
    }
    if (h.pgn == pgn_address_claim) {
      if (data.size() != 8) {
        return reloco::unexpected(error::bad_message);
      }
      claimed(h.source, data, now);
      return keep_short(h, data);
    }
    const bool ours = state_ == state::ready && h.destination == address_;
    if (h.destination != everybody && !ours) {
      return optional<message>();
    }
    if (h.pgn == pgn_request && data.size() >= 3 && detail::read_pgn(data) == pgn_address_claim) {
      if (!claim_waits_ && state_ != state::claiming) {
        claim_waits_ = true;
        claim_due_ = state_ == state::silent ? now + silent_delay() : now;
      }
      return optional<message>();
    }
    if (state_ == state::ready && h.source == address_) {
      return optional<message>(); // our own frames, from a controller that gives them back
    }
    if (h.pgn == pgn_transport) {
      if (data.size() != 8) {
        return reloco::unexpected(error::bad_message);
      }
      return transport(h, data, now);
    }
    if (h.pgn == pgn_transport_data) {
      return part(h.source, ours, data, now);
    }
    return keep_short(h, data);
  }

  /** @brief When `transmit` should be called at the latest; nothing: only after `send` or `receive`. */
  [[nodiscard]] optional<instant> next_timeout() const noexcept {
    optional<instant> out;
    auto at = [&out](instant t) noexcept {
      if (!out.has_value() || t < *out) {
        out = t;
      }
    };
    if (claim_waits_ || state_ == state::claiming) {
      at(claim_due_);
    }
    if (state_ == state::ready && out_state_ != out_state::idle && out_state_ != out_state::first) {
      at(out_due_);
    }
    if (in_.wanted != 0) {
      at(in_.due);
    }
    if (in_all_.wanted != 0) {
      at(in_all_.due);
    }
    return out;
  }

private:
  enum class state : std::uint8_t { stopped, claiming, ready, silent };
  enum class out_state : std::uint8_t { idle, first, waiting, going };
  // The first byte of pgn_transport.
  static constexpr std::uint8_t rts = 16;
  static constexpr std::uint8_t cts = 17;
  static constexpr std::uint8_t complete = 19;
  static constexpr std::uint8_t to_all = 32;
  static constexpr std::uint8_t abort = 255;
  // Why it was aborted.
  static constexpr std::uint8_t why_busy = 1;
  static constexpr std::uint8_t why_resources = 2;
  static constexpr std::uint8_t why_time = 3;
  static constexpr std::uint8_t why_repeats = 5;
  static constexpr std::uint8_t why_order = 7;

  static constexpr duration claim_time = duration::from_millis(250);
  static constexpr duration between_to_all = duration::from_millis(50);
  static constexpr duration t1 = duration::from_millis(750);  // between two parts
  static constexpr duration t2 = duration::from_millis(1250); // from "go on" to the first part, and back
  static constexpr duration t4 = duration::from_millis(1050); // after "wait"

  struct reply {
    std::uint8_t to{0};
    array<std::byte, 8> data{};
  };
  /** @brief What we have to say about long messages. */
  class reply_queue {
  public:
    /** @brief If there are too many to be said, the other end notices by itself. */
    void say(std::uint8_t to, std::uint8_t what, unsigned a, unsigned b, unsigned c, std::uint32_t pgn) noexcept {
      if (size_ == all_.size()) {
        return;
      }
      reply &r = all_[size_];
      r.to = to;
      r.data = {std::byte{what},
                static_cast<std::byte>(a),
                static_cast<std::byte>(b),
                static_cast<std::byte>(c),
                std::byte{0xFF},
                std::byte{0},
                std::byte{0},
                std::byte{0}};
      detail::write_pgn(r.data.as_span().subspan(5), pgn);
      ++size_;
    }
    void refuse(std::uint8_t to, std::uint8_t why, std::uint32_t pgn) noexcept { say(to, abort, why, 0xFF, 0xFF, pgn); }
    [[nodiscard]] optional<reply> next() noexcept {
      if (size_ == 0) {
        return nullopt;
      }
      const reply r = all_[0];
      for (std::size_t i = 1; i < size_; ++i) {
        all_[i - 1] = all_[i];
      }
      --size_;
      return r;
    }
    void clear() noexcept { size_ = 0; }

  private:
    array<reply, 4> all_{};
    std::size_t size_{0};
  };
  /** @brief A long message that comes in. */
  struct incoming {
    array<std::byte, MaxMessage> data{};
    std::uint32_t pgn{0};
    instant due{};
    std::uint16_t wanted{0}; // bytes; 0: there is none
    std::uint16_t next{1};   // number of a part
    std::uint8_t source{0};
    std::uint8_t at_once{255};
    std::uint8_t left{0}; // until we say "go on"
  };

  [[nodiscard]] static constexpr std::uint16_t parts_of(std::size_t size) noexcept {
    return static_cast<std::uint16_t>((size + 6) / 7);
  }
  [[nodiscard]] static can_frame frame(std::uint32_t pgn, std::uint8_t priority, std::uint8_t from, std::uint8_t to,
                                       span<const std::byte> data) noexcept {
    header h;
    h.pgn = pgn;
    h.priority = priority;
    h.source = from;
    h.destination = to;
    can_frame f;
    f.id = make_id(h).value_or(0); // checked when it was sent
    f.extended = true;
    f.size = static_cast<std::uint8_t>(data.size());
    f.data.as_span().first(data.size()).copy_from(data);
    return f;
  }
  [[nodiscard]] result<optional<message>> keep_short(const header &h,
                                                     span<const std::byte> data) noexcept RELOCO_LIFETIMEBOUND {
    in_short_.as_span().first(data.size()).copy_from(data);
    return optional<message>(message{h.pgn, h.priority, h.source, h.destination,
                                     span<const std::byte>(in_short_.as_span().first(data.size()))});
  }

  // ---- the address ----

  void mark_used(std::uint8_t a) noexcept { used_[a / 64U] |= std::uint64_t{1} << (a % 64U); }
  [[nodiscard]] bool is_used(std::uint8_t a) const noexcept { return (used_[a / 64U] >> (a % 64U) & 1U) != 0; }
  void claim(std::uint8_t a, instant now) noexcept {
    address_ = a;
    state_ = state::claiming;
    claim_waits_ = true;
    claim_due_ = now;
  }
  /** @brief Not all at once, after a request to everybody. */
  [[nodiscard]] duration silent_delay() const noexcept {
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < 8; ++i) {
      sum += options_.name >> (8U * i) & 0xFFU;
    }
    return duration::from_micros(sum % 256 * 600);
  }
  void claimed(std::uint8_t by, span<const std::byte> data, instant now) noexcept {
    std::uint64_t theirs = 0;
    for (std::size_t i = 0; i < 8; ++i) {
      theirs |= std::to_integer<std::uint64_t>(data[i]) << (8U * i);
    }
    if (by != address_ || state_ == state::silent || theirs == options_.name) {
      return;
    }
    if (options_.name < theirs) {
      claim_waits_ = true; // it is ours: say so again
      claim_due_ = now;
      return;
    }
    drop_transfers();
    if (options_.can_change) {
      for (std::uint8_t a = 128; a < 248; ++a) {
        if (!is_used(a)) {
          claim(a, now);
          return;
        }
      }
    }
    drop_all(error::not_connected);
    state_ = state::silent;
    claim_waits_ = true;
    claim_due_ = now + silent_delay();
  }
  /** @brief Those that go on under our address. */
  void drop_transfers() noexcept {
    in_.wanted = 0;
    replies_.clear();
    if (out_state_ == out_state::waiting || out_state_ == out_state::going) {
      end(reloco::unexpected(error::not_connected));
    }
  }
  void drop_all(error why) noexcept {
    in_.wanted = 0;
    in_all_.wanted = 0;
    replies_.clear();
    short_waits_ = false;
    if (out_state_ != out_state::idle) {
      end(reloco::unexpected(why));
    }
  }

  // ---- long messages ----

  void end(result<void> how) noexcept {
    out_state_ = out_state::idle;
    outcome_ = std::move(how);
  }
  void notice_time(instant now) noexcept {
    if (state_ == state::claiming && !claim_waits_ && now >= claim_due_) {
      state_ = state::ready;
    }
    if (in_.wanted != 0 && now >= in_.due) {
      in_.wanted = 0;
      replies_.refuse(in_.source, why_time, in_.pgn);
    }
    if (in_all_.wanted != 0 && now >= in_all_.due) {
      in_all_.wanted = 0;
    }
    if (out_state_ == out_state::waiting && now >= out_due_) {
      replies_.refuse(out_head_.destination, why_time, out_head_.pgn);
      end(reloco::unexpected(error::timed_out));
    }
  }
  [[nodiscard]] optional<can_frame> next_part(instant now) noexcept {
    const bool all = out_head_.destination == everybody;
    const std::uint16_t parts = parts_of(out_size_);
    if (out_state_ == out_state::first) {
      array<std::byte, 8> head{all ? std::byte{to_all} : std::byte{rts},
                               static_cast<std::byte>(out_size_ & 0xFFU),
                               static_cast<std::byte>(out_size_ >> 8U),
                               static_cast<std::byte>(parts),
                               std::byte{0xFF},
                               std::byte{0},
                               std::byte{0},
                               std::byte{0}};
      detail::write_pgn(head.as_span().subspan(5), out_head_.pgn);
      out_state_ = all ? out_state::going : out_state::waiting;
      out_left_ = parts;
      out_due_ = now + (all ? between_to_all : t2);
      return frame(pgn_transport, 7, address_, out_head_.destination, head.as_span());
    }
    if (out_state_ != out_state::going || now < out_due_) {
      return nullopt;
    }
    const std::size_t at = std::size_t{7} * (out_next_ - 1U);
    const std::size_t n = std::min<std::size_t>(7, out_size_ - at);
    array<std::byte, 8> bytes{};
    bytes.as_span().fill(std::byte{0xFF});
    bytes[0] = static_cast<std::byte>(out_next_);
    bytes.as_span().subspan(1, n).copy_from(span<const std::byte>(out_.as_span()).subspan(at, n));
    ++out_next_;
    --out_left_;
    if (all) {
      out_due_ = now + between_to_all;
      if (out_left_ == 0) {
        end({});
      }
    } else if (out_left_ == 0) {
      out_state_ = out_state::waiting;
      out_due_ = now + t2;
    }
    return frame(pgn_transport_data, 7, address_, out_head_.destination, bytes.as_span());
  }

  [[nodiscard]] result<optional<message>> transport(const header &h, span<const std::byte> data, instant now) noexcept {
    const auto byte = [data](std::size_t i) noexcept { return std::to_integer<std::uint8_t>(data[i]); };
    const std::uint32_t pgn = detail::read_pgn(data.subspan(5));
    const bool all = h.destination == everybody;
    switch (byte(0)) {
    case rts:
    case to_all:
      if (all != (byte(0) == to_all)) {
        return reloco::unexpected(error::bad_message);
      }
      return begin(h.source, all, data, pgn, now);
    case cts:
    case complete:
    case abort:
      if (all) {
        return reloco::unexpected(error::bad_message);
      }
      if (byte(0) == abort && in_.wanted != 0 && in_.source == h.source && in_.pgn == pgn) {
        in_.wanted = 0;
      }
      if (out_state_ == out_state::idle || out_state_ == out_state::first || out_head_.destination != h.source ||
          out_head_.pgn != pgn) {
        return optional<message>(); // about something that is over
      }
      if (byte(0) == abort) {
        end(reloco::unexpected(error::connection_aborted));
      } else if (byte(0) == complete) {
        if (out_next_ > parts_of(out_size_)) {
          end({});
        }
      } else if (out_state_ == out_state::waiting) {
        go_on(byte(1), byte(2), now);
      }
      return optional<message>();
    default:
      return reloco::unexpected(error::bad_message);
    }
  }
  /** @brief The other end takes @p count parts, from number @p from on. */
  void go_on(std::uint8_t count, std::uint8_t from, instant now) noexcept {
    if (count == 0) {
      out_due_ = now + t4;
      return;
    }
    const std::uint16_t parts = parts_of(out_size_);
    if (from == 0 || from > out_next_ || from > parts) {
      replies_.refuse(out_head_.destination, why_order, out_head_.pgn);
      end(reloco::unexpected(error::protocol_error));
      return;
    }
    if (from < out_next_) {
      ++out_repeats_;
      if (out_repeats_ > 3) {
        replies_.refuse(out_head_.destination, why_repeats, out_head_.pgn);
        end(reloco::unexpected(error::protocol_error));
        return;
      }
    }
    out_next_ = from;
    out_left_ = std::min<std::uint16_t>(count, static_cast<std::uint16_t>(parts - from + 1U));
    out_state_ = out_state::going;
    out_due_ = now;
  }

  [[nodiscard]] result<optional<message>> begin(std::uint8_t source, bool all, span<const std::byte> data,
                                                std::uint32_t pgn, instant now) noexcept {
    const auto size =
        static_cast<std::uint16_t>(std::to_integer<unsigned>(data[1]) | std::to_integer<unsigned>(data[2]) << 8U);
    if (size < 9 || size > 1785 || parts_of(size) != std::to_integer<unsigned>(data[3])) {
      return reloco::unexpected(error::bad_message);
    }
    incoming &in = all ? in_all_ : in_;
    if (in.wanted != 0 && in.source != source && now < in.due) {
      if (!all) {
        replies_.refuse(source, why_busy, pgn);
      }
      return optional<message>();
    }
    in.wanted = 0;
    if (size > MaxMessage) {
      if (!all) {
        replies_.refuse(source, why_resources, pgn);
      }
      return optional<message>();
    }
    in.pgn = pgn;
    in.source = source;
    in.wanted = size;
    in.next = 1;
    in.due = now + (all ? t1 : t2);
    in.at_once = std::max<std::uint8_t>(1, std::min(options_.packets_at_once, std::to_integer<std::uint8_t>(data[4])));
    if (!all) {
      ask(in, replies_);
    }
    return optional<message>();
  }
  static void ask(incoming &in, reply_queue &out) noexcept {
    in.left = static_cast<std::uint8_t>(std::min<unsigned>(in.at_once, parts_of(in.wanted) - in.next + 1U));
    out.say(in.source, cts, in.left, in.next, 0xFF, in.pgn);
  }
  [[nodiscard]] result<optional<message>> part(std::uint8_t source, bool ours, span<const std::byte> data,
                                               instant now) noexcept {
    incoming &in = ours ? in_ : in_all_;
    if (in.wanted == 0 || in.source != source) {
      return optional<message>(); // of a message that we did not take
    }
    const std::size_t at = std::size_t{7} * (in.next - 1U);
    const std::size_t n = std::min<std::size_t>(7, in.wanted - at);
    if (data.size() < n + 1 || std::to_integer<unsigned>(data[0]) != in.next || now >= in.due) {
      in.wanted = 0;
      if (ours) {
        replies_.refuse(source, now >= in.due ? why_time : why_order, in.pgn);
      }
      return reloco::unexpected(error::protocol_error);
    }
    in.data.as_span().subspan(at, n).copy_from(data.subspan(1, n));
    ++in.next;
    in.due = now + t1;
    if (at + n < in.wanted) {
      if (ours) {
        --in.left;
        if (in.left == 0) {
          in.due = now + t2;
          ask(in, replies_);
        }
      }
      return optional<message>();
    }
    const std::uint16_t size = in.wanted;
    in.wanted = 0;
    if (ours) {
      replies_.say(source, complete, size & 0xFFU, size >> 8U, parts_of(size), in.pgn);
    }
    return optional<message>(
        message{in.pgn, 7, source, ours ? address_ : everybody, span<const std::byte>(in.data.as_span().first(size))});
  }

  node_options options_;
  state state_{state::stopped};
  std::uint8_t address_{0};
  bool claim_waits_{false};
  instant claim_due_{}; // when it is sent, or when the address is ours
  array<std::uint64_t, 4> used_{};

  bool short_waits_{false};
  std::uint8_t short_size_{0};
  header short_{};
  array<std::byte, 8> short_data_{};

  array<std::byte, MaxMessage> out_{};
  std::uint16_t out_size_{0};
  std::uint16_t out_next_{1};
  std::uint16_t out_left_{0};
  unsigned out_repeats_{0};
  out_state out_state_{out_state::idle};
  header out_head_{};
  instant out_due_{};
  result<void> outcome_{};

  array<std::byte, 8> in_short_{};
  incoming in_{};
  incoming in_all_{};
  reply_queue replies_{};
};

} // namespace reloco::j1939
