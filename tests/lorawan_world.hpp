// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// A device of lorawan.hpp, its radio, time and a network that does what numbers from somewhere say: for the test with
// many random networks, and for the fuzzer. It checks what has to be true whatever the network wants.

#include "lorawan_network.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace lorawan_test {

using reloco::duration;
using reloco::instant;
using reloco::optional;

inline const lorawan::region &region_number(unsigned i) noexcept {
  switch (i % 9U) {
  case 0:
    return lorawan::eu868;
  case 1:
    return lorawan::us915;
  case 2:
    return lorawan::au915;
  case 3:
    return lorawan::as923_1;
  case 4:
    return lorawan::as923_2;
  case 5:
    return lorawan::as923_3;
  case 6:
    return lorawan::as923_4;
  case 7:
    return lorawan::in865;
  default:
    return lorawan::kr920;
  }
}

/** @brief Runs for @p steps steps. @p next gives numbers below its argument. What is wrong, or null. */
template <typename Blocks, typename Next>
const char *run_world(const lorawan::region &where, const lorawan::settings &with, unsigned steps, Next &&next) {
  const lorawan::identity me{0x0102'0304'0506'0708, 0x1112, {std::byte{1}, std::byte{2}}};
  network net(me.key);
  reloco::optional<lorawan::device<Blocks>> node;
  node.emplace(where, me, with);
  optional<lorawan::state> flash{};
  instant now = instant() + duration::from_secs(1000);
  std::vector<std::byte> air; // what the network says in the next window
  std::vector<int> nonces;
  optional<std::uint32_t> last_counter;
  bool repeats = false;
  array<std::uint64_t, lorawan::region::most_bands> used{}; // microseconds
  const instant start = now;

  for (unsigned step = 0; step < steps; ++step) {
    const lorawan::action a = node->poll(now);
    switch (a.kind) {
    case lorawan::action_kind::nothing:
      if (!node->is_joined()) {
        if (!node->join()) {
          return "join was refused";
        }
      } else {
        const std::size_t room = node->room();
        const std::vector<std::byte> payload(room == 0 ? 0 : std::size_t{next(static_cast<unsigned>(room))} + 1U,
                                             std::byte{0x5A});
        if (next(8) == 0) {
          node->ask_time();
          node->ask_link();
        }
        const std::size_t after = node->room();
        const auto ok =
            after < payload.size() ? node->send_empty() : node->send(5, span<const std::byte>(payload), next(4) == 0);
        if (!ok) {
          return "send was refused";
        }
      }
      repeats = false;
      break;
    case lorawan::action_kind::wait:
      if (a.at <= now) {
        return "it waits for the past";
      }
      now = a.at;
      break;
    case lorawan::action_kind::store:
      flash = node->state();
      node->stored();
      break;
    case lorawan::action_kind::transmit: {
      const span<const std::byte> sent = node->frame();
      const std::vector<std::byte> copy(sent.begin(), sent.end());
      const span<const std::byte> m(copy);
      const std::uint64_t took = a.radio.rate.airtime(m.size(), true);
      if (!a.radio.up || !a.radio.rate.exists() || a.radio.power > with.most_power) {
        return "an impossible rate or power";
      }
      if (!where.is_fixed && !where.is_possible(a.radio.frequency)) {
        return "a frequency that is not allowed";
      }
      if (where.is_fixed &&
          (a.radio.frequency < where.narrow_first || a.radio.frequency - where.narrow_first > 13'000'000)) {
        return "a frequency that is not allowed";
      }
      if (where.free_below != 0 && next(4) == 0) {
        node->busy(now);
        break;
      }
      const std::size_t band = where.band_of(a.radio.frequency);
      if (band < used.size()) {
        used[band] += took;
        // over all the time, and one message more
        const std::uint64_t part = where.bands[band].part;
        const std::uint64_t all = reloco::saturating_add((now - start).as_micros() / part, std::uint64_t{2'800'000});
        if (used[band] > reloco::saturating_add(all, took)) {
          return "it sends for too long";
        }
      }
      now = now + duration::from_micros(took);
      node->transmitted(now);
      air.clear();
      if (m.size() == 23 && (m[0] == std::byte{0})) {
        const auto asked = static_cast<int>(lorawan::detail::get(m.subspan(17, 2)));
        for (const int old : nonces) {
          if (old == asked) {
            return "a nonce was used twice";
          }
        }
        nonces.push_back(asked);
        last_counter = reloco::nullopt;
        const unsigned how = next(4);
        if (how != 0) {
          std::vector<std::byte> list;
          if (how == 2) {
            for (unsigned i = 0; i < 15; ++i) {
              list.push_back(static_cast<std::byte>(next(256)));
            }
            list.push_back(static_cast<std::byte>(where.is_fixed ? 1 : 0));
          }
          const unsigned rates = how == 3 ? next(256) : where.second_rate;
          air = net.join(m, static_cast<std::uint8_t>(rates), static_cast<std::uint8_t>(next(16)), list);
          if (air.empty()) {
            return "a bad request to join";
          }
        }
        break;
      }
      const heard h = net.hear(m);
      if (!h.good) {
        return "a message that is not good";
      }
      if (last_counter && (h.counter < *last_counter || (h.counter == *last_counter && !repeats))) {
        return "a counter was used twice";
      }
      last_counter = h.counter;
      repeats = true;
      if (h.payload.size() + h.options.size() > a.radio.rate.most) {
        return "a message that is too long";
      }
      if (next(3) != 0) {
        answer say;
        const unsigned count = next(4);
        std::vector<std::byte> commands;
        for (unsigned i = 0; i < count; ++i) {
          constexpr array<std::uint8_t, 12> sizes{1, 1, 3, 5, 2, 5, 1, 6, 2, 2, 5, 1};
          const unsigned kind = next(4) == 0 ? 3U : next(14);
          commands.push_back(static_cast<std::byte>(kind));
          const unsigned size = kind < 12 ? sizes[kind] : kind == 13 ? 6U : 1U;
          for (unsigned b = 1; b < size; ++b) {
            commands.push_back(static_cast<std::byte>(next(256)));
          }
        }
        if (commands.size() <= 15 && next(4) != 0) {
          say.options = commands;
          say.port = next(2) == 0 ? -1 : 9;
          say.payload.assign(say.port < 0 ? 0 : next(20), std::byte{0x77});
        } else {
          say.port = 0;
          say.payload = commands;
        }
        say.confirmed = next(3) == 0;
        say.acknowledges = h.confirmed && next(2) == 0;
        air = net.say(say);
        if (next(8) == 0) {
          air.at(next(static_cast<unsigned>(air.size()))) ^= std::byte{4};
        }
      }
      break;
    }
    case lorawan::action_kind::listen: {
      if (a.radio.up || !a.radio.rate.exists() || a.radio.frequency == 0) {
        return "it cannot listen like that";
      }
      if (a.symbols == 0) { // all the time
        if (!a.until) {
          std::vector<std::byte> m;
          if (next(4) == 0) {
            answer say;
            say.port = 3;
            m = net.say(say);
            const auto e = node->received(now, span<std::byte>(m), 5);
            if (e.kind != lorawan::event_kind::message || e.port != std::uint8_t{3}) {
              return "a message was not taken";
            }
            break;
          }
          now = now + duration::from_secs(1);
          const std::size_t room = node->room();
          const std::vector<std::byte> payload(std::min<std::size_t>(room, 1), std::byte{1});
          const auto ok = room == 0 ? node->send_empty() : node->send(1, span<const std::byte>(payload));
          if (!ok && ok.error() != reloco::error::busy) {
            return "send was refused";
          }
          repeats = false;
        } else {
          if (*a.until <= now) {
            return "it listens until the past";
          }
          now = *a.until;
        }
        break;
      }
      now = std::max(now, a.at) + duration::from_micros(std::uint64_t{a.symbols} * a.radio.rate.symbol());
      lorawan::event e;
      std::vector<std::byte> m;
      if (!air.empty() && next(2) == 0) {
        m = air;
        air.clear();
        e = node->received(now, span<std::byte>(m), static_cast<int>(next(40)) - 20);
      } else {
        e = node->silence(now);
      }
      if (e.kind == lorawan::event_kind::joined && !node->is_joined()) {
        return "joined, but not";
      }
      break;
    }
    }
    if (next(64) == 0) { // no power for a moment
      now = now + duration::from_secs(4'000);
      node.emplace(where, me, with);
      if (flash && !node->resume(*flash)) {
        return "what was stored is not possible";
      }
      used = {}; // it cannot know; the pause was long enough
      repeats = false;
    }
  }
  return nullptr;
}

} // namespace lorawan_test
