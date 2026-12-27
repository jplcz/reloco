// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sntp.hpp
 * @brief What time it is, from a server (SNTP, RFC 5905): the messages, and a clock that goes on from there. No I/O:
 * `io/sntp.hpp` asks a server on a reactor.
 *
 * @code
 * const auto ask = sntp::request(random);                  // 48 bytes for port 123; random: any 64 bits, new each time
 * const instant sent = now();
 * ...
 * auto a = sntp::read_answer(datagram, random, sent, now());       // result<sntp::answer>
 * sntp::clock clock(*a);
 * clock.at(now());                                         // from now on, without asking again
 * @endcode
 *
 * - The time is that of the moment when the answer came. It is off by at most `within`, half the time that the
 *   question and the answer were on their way, if the server is right.
 * - Nobody signs the answer: who can see the question can answer in the server's place. The random number keeps out the
 *   others. Do not trust this time for much more than a display or a log; a certificate that is not valid yet or any
 *   more tells of an attack as well as of a wrong clock.
 * - Ask rarely: a quartz is off by a few seconds a day at most. Servers refuse those who ask too often.
 */

#include "array.hpp"
#include "civil_time.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::sntp {

inline constexpr std::uint16_t port = 123;
inline constexpr std::size_t message_size = 48;

/** @brief A question. The server repeats @p random. */
[[nodiscard]] inline array<std::byte, message_size> request(std::uint64_t random) noexcept {
  array<std::byte, message_size> out{};
  out[0] = std::byte{0x23}; // version 4, client
  for (std::size_t i = 0; i < 8; ++i) {
    out[40 + i] = static_cast<std::byte>(random >> (56U - 8U * i) & 0xFFU);
  }
  return out;
}

struct answer {
  civil_time time{};       ///< When the answer came,
  instant at{};            ///< which was here,
  duration within{};       ///< and how far that may be off.
  std::uint8_t stratum{0}; ///< 1 for a server with a clock of its own, 2 for one that asks such a server, and so on.
};

/**
 * @brief Reads what came at @p received for the question that left at @p sent with @p random. `bad_message` if it is no
 * answer to that: go on waiting for it. `busy` if the server wants to be asked less often, `permission_denied` if it
 * does not want to be asked at all, and `invalid_state` if it does not know the time itself.
 */
[[nodiscard]] inline result<answer> read_answer(span<const std::byte> in, std::uint64_t random, instant sent,
                                                instant received) noexcept {
  const auto word = [&in](std::size_t at) noexcept {
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < 8; ++i) {
      v = v << 8U | std::to_integer<std::uint64_t>(in[at + i]);
    }
    return v;
  };
  if (in.size() < message_size || (std::to_integer<unsigned>(in[0]) & 7U) != 4 || word(24) != random) {
    return reloco::unexpected(error::bad_message);
  }
  const auto stratum = std::to_integer<std::uint8_t>(in[1]);
  if (stratum == 0) {                          // the kiss of death
    constexpr std::uint64_t rate = 0x52415445; // "RATE"
    return reloco::unexpected(word(8) & 0xFFFFFFFFU
                                  ? ((word(8) & 0xFFFFFFFFU) == rate ? error::busy : error::permission_denied)
                                  : error::invalid_state);
  }
  const std::uint64_t came = word(32);
  const std::uint64_t left = word(40);
  if (std::to_integer<unsigned>(in[0]) >> 6U == 3 || stratum > 15 || left == 0) {
    return reloco::unexpected(error::invalid_state);
  }
  // Seconds and their 2^32th parts. The difference is right also where the seconds begin again, in 2036.
  const auto to_nanos = [](std::uint64_t v) noexcept {
    return (v >> 32U) * 1'000'000'000U + ((v & 0xFFFFFFFFU) * 1'000'000'000U >> 32U);
  };
  const std::uint64_t round = received < sent ? 0 : received.abs_diff(sent).as_nanos();
  const std::uint64_t held = left - came;
  const std::uint64_t kept = held >> 63U != 0 || held >> 32U > 3600 ? 0 : to_nanos(held);
  const std::uint64_t half = (round > kept ? round - kept : 0) / 2U;

  const std::uint64_t seconds = left >> 32U;
  constexpr std::uint64_t to_1970 = 2'208'988'800U;
  const std::uint64_t since_1900 = seconds >> 31U != 0 ? seconds : seconds + (std::uint64_t{1} << 32U); // RFC 4330
  const std::uint64_t nanos = to_nanos(left & 0xFFFFFFFFU) + half % 1'000'000'000U;
  const std::uint64_t whole = since_1900 + half / 1'000'000'000U + nanos / 1'000'000'000U;
  if (whole < to_1970) {
    return reloco::unexpected(error::invalid_state);
  }
  const auto time = civil_time::from_unix(static_cast<std::int64_t>(whole - to_1970),
                                          static_cast<std::uint32_t>(nanos % 1'000'000'000U));
  if (!time) {
    return reloco::unexpected(time.error());
  }
  return answer{*time, received, duration::from_nanos(half), stratum};
}

/** @brief Goes on from an answer, by the clock that `instant` comes from. */
class clock {
public:
  explicit clock(const answer &a) noexcept : time_(a.time), at_(a.at) {}

  /** @brief The time at @p t, before the answer or after it. `out_of_range` outside of the years 0 to 9999. */
  [[nodiscard]] result<civil_time> at(instant t) const noexcept {
    constexpr std::int64_t second = 1'000'000'000;
    const std::uint64_t away = t.abs_diff(at_).as_nanos();
    auto seconds = static_cast<std::int64_t>(away / second);
    auto nanos = static_cast<std::int64_t>(away % second);
    if (t < at_) {
      seconds = -seconds;
      nanos = -nanos;
    }
    nanos += time_.nanosecond();
    seconds += time_.unix_seconds() + (nanos < 0 ? -1 : nanos >= second ? 1 : 0);
    nanos += nanos < 0 ? second : nanos >= second ? -second : 0;
    return civil_time::from_unix(seconds, static_cast<std::uint32_t>(nanos));
  }

private:
  civil_time time_;
  instant at_;
};

} // namespace reloco::sntp
