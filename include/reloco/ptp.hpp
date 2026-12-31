// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ptp.hpp
 * @brief Keeps the clocks of a network together, to well below a microsecond with network hardware that notes when
 * frames pass (PTP, IEEE 1588): the messages, the choice of the best clock, and how to steer one's own. No I/O.
 *
 * @code
 * ptp::options mine;
 * mine.self = {ptp::clock_identity::from_mac(mac), 1};
 * ptp::port port(mine, now());
 * ptp::servo servo;
 *
 * // At port.due(), and after everything else here:
 * while (const auto m = port.poll(now())) { send(m->bytes(), m->event ? 319 : 320); }
 * // When the hardware tells when an event message left, by the clock that is steered, in nanoseconds:
 * if (const auto m = port.sent(stamp)) { send(...); }
 * // A datagram came; if at port 319, at `stamp`:
 * const auto got = port.received(datagram, stamp, now());
 * if (got.reply) { send(...); }
 * if (got.measured) {
 *   const auto act = servo.sample(got.measured->offset, got.measured->at);
 *   if (act.step != 0) { clock.add(act.step); port.stepped(act.step); }
 *   clock.run_faster_by(act.ppb);
 * }
 * @endcode
 *
 * - `port` is an ordinary clock with one port: `follower` of the best clock that it hears, or `leader` if it is the
 *   best itself (slave and master in older editions). It measures the way to the leader and back (end to end), and
 *   leads with two-step messages; it follows one-step leaders as well.
 * - `now()` is any steady clock, for the timers. The stamps are of the clock that is steered: nanoseconds since 1970,
 *   in TAI, which has no leap seconds; `utc_offset` seconds more than UTC. Without hardware, take them right before
 *   sending and right after receiving: that is good for some 10 microseconds.
 * - Messages go to 224.0.1.129, `ff0e::181`, or on Ethernet to 01-1B-19-00-00-00 with type 0x88F7.
 * - Nobody signs these messages: whoever is in the network can be the best clock.
 * - Not included: boundary and transparent clocks, the delay between neighbours (as in 802.1AS), unicast, management.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "optional.hpp"
#include "random.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco::ptp {

inline constexpr std::uint16_t event_port = 319;   ///< For `sync` and `delay_request`.
inline constexpr std::uint16_t general_port = 320; ///< For all others.
inline constexpr std::size_t max_message = 64;

/** @brief A clock, by the address of its network interface. */
struct clock_identity {
  array<std::uint8_t, 8> bytes{};

  /** @brief EUI-64 of a MAC address. */
  [[nodiscard]] static constexpr clock_identity from_mac(const array<std::uint8_t, 6> &mac) noexcept {
    return {{{mac[0], mac[1], mac[2], 0xFF, 0xFE, mac[3], mac[4], mac[5]}}};
  }
  [[nodiscard]] constexpr std::uint64_t value() const noexcept {
    std::uint64_t v = 0;
    for (const std::uint8_t b : bytes) {
      v = v << 8U | b;
    }
    return v;
  }
  friend constexpr bool operator==(const clock_identity &a, const clock_identity &b) noexcept {
    return a.value() == b.value();
  }
  friend constexpr bool operator!=(const clock_identity &a, const clock_identity &b) noexcept { return !(a == b); }
};
struct port_identity {
  clock_identity clock{};
  std::uint16_t number{1};

  friend constexpr bool operator==(const port_identity &a, const port_identity &b) noexcept {
    return a.clock == b.clock && a.number == b.number;
  }
  friend constexpr bool operator!=(const port_identity &a, const port_identity &b) noexcept { return !(a == b); }
};

/** @brief What a clock says of the time that it gives. The better clock has the lower value in the first of these
 * members, from `priority1` to `grandmaster`, that differs. */
struct announcement {
  std::uint8_t priority1{128};
  std::uint8_t clock_class{248};  ///< 6: set by GPS or such, 7: was so lately; 248: by nothing.
  std::uint8_t accuracy{0xFE};    ///< 0x20: 25 ns, 0x21: 100 ns, 0x23: 1 us, 0x29: 1 ms, 0x2F: 1 s; 0xFE: unknown.
  std::uint16_t variance{0xFFFF}; ///< How steady it is (`offsetScaledLogVariance`); 0xFFFF: unknown.
  std::uint8_t priority2{128};
  clock_identity grandmaster{};   ///< Where the time comes from,
  std::uint16_t steps_removed{0}; ///< and over how many clocks in between.
  std::uint8_t source{0xA0};      ///< 0x10: atomic clock, 0x20: GPS, 0x50: NTP, 0xA0: a quartz.
  std::int16_t utc_offset{37};    ///< TAI - UTC in seconds,
  bool utc_offset_valid{false};   ///< if this is known to be right.
  bool traceable{false};          ///< To the world's time.
  std::int8_t leap{0};            ///< 1 or -1 if the last minute of this day in UTC has a second more or less.
};

/** @brief Whether @p a, as @p from_a says, is a better clock than @p b, as @p from_b says. */
[[nodiscard]] constexpr bool is_better(const announcement &a, const port_identity &from_a, const announcement &b,
                                       const port_identity &from_b) noexcept {
  if (a.grandmaster != b.grandmaster) {
    return a.priority1 != b.priority1       ? a.priority1 < b.priority1
           : a.clock_class != b.clock_class ? a.clock_class < b.clock_class
           : a.accuracy != b.accuracy       ? a.accuracy < b.accuracy
           : a.variance != b.variance       ? a.variance < b.variance
           : a.priority2 != b.priority2     ? a.priority2 < b.priority2
                                            : a.grandmaster.value() < b.grandmaster.value();
  }
  return a.steps_removed != b.steps_removed ? a.steps_removed < b.steps_removed
         : from_a.clock != from_b.clock     ? from_a.clock.value() < from_b.clock.value()
                                            : from_a.number < from_b.number;
}

enum class message_type : std::uint8_t {
  sync = 0,
  delay_request = 1,
  follow_up = 8,
  delay_response = 9,
  announce = 11,
};

struct message {
  message_type type{message_type::sync};
  std::uint8_t domain{0};
  bool two_step{false};       ///< Of `sync`: its time comes in a `follow_up`.
  bool alternate{false};      ///< Not from the leader, but from one who would like to be.
  std::int64_t correction{0}; ///< In 2^-16 ns: what the way took in clocks that know it.
  port_identity from{};
  std::uint16_t sequence{0};
  std::int8_t log_interval{0x7F}; ///< Until the next one, 2^n seconds; 0x7F: not said.
  std::int64_t time{0};           ///< In nanoseconds since 1970.
  port_identity to{};             ///< Of `delay_response`: whose request it answers.
  announcement about{};           ///< Of `announce`.

  /** @brief `correction` in nanoseconds. */
  [[nodiscard]] constexpr std::int64_t correction_nanos() const noexcept { return correction / 65536; }
};

namespace detail {
using wire = array<std::byte, max_message>;
inline constexpr std::int64_t second = 1'000'000'000;

template <std::size_t At, std::size_t Size> [[nodiscard]] constexpr std::uint64_t load(const wire &w) noexcept {
  static_assert(At + Size <= max_message);
  std::uint64_t v = 0;
  for (std::size_t i = 0; i < Size; ++i) {
    v = v << 8U | std::to_integer<std::uint64_t>(w[At + i]);
  }
  return v;
}
template <std::size_t At, std::size_t Size> constexpr void store(wire &w, std::uint64_t v) noexcept {
  static_assert(At + Size <= max_message);
  for (std::size_t i = 0; i < Size; ++i) {
    w[At + i] = static_cast<std::byte>(v >> (8U * (Size - 1U - i)) & 0xFFU);
  }
}
template <std::size_t At> [[nodiscard]] constexpr clock_identity load_clock(const wire &w) noexcept {
  clock_identity c;
  for (std::size_t i = 0; i < 8; ++i) {
    c.bytes[i] = std::to_integer<std::uint8_t>(w[At + i]);
  }
  return c;
}
[[nodiscard]] constexpr std::size_t size_of(message_type t) noexcept {
  return t == message_type::announce ? 64U : t == message_type::delay_response ? 54U : 44U;
}
[[nodiscard]] constexpr duration interval(std::int8_t log) noexcept {
  return log >= 0 ? duration::from_nanos(std::uint64_t{1'000'000'000} << (log < 12 ? log : 12))
                  : duration::from_nanos(std::uint64_t{1'000'000'000} >> (log > -12 ? -log : 12));
}
} // namespace detail

/** @brief Reads a datagram, or the contents of an Ethernet frame. `bad_message` if it is none of PTP version 2,
 * `unsupported_operation` if it is of another type than those of `message_type`. */
[[nodiscard]] inline result<message> read_message(span<const std::byte> in) noexcept {
  if (in.size() < 34 || (in[1] & std::byte{15}) != std::byte{2}) {
    return reloco::unexpected(error::bad_message);
  }
  message m;
  m.type = static_cast<message_type>(std::to_integer<std::uint8_t>(in[0] & std::byte{15}));
  switch (m.type) {
  case message_type::sync:
  case message_type::delay_request:
  case message_type::follow_up:
  case message_type::delay_response:
  case message_type::announce:
    break;
  default:
    return reloco::unexpected(error::unsupported_operation);
  }
  const std::size_t size = detail::size_of(m.type);
  detail::wire w{};
  if (in.size() < size) {
    return reloco::unexpected(error::bad_message);
  }
  w.as_span().first(size).copy_from(in.first(size));
  const std::uint64_t seconds = detail::load<34, 6>(w);
  const std::uint64_t nanos = detail::load<40, 4>(w);
  if (detail::load<2, 2>(w) < size || detail::load<2, 2>(w) > in.size() || seconds >> 33U != 0 ||
      nanos >= 1'000'000'000U) {
    return reloco::unexpected(error::bad_message);
  }
  const std::uint64_t flags = detail::load<6, 2>(w);
  m.domain = static_cast<std::uint8_t>(detail::load<4, 1>(w));
  m.alternate = (flags & 0x100U) != 0;
  m.two_step = (flags & 0x200U) != 0;
  m.correction = static_cast<std::int64_t>(detail::load<8, 8>(w));
  m.from = {detail::load_clock<20>(w), static_cast<std::uint16_t>(detail::load<28, 2>(w))};
  m.sequence = static_cast<std::uint16_t>(detail::load<30, 2>(w));
  m.log_interval = static_cast<std::int8_t>(detail::load<33, 1>(w));
  m.time = static_cast<std::int64_t>(seconds * 1'000'000'000U + nanos); // below 2^63
  if (m.type == message_type::delay_response) {
    m.to = {detail::load_clock<44>(w), static_cast<std::uint16_t>(detail::load<52, 2>(w))};
  } else if (m.type == message_type::announce) {
    announcement &a = m.about;
    a.utc_offset = static_cast<std::int16_t>(detail::load<44, 2>(w));
    a.utc_offset_valid = (flags & 4U) != 0;
    a.traceable = (flags & 0x10U) != 0;
    a.leap = static_cast<std::int8_t>((flags & 1U) != 0 ? 1 : (flags & 2U) != 0 ? -1 : 0);
    a.priority1 = static_cast<std::uint8_t>(detail::load<47, 1>(w));
    a.clock_class = static_cast<std::uint8_t>(detail::load<48, 1>(w));
    a.accuracy = static_cast<std::uint8_t>(detail::load<49, 1>(w));
    a.variance = static_cast<std::uint16_t>(detail::load<50, 2>(w));
    a.priority2 = static_cast<std::uint8_t>(detail::load<52, 1>(w));
    a.grandmaster = detail::load_clock<53>(w);
    a.steps_removed = static_cast<std::uint16_t>(detail::load<61, 2>(w));
    a.source = static_cast<std::uint8_t>(detail::load<63, 1>(w));
  }
  return m;
}

/** @brief A message to send. */
struct outgoing {
  array<std::byte, max_message> buffer{};
  std::size_t size{0};
  bool event{false}; ///< To `event_port`; `port::sent` wants to know when it left.

  [[nodiscard]] span<const std::byte> bytes() const noexcept RELOCO_LIFETIMEBOUND {
    return buffer.as_span().first(size);
  }
};

/** @brief Writes @p m, whose time is not negative. */
[[nodiscard]] constexpr outgoing write_message(const message &m) noexcept {
  RELOCO_ASSERT(m.time >= 0, "ptp: a time before 1970");
  outgoing out;
  detail::wire &w = out.buffer;
  out.size = detail::size_of(m.type);
  out.event = m.type == message_type::sync || m.type == message_type::delay_request;
  const announcement &a = m.about;
  std::uint64_t flags = (m.alternate ? 0x100U : 0U) | (m.two_step ? 0x200U : 0U);
  if (m.type == message_type::announce) {
    flags |= 8U | (a.utc_offset_valid ? 4U : 0U) | (a.traceable ? 0x30U : 0U) |
             (a.leap > 0   ? 1U
              : a.leap < 0 ? 2U
                           : 0U);
  }
  constexpr array<std::uint8_t, 12> control{{0, 1, 5, 5, 5, 5, 5, 5, 2, 3, 5, 5}}; // of version 1
  const auto type = static_cast<std::uint8_t>(m.type);
  detail::store<0, 1>(w, type);
  detail::store<1, 1>(w, 2);
  detail::store<2, 2>(w, out.size);
  detail::store<4, 1>(w, m.domain);
  detail::store<6, 2>(w, flags);
  detail::store<8, 8>(w, static_cast<std::uint64_t>(m.correction));
  detail::store<20, 8>(w, m.from.clock.value());
  detail::store<28, 2>(w, m.from.number);
  detail::store<30, 2>(w, m.sequence);
  detail::store<32, 1>(w, type < control.size() ? control[type] : 5U);
  detail::store<33, 1>(w, static_cast<std::uint8_t>(m.log_interval));
  detail::store<34, 6>(w, static_cast<std::uint64_t>(m.time / detail::second));
  detail::store<40, 4>(w, static_cast<std::uint64_t>(m.time % detail::second));
  if (m.type == message_type::delay_response) {
    detail::store<44, 8>(w, m.to.clock.value());
    detail::store<52, 2>(w, m.to.number);
  } else if (m.type == message_type::announce) {
    detail::store<44, 2>(w, static_cast<std::uint16_t>(a.utc_offset));
    detail::store<47, 1>(w, a.priority1);
    detail::store<48, 1>(w, a.clock_class);
    detail::store<49, 1>(w, a.accuracy);
    detail::store<50, 2>(w, a.variance);
    detail::store<52, 1>(w, a.priority2);
    detail::store<53, 8>(w, a.grandmaster.value());
    detail::store<61, 2>(w, a.steps_removed);
    detail::store<63, 1>(w, a.source);
  }
  return out;
}

struct options {
  port_identity self{};        ///< Different from all others in the network.
  std::uint8_t domain{0};      ///< Only clocks of the same domain hear each other.
  announcement about{};        ///< Of this clock; `grandmaster` is filled in.
  bool can_lead{true};         ///< Or it only follows.
  std::int8_t log_announce{1}; ///< Announcements every 2^n seconds, the same for all in the network;
  std::int8_t log_sync{0};     ///< `sync` as often;
  std::int8_t log_delay{0};    ///< how often each follower may ask for the delay.
  std::uint8_t patience{3};    ///< So many announcements missing, and the leader is gone. At least 2.
};

enum class role : std::uint8_t {
  listening, ///< Waits for a leader.
  leader,    ///< The others follow this clock.
  follower,
  passive, ///< Neither: a good clock (class below 128) that is not the best one steers itself.
};

/** @brief How far this clock is from the leader's. */
struct measurement {
  std::int64_t offset{0}; ///< In nanoseconds; positive if this clock is ahead.
  std::int64_t delay{0};  ///< How long messages are on their way.
  std::int64_t at{0};     ///< When, by this clock.
};

/** @brief One clock's port; see the file comment. */
class port {
public:
  static constexpr std::size_t max_leaders = 5; ///< How many others are compared.

  port(const options &mine, instant now) noexcept
      : mine_(mine), random_(mine.self.clock.value() ^ mine.self.number),
        lead_at_(now + detail::interval(mine.log_announce).saturating_mul(mine.patience)) {
    RELOCO_ASSERT(mine.patience >= 2, "ptp: at least 2 announcements");
    mine_.about.grandmaster = mine.self.clock;
    mine_.about.steps_removed = 0;
  }

  [[nodiscard]] ptp::role role() const noexcept { return role_; }
  /** @brief What the leader says of its time: this port itself, or whom it follows; otherwise nothing. */
  [[nodiscard]] optional<announcement> leader() const noexcept {
    if (role_ == ptp::role::leader) {
      return mine_.about;
    }
    for (const candidate &c : others_) {
      if (is_followed(c)) {
        return c.about;
      }
    }
    return nullopt;
  }

  /** @brief When to call `poll` at the latest; it may change with every call of another function. */
  [[nodiscard]] instant due() const noexcept {
    if (role_ == ptp::role::leader) {
      return earlier(announce_at_, sync_at_);
    }
    instant t = role_ == ptp::role::listening && mine_.can_lead ? lead_at_ : instant() + duration::max();
    for (const candidate &c : others_) {
      t = c.heard != 0 ? earlier(t, gone_at(c)) : t;
    }
    return asks_ ? earlier(t, ask_at_) : t;
  }

  /** @brief What to send now. Call it until there is nothing. */
  [[nodiscard]] optional<outgoing> poll(instant now) noexcept {
    decide(now);
    if (role_ == ptp::role::leader) {
      if (now >= announce_at_) {
        announce_at_ = after(announce_at_, mine_.log_announce, now);
        message m = start(message_type::announce, announce_sequence_, mine_.log_announce);
        ++announce_sequence_;
        m.about = mine_.about;
        return write_message(m);
      }
      if (now >= sync_at_) {
        sync_at_ = after(sync_at_, mine_.log_sync, now);
        ++sync_sequence_;
        waits_ = awaited::sync;
        message m = start(message_type::sync, sync_sequence_, mine_.log_sync);
        m.two_step = true;
        return write_message(m);
      }
    } else if (role_ == ptp::role::follower && asks_ && now >= ask_at_) {
      asks_ = false;
      ++ask_sequence_;
      waits_ = awaited::request;
      left_ = nullopt;
      answered_ = nullopt;
      return write_message(start(message_type::delay_request, ask_sequence_, 0x7F));
    }
    return nullopt;
  }

  /** @brief The last event message left at @p stamp. What to send next, if anything. */
  [[nodiscard]] optional<outgoing> sent(std::int64_t stamp) noexcept {
    switch (waits_) {
    case awaited::sync: {
      waits_ = awaited::nothing;
      message m = start(message_type::follow_up, sync_sequence_, mine_.log_sync);
      m.time = stamp;
      return write_message(m);
    }
    case awaited::request:
      waits_ = awaited::nothing;
      left_ = stamp;
      learn_delay();
      break;
    case awaited::nothing:
      break;
    }
    return nullopt;
  }

  struct arrival {
    optional<outgoing> reply{};
    optional<measurement> measured{};
  };
  /** @brief A message came at @p now, by the steered clock at @p stamp, which matters only for event messages. Those
   * that are not for this port, or malformed, change nothing. */
  [[nodiscard]] arrival received(span<const std::byte> in, std::int64_t stamp, instant now) noexcept {
    arrival out;
    const auto m = read_message(in);
    if (!m || m->domain != mine_.domain || m->from.clock == mine_.self.clock || m->alternate) {
      return out;
    }
    if (m->type == message_type::announce) {
      note(*m, now);
      decide(now);
    } else if (m->type == message_type::delay_request) {
      if (role_ == ptp::role::leader && stamp >= 0) {
        out.reply = answer(*m, stamp);
      }
    } else if (role_ == ptp::role::follower && m->from == leader_) {
      if (m->type == message_type::sync) {
        out.measured = on_sync(*m, stamp, now);
      } else if (m->type == message_type::follow_up) {
        out.measured = on_follow_up(*m, now);
      } else if (m->to == mine_.self && m->sequence == ask_sequence_) {
        min_delay_ = m->log_interval;
        answered_ = m->time - m->correction_nanos();
        learn_delay();
      }
    }
    return out;
  }

  /** @brief The steered clock was set forward by @p nanos, or back. */
  void stepped(std::int64_t nanos) noexcept {
    came_ += nanos;
    early_.came += nanos;
    if (left_.has_value()) {
      *left_ += nanos;
    }
  }

private:
  enum class awaited : std::uint8_t { nothing, sync, request };
  struct candidate {
    port_identity from{};
    announcement about{};
    instant at{};     // the last announcement
    instant before{}; // and the one before
    std::uint8_t heard{0};
  };
  /** @brief A `sync` that waits for its `follow_up`, or the other way around, if they overtook each other. */
  struct half {
    message_type type{message_type::announce}; // neither
    std::uint16_t sequence{0};
    std::int64_t left{0}; // the time in a follow_up, and the correction
    std::int64_t came{0}; // of a sync
  };

  [[nodiscard]] static instant earlier(instant a, instant b) noexcept { return a < b ? a : b; }
  [[nodiscard]] static instant after(instant last, std::int8_t log, instant now) noexcept {
    const instant next = last.saturating_add(detail::interval(log));
    return next > now ? next : now.saturating_add(detail::interval(log));
  }
  [[nodiscard]] duration patience() const noexcept {
    return detail::interval(mine_.log_announce).saturating_mul(mine_.patience);
  }
  [[nodiscard]] instant gone_at(const candidate &c) const noexcept { return c.at.saturating_add(patience()); }
  [[nodiscard]] message start(message_type type, std::uint16_t sequence, std::int8_t log) const noexcept {
    message m;
    m.type = type;
    m.domain = mine_.domain;
    m.from = mine_.self;
    m.sequence = sequence;
    m.log_interval = log;
    return m;
  }

  void note(const message &m, instant now) noexcept {
    if (m.about.steps_removed >= 255) {
      return;
    }
    std::size_t place = others_.size();
    for (std::size_t i = 0; i < others_.size(); ++i) {
      const candidate &c = others_[i];
      if (c.heard != 0 && c.from == m.from) {
        place = i;
        break;
      }
      // A free one, or that of the clock that was silent for longest; the leader's stays.
      if (!is_followed(c) &&
          (place == others_.size() || c.heard == 0 || (others_[place].heard != 0 && c.at < others_[place].at))) {
        place = i;
      }
    }
    candidate &c = others_[place];
    if (c.heard == 0 || c.from != m.from) {
      c = candidate{};
    }
    c.from = m.from;
    c.before = c.at;
    c.at = now;
    c.heard = c.heard == 0 ? std::uint8_t{1} : std::uint8_t{2};
    c.about = m.about;
  }
  [[nodiscard]] bool is_followed(const candidate &c) const noexcept {
    return c.heard != 0 && role_ == ptp::role::follower && c.from == leader_;
  }

  /** @brief Who leads. */
  void decide(instant now) noexcept {
    const duration wait = patience();
    const duration recent = detail::interval(mine_.log_announce).saturating_mul(4);
    for (candidate &c : others_) {
      c.heard = now >= c.at.saturating_add(wait) ? std::uint8_t{0} : c.heard;
    }
    std::size_t best = others_.size();
    bool any = false;
    for (std::size_t i = 0; i < others_.size(); ++i) {
      const candidate &c = others_[i];
      any = any || c.heard != 0;
      // One announcement alone may be a mistake.
      if (c.heard == 2 && (is_followed(c) || c.at.abs_diff(c.before) <= recent) &&
          (best == others_.size() || is_better(c.about, c.from, others_[best].about, others_[best].from))) {
        best = i;
      }
    }
    if (best == others_.size()) {
      if (role_ == ptp::role::leader || (role_ == ptp::role::listening && (!mine_.can_lead || now < lead_at_))) {
        return;
      }
      if (mine_.can_lead && !any) {
        lead(now);
      } else {
        become(ptp::role::listening);
        lead_at_ = now + wait;
      }
      return;
    }
    const candidate &c = others_[best];
    if (mine_.can_lead && is_better(mine_.about, mine_.self, c.about, c.from)) {
      lead(now);
    } else if (mine_.can_lead && mine_.about.clock_class < 128) {
      become(ptp::role::passive);
    } else if (role_ != ptp::role::follower || c.from != leader_) {
      role_ = ptp::role::follower;
      leader_ = c.from;
      forget();
    }
  }
  void lead(instant now) noexcept {
    if (role_ != ptp::role::leader) {
      become(ptp::role::leader);
      announce_at_ = now;
      sync_at_ = now;
    }
  }
  void become(ptp::role r) noexcept {
    if (role_ != r) {
      role_ = r;
      forget();
    }
  }
  void forget() noexcept {
    waits_ = awaited::nothing;
    early_ = half{};
    known_ = false;
    asks_ = false;
    next_ask_ = instant();
    left_ = nullopt;
    answered_ = nullopt;
    delays_seen_ = 0;
    min_delay_ = mine_.log_delay;
  }

  [[nodiscard]] optional<measurement> on_sync(const message &m, std::int64_t stamp, instant now) noexcept {
    if (!m.two_step) {
      return measure(m.time + m.correction_nanos(), stamp, now);
    }
    if (early_.type == message_type::follow_up && early_.sequence == m.sequence) {
      early_.type = message_type::announce;
      return measure(early_.left + m.correction_nanos(), stamp, now);
    }
    early_ = {message_type::sync, m.sequence, m.correction_nanos(), stamp};
    return nullopt;
  }
  [[nodiscard]] optional<measurement> on_follow_up(const message &m, instant now) noexcept {
    const std::int64_t left = m.time + m.correction_nanos();
    if (early_.type == message_type::sync && early_.sequence == m.sequence) {
      early_.type = message_type::announce;
      return measure(left + early_.left, early_.came, now);
    }
    early_ = {message_type::follow_up, m.sequence, left, 0};
    return nullopt;
  }
  [[nodiscard]] RELOCO_NOINLINE outgoing answer(const message &m, std::int64_t stamp) const noexcept {
    message r = start(message_type::delay_response, m.sequence, mine_.log_delay);
    r.correction = m.correction;
    r.time = stamp;
    r.to = m.from;
    return write_message(r);
  }
  /** @brief A `sync` left at @p left by the leader's clock, and came at @p came. */
  [[nodiscard]] optional<measurement> measure(std::int64_t left, std::int64_t came, instant now) noexcept {
    known_ = true;
    leader_left_ = left;
    came_ = came;
    if (!asks_ && now >= next_ask_) {
      // Soon after a sync, or what this clock runs too fast or too slowly would be taken for a delay. The times are
      // random, or all followers would ask at once.
      asks_ = true;
      ask_at_ = now.saturating_add(up_to(detail::interval(mine_.log_sync).as_nanos() / 16U));
      next_ask_ = now.saturating_add(up_to(detail::interval(min_delay_).as_nanos() * 2U));
    }
    if (delays_seen_ == 0) {
      return nullopt;
    }
    const std::int64_t delay = usual_delay();
    return measurement{came - left - delay, delay, came};
  }
  [[nodiscard]] duration up_to(std::uint64_t nanos) noexcept {
    return duration::from_nanos(uniform_below(random_, nanos + 1U));
  }

  void learn_delay() noexcept {
    if (!known_ || !left_.has_value() || !answered_.has_value()) {
      return;
    }
    // Both ways: this clock's error is in one of them as much as it is missing in the other.
    const std::int64_t delay = (came_ - *left_) / 2 + (*answered_ - leader_left_) / 2;
    delays_[delays_seen_ % delays_.size()] = delay;
    delays_seen_ = delays_seen_ == 2 * delays_.size() - 1U ? delays_.size() : delays_seen_ + 1U;
    left_ = nullopt;
    answered_ = nullopt;
  }
  /** @brief The middle one of the last ones. */
  [[nodiscard]] std::int64_t usual_delay() const noexcept {
    array<std::int64_t, 5> sorted = delays_;
    const std::size_t count = delays_seen_ < sorted.size() ? delays_seen_ : sorted.size();
    for (std::size_t i = 1; i < count; ++i) {
      for (std::size_t j = i; j > 0 && sorted[j] < sorted[j - 1]; --j) {
        const std::int64_t t = sorted[j];
        sorted[j] = sorted[j - 1];
        sorted[j - 1] = t;
      }
    }
    const std::int64_t middle = sorted[(count - 1U) / 2U];
    return middle > 0 ? middle : 0;
  }

  options mine_;
  splitmix64 random_;
  ptp::role role_{ptp::role::listening};
  awaited waits_{awaited::nothing};
  array<candidate, max_leaders> others_{};
  port_identity leader_{};
  instant lead_at_;
  // As the leader:
  instant announce_at_{};
  instant sync_at_{};
  std::uint16_t announce_sequence_{0};
  std::uint16_t sync_sequence_{0};
  // As a follower:
  std::uint16_t ask_sequence_{0};
  half early_{};
  bool known_{false}; // of the last sync:
  std::int64_t leader_left_{0};
  std::int64_t came_{0};
  bool asks_{false};
  instant ask_at_{};
  instant next_ask_{};
  std::int8_t min_delay_{0};
  optional<std::int64_t> left_{};
  optional<std::int64_t> answered_{};
  array<std::int64_t, 5> delays_{};
  std::size_t delays_seen_{0};
};

struct servo_options {
  std::int32_t max_ppb{500'000};   ///< How much faster or slower the clock can run.
  std::int64_t first_step{20'000}; ///< In the beginning, the clock is set if it is off by more than so many ns.
  std::int64_t step{0};            ///< The same later; 0: only if it is off by a second.
  /** @brief How much of the offset is made good until the next measurement, in thousandths, and how much of it is taken
   * for a wrong speed. Less, such as 100 and 5, if the stamps are not from the hardware, or the network is busy. */
  std::uint16_t proportional{700};
  std::uint16_t integral{300};
};

/** @brief Turns the measurements into what to do with the clock. In integers. */
class servo {
public:
  struct action {
    std::int64_t step{0}; ///< Add this to the clock at once, and tell `port::stepped`.
    std::int32_t ppb{0};  ///< Then let it run faster by so many billionths, or slower, until the next one.
  };

  explicit constexpr servo(const servo_options &o = {}) noexcept : options_(o) {}

  /** @brief The clock was ahead by @p offset nanoseconds when it showed @p at. */
  [[nodiscard]] constexpr action sample(std::int64_t offset, std::int64_t at) noexcept {
    const std::int64_t passed = at - at_;
    if (offset > detail::second || offset < -detail::second) {
      state_ = state::fresh;
      return {-offset, now(0)};
    }
    if (state_ == state::fresh || passed <= 0 || passed > 1000 * detail::second) {
      state_ = state::one;
      last_ = offset;
      at_ = at;
      return {0, now(0)};
    }
    if (state_ == state::one) {
      // The clock runs too fast by as much as it got ahead.
      state_ = state::locked;
      speed_ = limited(speed_ - (offset - last_) * detail::second / passed);
      const std::int64_t step = offset > options_.first_step || offset < -options_.first_step ? -offset : 0;
      at_ = at + step;
      return {step, now(0)};
    }
    if (options_.step != 0 && (offset > options_.step || offset < -options_.step)) {
      state_ = state::fresh;
      return {-offset, now(0)};
    }
    at_ = at;
    const std::int64_t millis = passed / 1'000'000 > 0 ? passed / 1'000'000 : 1;
    const std::int64_t per_second = offset * 1000 / millis; // in ppb, all of it
    speed_ = limited(speed_ - per_second * options_.integral / 1000);
    return {0, now(per_second * options_.proportional / 1000)};
  }
  /** @brief Whether the clock's speed is known, so that it goes on well also without measurements. */
  [[nodiscard]] constexpr bool locked() const noexcept { return state_ == state::locked; }
  /** @brief By how much the clock runs faster than it would by itself, on average. Keep it for the next start. */
  [[nodiscard]] constexpr std::int32_t speed() const noexcept { return static_cast<std::int32_t>(speed_); }
  constexpr void set_speed(std::int32_t ppb) noexcept { speed_ = limited(ppb); }

private:
  enum class state : std::uint8_t { fresh, one, locked };
  [[nodiscard]] constexpr std::int64_t limited(std::int64_t ppb) const noexcept {
    return ppb > options_.max_ppb ? options_.max_ppb : ppb < -options_.max_ppb ? -options_.max_ppb : ppb;
  }
  [[nodiscard]] constexpr std::int32_t now(std::int64_t back) const noexcept {
    return static_cast<std::int32_t>(limited(speed_ - back));
  }

  servo_options options_;
  state state_{state::fresh};
  std::int64_t last_{0};
  std::int64_t at_{0};
  std::int64_t speed_{0};
};

} // namespace reloco::ptp
