// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lorawan_region.hpp
 * @brief What LoRaWAN may do where: frequencies, data rates, power and how much of the time. For `lorawan.hpp`.
 *
 * @code
 * reloco::lorawan::device<> node(reloco::lorawan::eu868, identity);      // us915, au915, as923_1 to 4, in865, kr920
 * auto time = reloco::lorawan::eu868.rates[5].airtime(20, true);         // of 20 bytes sent: 56576 microseconds
 * @endcode
 *
 * After LoRaWAN Regional Parameters (RP002). There are two kinds: with up to 16 channels, of which the network gives
 * most, or with 72 that are always the same. A region is a plain structure: copy one and change it where the rules of
 * your country are others. You are who has to know them, such as the power with your antenna.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "duration.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::lorawan {

/** @brief How fast, and so how far. */
struct data_rate {
  std::uint16_t bandwidth{0}; ///< In kHz; 0: there is no such rate.
  std::uint8_t spreading{0};  ///< The spreading factor, 7 to 12; 0: FSK with 50 kbit/s.
  std::uint8_t most{0};       ///< So many bytes of an application fit, if there are no answers to the network.
  std::uint8_t most_short{0}; ///< The same where one message may take no longer than 400 ms.

  [[nodiscard]] constexpr bool exists() const noexcept { return bandwidth != 0; }
  /** @brief How long one symbol takes, in microseconds; of FSK, one byte. */
  [[nodiscard]] constexpr std::uint32_t symbol() const noexcept {
    return spreading == 0 ? 160U : (1'000U << spreading) / std::max<std::uint32_t>(bandwidth, 1U);
  }
  /** @brief How long @p bytes take, in microseconds. @p up: as sent by a device, with a check at the end. */
  [[nodiscard]] constexpr std::uint32_t airtime(std::size_t bytes, bool up) const noexcept {
    const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(bytes, 255));
    if (spreading == 0) { // 5 bytes to begin with, 3 that say what it is, the size, and the check
      return (5U + 3U + 1U + n + 2U) * 160U;
    }
    const std::uint32_t slow = symbol() >= 16'000U ? 2U : 0U; // two bits fewer in each symbol
    const std::uint32_t bits = 8U * n + 28U + (up ? 16U : 0U);
    const std::uint32_t others = 4U * spreading;
    const std::uint32_t each = 4U * (spreading - slow);
    const std::uint32_t blocks = bits > others ? (bits - others + each - 1U) / each : 0U;
    return (8U + 5U * blocks) * symbol() + (49U * symbol()) / 4U; // and 12.25 symbols before it
  }
};

/** @brief Frequencies of which a device may use one part in @p part of the time. */
struct duty_band {
  std::uint32_t from{0};
  std::uint32_t to{0};
  std::uint16_t part{1};
};

/** @brief All that is different from region to region. Frequencies are in Hz. */
struct region {
  static constexpr std::size_t most_rates = 16;
  static constexpr std::size_t most_bands = 6;

  array<data_rate, most_rates> rates{};
  std::uint8_t up_rates{0};           ///< A device sends with the rates below this.
  std::uint8_t first_rates{0};        ///< The same on channels that come without limits of their own.
  array<std::uint32_t, 3> channels{}; ///< Those that are always there, or 0.
  bool is_fixed{false};               ///< 72 channels: 64 narrow ones, and 8 wide ones for `wide_rate`.
  std::uint32_t narrow_first{0};      ///< The first of the narrow ones; each 200 kHz after the one before.
  std::uint32_t wide_first{0};        ///< The first of the wide ones; each 1.6 MHz after the one before.
  std::uint8_t wide_rate{0};
  std::uint32_t lowest{0}; ///< Frequencies that a network may ask for.
  std::uint32_t highest{0};
  std::uint32_t step{0};             ///< They are `lowest` and a multiple of this.
  std::uint32_t second_frequency{0}; ///< Of the second window to receive in.
  std::uint8_t second_rate{0};
  std::int8_t power{0};        ///< At most, in dBm, with the antenna (EIRP).
  std::uint8_t power_steps{0}; ///< The network can have it less by up to so many times 2 dB.
  std::uint8_t most_offset{0}; ///< How much slower the first window may be.
  std::uint8_t answer_base{0}; ///< The first window has the rate of what was sent, and this.
  std::uint8_t answer_lowest{0};
  std::uint8_t answer_highest{7};
  bool faster_answers{false};           ///< Offsets 6 and 7 mean 1 and 2 faster.
  bool has_time_limit{false};           ///< The network says whether a message may take longer than 400 ms.
  bool starts_with_time_limit{false};   ///< It may not until the network says so.
  std::uint32_t low_power_below{0};     ///< Below this frequency there is less power:
  std::int8_t low_power{0};             ///< so much.
  std::int8_t few_channels_power{0};    ///< So much if fewer than 50 narrow channels are used; 0: no such rule.
  std::int8_t wide_power{0};            ///< So much on the wide channels; 0: no such rule.
  std::int16_t free_below{0};           ///< In dBm: listen before you send, and wait if there is more than this; 0: no.
  std::uint16_t listen_for{0};          ///< How long, in microseconds.
  array<duty_band, most_bands> bands{}; ///< If there are any, all channels are in one.

  /** @brief Whether the network may ask for it. */
  [[nodiscard]] constexpr bool is_possible(std::uint32_t frequency) const noexcept {
    return frequency >= lowest && frequency <= highest && (step == 0 || (frequency - lowest) % step == 0) &&
           (bands[0].to == 0 || band_of(frequency) < most_bands);
  }
  /** @brief The place in `bands`; `most_bands` if it is in none. */
  [[nodiscard]] constexpr std::size_t band_of(std::uint32_t frequency) const noexcept {
    std::size_t i = 0;
    while (i < most_bands && (bands[i].to == 0 || frequency < bands[i].from || frequency > bands[i].to)) {
      ++i;
    }
    return i;
  }
  /** @brief The rate in the first window after something was sent with the rate @p sent. */
  [[nodiscard]] constexpr std::uint8_t answer_rate(std::uint8_t sent, std::uint8_t offset,
                                                   bool short_answers) const noexcept {
    const int slower = faster_answers && offset > 5 ? 5 - int{offset} : int{offset};
    const int low = short_answers ? std::max(int{answer_lowest}, 2) : int{answer_lowest};
    const int rate = std::clamp(int{sent} + int{answer_base} - slower, low, int{answer_highest});
    return static_cast<std::uint8_t>(rates[static_cast<std::size_t>(rate)].exists() ? rate : rate - 1);
  }
  /** @brief The slowest rate that may be used. */
  [[nodiscard]] constexpr std::uint8_t slowest(bool time_limit) const noexcept {
    std::uint8_t rate = 0;
    while (time_limit && rate + 1U < up_rates && rates[rate].most_short == 0) {
      ++rate;
    }
    return rate;
  }
  [[nodiscard]] constexpr std::uint8_t room(std::uint8_t rate, bool time_limit) const noexcept {
    return time_limit ? rates[rate].most_short : rates[rate].most;
  }
};

namespace detail {

constexpr array<data_rate, region::most_rates> usual_rates{{{125, 12, 51, 0},
                                                            {125, 11, 51, 0},
                                                            {125, 10, 51, 11},
                                                            {125, 9, 115, 53},
                                                            {125, 8, 242, 125},
                                                            {125, 7, 242, 242},
                                                            {250, 7, 242, 242},
                                                            {150, 0, 242, 242}}};

/** @brief What the regions with up to 16 channels have in common. */
constexpr region dynamic_region(std::uint32_t a, std::uint32_t b, std::uint32_t c) noexcept {
  region r;
  r.rates = usual_rates;
  r.up_rates = 8;
  r.first_rates = 6;
  r.channels = {a, b, c};
  r.power = 16;
  r.power_steps = 7;
  r.most_offset = 5;
  return r;
}
/** @brief What those of 72 channels have in common. */
constexpr region fixed_region() noexcept {
  region r;
  r.is_fixed = true;
  r.lowest = 923'300'000; // what the device receives on
  r.highest = 927'500'000;
  r.step = 600'000;
  r.second_frequency = 923'300'000;
  r.second_rate = 8;
  r.power = 30;
  r.power_steps = 14;
  r.answer_lowest = 8;
  r.answer_highest = 13;
  const array<std::uint8_t, 6> most{53, 129, 242, 242, 242, 242};
  for (std::size_t i = 0; i < most.size(); ++i) {
    r.rates[8U + i] = {500, static_cast<std::uint8_t>(12U - i), most[i], most[i]};
  }
  return r;
}
constexpr region make_eu868() noexcept {
  region r = dynamic_region(868'100'000, 868'300'000, 868'500'000);
  r.lowest = 863'000'000;
  r.highest = 870'000'000;
  r.second_frequency = 869'525'000;
  r.bands = {{{865'000'000, 868'000'000, 100},
              {868'000'001, 868'600'000, 100},
              {863'000'000, 864'999'999, 1000},
              {869'400'000, 869'650'000, 10},
              {869'700'000, 870'000'000, 100},
              {868'700'000, 869'200'000, 1000}}};
  return r;
}
constexpr region make_us915() noexcept {
  region r = fixed_region();
  r.rates[0] = {125, 10, 11, 11};
  r.rates[1] = {125, 9, 53, 53};
  r.rates[2] = {125, 8, 125, 125};
  r.rates[3] = {125, 7, 242, 242};
  r.rates[4] = {500, 8, 242, 242};
  r.up_rates = 5;
  r.first_rates = 4;
  r.wide_rate = 4;
  r.narrow_first = 902'300'000;
  r.wide_first = 903'000'000;
  r.most_offset = 3;
  r.answer_base = 10;
  r.few_channels_power = 20;
  r.wide_power = 26;
  return r;
}
constexpr region make_au915() noexcept {
  region r = fixed_region();
  for (std::size_t i = 0; i < 6; ++i) {
    r.rates[i] = usual_rates[i];
  }
  r.rates[6] = {500, 8, 242, 242};
  r.up_rates = 7;
  r.first_rates = 6;
  r.wide_rate = 6;
  r.narrow_first = 915'200'000;
  r.wide_first = 915'900'000;
  r.most_offset = 5;
  r.answer_base = 8;
  r.has_time_limit = true;
  r.starts_with_time_limit = true;
  return r;
}
constexpr region make_as923(std::uint32_t lower_by) noexcept {
  region r = dynamic_region(923'200'000 - lower_by, 923'400'000 - lower_by, 0);
  r.rates[2].most = 115;
  r.rates[4].most = 242;
  r.lowest = 915'000'000;
  r.highest = 928'000'000;
  r.second_frequency = 923'200'000 - lower_by;
  r.second_rate = 2;
  r.most_offset = 7;
  r.faster_answers = true;
  r.has_time_limit = true;
  r.starts_with_time_limit = true;
  r.bands[0] = {915'000'000, 928'000'000, 100};
  return r;
}
constexpr region make_in865() noexcept {
  region r = dynamic_region(865'062'500, 865'402'500, 865'985'000);
  r.rates[6] = {};
  r.lowest = 865'000'000;
  r.highest = 867'000'000;
  r.second_frequency = 866'550'000;
  r.second_rate = 2;
  r.power = 30;
  r.power_steps = 10;
  r.most_offset = 7;
  r.faster_answers = true;
  return r;
}
constexpr region make_kr920() noexcept {
  region r = dynamic_region(922'100'000, 922'300'000, 922'500'000);
  r.rates[6] = {};
  r.rates[7] = {};
  r.up_rates = 6;
  r.answer_highest = 5;
  r.lowest = 920'900'000;
  r.highest = 923'300'000;
  r.step = 200'000;
  r.second_frequency = 921'900'000;
  r.power = 14;
  r.low_power_below = 922'100'000;
  r.low_power = 10;
  r.free_below = -65;
  r.listen_for = 6'000;
  return r;
}

} // namespace detail

inline constexpr region eu868 = detail::make_eu868(); ///< Europe, and much of Africa.
inline constexpr region us915 = detail::make_us915(); ///< North America.
inline constexpr region au915 = detail::make_au915(); ///< Australia, and much of South America.
/** @brief Asia, in four groups that are beside each other. Japan is in the first one, and has to listen before it
 * sends: copy it, and set `free_below` to -80 and `listen_for` to 5000. */
inline constexpr region as923_1 = detail::make_as923(0);
inline constexpr region as923_2 = detail::make_as923(1'800'000);
inline constexpr region as923_3 = detail::make_as923(6'600'000);
inline constexpr region as923_4 = detail::make_as923(5'900'000);
inline constexpr region in865 = detail::make_in865(); ///< India.
inline constexpr region kr920 = detail::make_kr920(); ///< Korea.

} // namespace reloco::lorawan
