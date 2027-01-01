// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// lorawan.hpp: messages of other implementations, the times at which it listens, each command of a network, what it
// does if nobody answers, loss of power, and thousands of steps with networks that say anything.

#include "lorawan_world.hpp"

#include <reloco/string_view.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <vector>

namespace {

using lorawan_test::answer;
using lorawan_test::heard;
using lorawan_test::network;
using lorawan_test::small_aes;
using reloco::array;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::span;
namespace lorawan = reloco::lorawan;
using lorawan::action_kind;
using lorawan::event_kind;

/** @brief AES of the crypto library if there is one, against the small one of the network. */
using blocks = std::conditional_t<reloco::detail::block_engine::supported, reloco::detail::block_engine, small_aes>;
using device = lorawan::device<blocks>;

std::vector<std::byte> unhex(std::string_view hex) {
  const auto digit = [](char c) noexcept { return static_cast<unsigned>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10); };
  std::vector<std::byte> out;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(static_cast<std::byte>(digit(hex.at(i)) << 4U | digit(hex.at(i + 1))));
  }
  return out;
}
lorawan::aes_key key_of(std::string_view hex) {
  const std::vector<std::byte> bytes = unhex(hex);
  lorawan::aes_key k{};
  k.as_span().copy_from(span<const std::byte>(bytes));
  return k;
}
span<std::byte> room(std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) noexcept { return span<std::byte>(v); }
span<const std::byte> view(const std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) noexcept {
  return span<const std::byte>(v);
}

TEST(Lorawan, ReadsMessagesOfOthers) { // the examples of the lora-packet library
  std::vector<std::byte> up = unhex("40f17dbe4900020001954378762b11ff0d");
  const auto f = lorawan::frame::parse(room(up));
  ASSERT_TRUE(f);
  EXPECT_EQ(f->type, lorawan::frame_type::unconfirmed_up);
  EXPECT_EQ(f->address, 0x49BE7DF1U);
  EXPECT_EQ(f->counter, 2U);
  EXPECT_EQ(f->port, std::uint8_t{1});
  const auto network_key = key_of("44024241ed4ce9a68c6a8bc055233fd3");
  EXPECT_TRUE(lorawan::is_authentic<blocks>(network_key, view(up), lorawan::direction::up, f->address, 2));
  EXPECT_FALSE(lorawan::is_authentic<blocks>(network_key, view(up), lorawan::direction::up, f->address, 3));
  EXPECT_FALSE(lorawan::is_authentic<blocks>(network_key, view(up), lorawan::direction::down, f->address, 2));
  EXPECT_TRUE(lorawan::encrypt<blocks>(key_of("ec925802ae430ca77fd3dd73cb2cc588"), f->payload, lorawan::direction::up,
                                       f->address, 2));
  EXPECT_EQ(reloco::string_view(f->payload.as_chars()), reloco::string_view("test"));

  const auto key = key_of("b6b53f4a168a7a88bdf7ea135ce9cfca");
  const std::vector<std::byte> joined = unhex("204dd85ae608b87fc4889970b7d2042c9e72959b0057aed6094b16003df12de145");
  std::vector<std::byte> copy = joined;
  const auto a = lorawan::read_join_accept<blocks>(key, room(copy));
  ASSERT_TRUE(a);
  EXPECT_EQ(a->nonce, 0xE5063AU);
  EXPECT_EQ(a->network, 0x13U);
  EXPECT_EQ(a->address, 0x26012E43U);
  EXPECT_EQ(a->second_rate, 3U);
  EXPECT_EQ(a->delay, 1U);
  ASSERT_TRUE(a->channels);
  EXPECT_EQ(lorawan::detail::get(a->channels->as_span().first(3)) * 100U, 867'100'000U);
  for (std::size_t i = 0; i < joined.size(); ++i) {
    std::vector<std::byte> damaged = joined;
    damaged.at(i) ^= std::byte{0x20};
    EXPECT_FALSE(lorawan::read_join_accept<blocks>(key, room(damaged)));
  }
  EXPECT_EQ(lorawan::read_join_accept<blocks>(key, room(copy).first(16)).error(), error::bad_message);
}

TEST(Lorawan, KnowsTheRegions) {
  EXPECT_EQ(lorawan::eu868.rates[5].airtime(20, true), 56'576U); // by the calculator of the maker of the chips
  EXPECT_EQ(lorawan::eu868.rates[0].airtime(64, true), 2'793'472U);
  EXPECT_EQ(lorawan::eu868.rates[7].airtime(20, true), 4'960U);
  EXPECT_EQ(lorawan::eu868.answer_rate(5, 2, false), 3U);
  EXPECT_EQ(lorawan::eu868.answer_rate(1, 5, false), 0U);
  EXPECT_EQ(lorawan::us915.answer_rate(0, 0, false), 10U);
  EXPECT_EQ(lorawan::us915.answer_rate(4, 0, false), 13U);
  EXPECT_EQ(lorawan::us915.answer_rate(0, 3, false), 8U);
  EXPECT_EQ(lorawan::au915.answer_rate(6, 5, false), 9U);
  EXPECT_EQ(lorawan::as923_1.answer_rate(3, 7, false), 5U);
  EXPECT_EQ(lorawan::as923_1.answer_rate(0, 0, true), 2U);
  EXPECT_EQ(lorawan::in865.answer_rate(5, 6, false), 5U);
  EXPECT_TRUE(lorawan::eu868.is_possible(868'100'000));
  EXPECT_FALSE(lorawan::eu868.is_possible(868'650'000)); // between two bands
  EXPECT_FALSE(lorawan::kr920.is_possible(922'150'000));
  EXPECT_EQ(lorawan::as923_2.channels[0], 921'400'000U);
  for (unsigned i = 0; i < 9; ++i) { // what the tables have to be for the rest of it
    const lorawan::region &r = lorawan_test::region_number(i);
    EXPECT_TRUE(r.is_possible(r.second_frequency));
    EXPECT_TRUE(r.rates[r.second_rate].exists());
    for (const std::uint32_t c : r.channels) {
      EXPECT_TRUE(c == 0 || r.is_possible(c));
    }
    for (std::uint8_t rate = 0; rate < r.up_rates; ++rate) {
      for (std::uint8_t offset = 0; offset <= r.most_offset; ++offset) {
        EXPECT_TRUE(r.rates[r.answer_rate(rate, offset, false)].exists());
        EXPECT_TRUE(r.rates[r.answer_rate(rate, offset, true)].exists());
      }
    }
  }
}

const lorawan::identity me{
    0x70B3'D57E'D000'0001, 0x0102'0304'0506'0708, {std::byte{0x2B}, std::byte{0x7E}, std::byte{0x15}, std::byte{0x16}}};

lorawan::settings with_sub_band(std::uint8_t n) noexcept {
  lorawan::settings s;
  s.sub_band = n;
  return s;
}

/** @brief A device, its network and the time between them. */
struct world {
  device node;
  network net{me.key};
  instant now = instant() + duration::from_secs(100);
  unsigned stores = 0;
  unsigned sent = 0; ///< How often something was transmitted.
  lorawan::radio last{};

  explicit world(const lorawan::region &where RELOCO_LIFETIMEBOUND, const lorawan::settings &with = {})
      : node(where, me, with) {}

  /** @brief Until something is to be sent; then it is, and that is what the result is. */
  std::vector<std::byte> transmit() {
    for (;;) {
      const auto a = node.poll(now);
      if (a.kind == action_kind::store) {
        ++stores;
        node.stored();
      } else if (a.kind == action_kind::wait) {
        EXPECT_GT(a.at, now);
        now = a.at;
      } else if (a.kind == action_kind::transmit) {
        const span<const std::byte> frame = node.frame();
        std::vector<std::byte> m(frame.begin(), frame.end());
        last = a.radio;
        now = now + duration::from_micros(a.radio.rate.airtime(m.size(), true));
        node.transmitted(now);
        ++sent;
        return m;
      } else {
        ADD_FAILURE() << "nothing to transmit";
        return {};
      }
    }
  }
  /** @brief Both windows pass. */
  event_kind silence() {
    for (unsigned i = 0; i < 2; ++i) {
      const auto a = node.poll(now);
      EXPECT_EQ(a.kind, action_kind::listen);
      now = a.at + duration::from_millis(50);
      const auto e = node.silence(now);
      if (i == 1) {
        return e.kind;
      }
      EXPECT_EQ(e.kind, event_kind::nothing);
    }
    return event_kind::nothing;
  }
  /** @brief @p m comes in the first window. The event refers to it. */
  lorawan::event hears(std::vector<std::byte> &m RELOCO_LIFETIMEBOUND, int snr = 7) {
    const auto a = node.poll(now);
    EXPECT_EQ(a.kind, action_kind::listen);
    now = a.at + duration::from_millis(100);
    return node.received(now, room(m), snr);
  }
  void join(std::uint8_t rates, const std::vector<std::byte> &list = {}) {
    ASSERT_TRUE(node.join());
    const std::vector<std::byte> request = transmit();
    std::vector<std::byte> accept = net.join(view(request), rates, 1, list);
    ASSERT_FALSE(accept.empty());
    const auto e = hears(accept);
    EXPECT_EQ(e.kind, event_kind::joined);
    EXPECT_TRUE(node.is_joined());
    now = now + duration::from_secs(1000); // the pause after a join
  }
  /** @brief Sends something, and gives what the network heard. */
  heard say(std::size_t size = 1, bool confirmed = false) {
    const std::vector<std::byte> payload(size, std::byte{0x42});
    const auto ok = size == 0 ? node.send_empty() : node.send(7, view(payload), confirmed);
    EXPECT_TRUE(ok) << static_cast<int>(ok ? error::invalid_state : ok.error());
    const std::vector<std::byte> m = transmit();
    const heard h = net.hear(view(m));
    EXPECT_TRUE(h.good);
    return h;
  }
  /** @brief The network sends commands; what the device says to them with the next message. */
  std::vector<std::byte> command(std::string_view hex) {
    (void)say();
    answer a;
    a.options = unhex(hex);
    std::vector<std::byte> m = net.say(a);
    EXPECT_EQ(hears(m).kind, event_kind::finished);
    now = now + duration::from_secs(4000);
    const heard h = say();
    while (silence() != event_kind::finished) { // the network wanted each one more than once
      (void)transmit();
    }
    now = now + duration::from_secs(4000);
    return h.options;
  }
};

TEST(Lorawan, JoinsAndTalks) {
  world w(lorawan::eu868);
  EXPECT_EQ(w.node.send(1, {}).error(), error::not_connected);
  EXPECT_EQ(w.node.poll(w.now).kind, action_kind::nothing);
  ASSERT_TRUE(w.node.join());
  EXPECT_EQ(w.node.join().error(), error::busy);
  const std::vector<std::byte> request = w.transmit();
  EXPECT_EQ(w.stores, 1U); // the nonce, before it is used
  EXPECT_EQ(w.last.rate.spreading, 7U);
  EXPECT_EQ(w.last.power, 16);
  EXPECT_TRUE(w.last.up);
  const instant sent = w.now;

  auto a = w.node.poll(w.now); // after 5 seconds on the same channel, in the middle of the preamble
  EXPECT_EQ(a.kind, action_kind::listen);
  EXPECT_EQ(a.radio.frequency, w.last.frequency);
  EXPECT_FALSE(a.radio.up);
  EXPECT_EQ(a.symbols, 24U); // 4 of 1.024 ms, and twice 10 ms
  EXPECT_EQ((a.at - sent).as_micros(), 5'000'000U + 4096U - 12'288U);
  EXPECT_EQ(w.node.silence(a.at).kind, event_kind::nothing);
  a = w.node.poll(w.now); // after 6 on the other one
  EXPECT_EQ(a.radio.frequency, 869'525'000U);
  EXPECT_EQ(a.radio.rate.spreading, 12U);
  EXPECT_EQ((a.at - sent).as_micros(), 6'000'000U + 4U * 32'768U - 3U * 32'768U);

  // Channels for 867.1 to 867.9 MHz; the first window is one rate slower and 2 seconds later, the second has rate 3.
  std::vector<std::byte> accept = w.net.join(view(request), 0x13, 2, unhex("184f84e85684b85e84886684586e8400"));
  ASSERT_FALSE(accept.empty());
  w.now = a.at;
  EXPECT_EQ(w.node.received(w.now, room(accept), 5).kind, event_kind::joined);
  EXPECT_EQ(w.node.state().address, w.net.address);
  EXPECT_EQ(w.node.state().channels[7].frequency, 867'900'000U);
  EXPECT_EQ(w.node.state().mask[0], 0xFFU);
  EXPECT_EQ(w.node.room(), 242U);

  const heard h = w.say(12);
  EXPECT_EQ(h.counter, 0U);
  EXPECT_EQ(h.port, 7);
  EXPECT_EQ(h.payload, std::vector<std::byte>(12, std::byte{0x42}));
  EXPECT_EQ(w.node.send(1, {}).error(), error::busy);
  a = w.node.poll(w.now);
  EXPECT_EQ(a.radio.rate.spreading, 8U); // 7, and one slower
  answer back;
  back.port = 20;
  back.payload = unhex("c0ffee");
  back.more = true;
  std::vector<std::byte> m = w.net.say(back);
  const auto e = w.hears(m);
  EXPECT_EQ(e.kind, event_kind::finished);
  EXPECT_EQ(e.port, std::uint8_t{20});
  EXPECT_EQ(std::vector<std::byte>(e.payload.begin(), e.payload.end()), back.payload);
  EXPECT_TRUE(e.more);
  EXPECT_FALSE(e.acknowledged);

  EXPECT_EQ(w.node.send(0, {}).error(), error::invalid_argument);
  EXPECT_EQ(w.node.send(224, {}).error(), error::invalid_argument);
  const std::vector<std::byte> large(243);
  EXPECT_EQ(w.node.send(1, view(large)).error(), error::message_too_large);
  EXPECT_EQ(w.say(242).counter, 1U);
}

TEST(Lorawan, JoinsAgainSlower) {
  world w(lorawan::eu868);
  for (const unsigned spreading : {7U, 8U, 9U, 10U, 11U, 12U, 7U}) {
    ASSERT_TRUE(w.node.join());
    (void)w.transmit();
    EXPECT_EQ(w.last.rate.spreading, spreading);
    EXPECT_EQ(w.silence(), event_kind::not_joined);
  }
  // One hour is not over, so 1 %: the one before was 1.48 seconds long.
  EXPECT_GE((w.now - instant()).as_secs(), 100U + 148U + 74U + 37U);
  EXPECT_EQ(w.stores, 7U);
}

TEST(Lorawan, JoinsWith72Channels) {
  world all(lorawan::us915);
  array<bool, 16> seen{};
  for (unsigned i = 0; i < 16; ++i) {
    ASSERT_TRUE(all.node.join());
    (void)all.transmit();
    const std::uint32_t f = all.last.frequency;
    const bool wide = all.last.rate.bandwidth == 500;
    seen[wide ? 8U + (f - 903'000'000U) / 1'600'000U : (f - 902'300'000U) / 1'600'000U] = true;
    EXPECT_EQ(all.silence(), event_kind::not_joined);
  }
  for (const bool one : seen) {
    EXPECT_TRUE(one); // each 8 channels, and each wide one
  }
  world second(lorawan::us915, with_sub_band(2));
  second.join(0x08);
  EXPECT_EQ(second.node.state().mask, (array<std::uint16_t, 5>{0xFF00, 0, 0, 0, 2}));
  (void)second.say();
  EXPECT_GE(second.last.frequency, 903'900'000U);
  EXPECT_LE(second.last.frequency, 905'300'000U);
  EXPECT_EQ(second.last.power, 20); // as it is on fewer than 50 channels
  const auto a = second.node.poll(second.now);
  EXPECT_EQ((a.radio.frequency - 923'300'000U) / 600'000U, (second.last.frequency - 903'900'000U) / 200'000U);
  EXPECT_EQ(a.radio.rate.bandwidth, 500U);
  EXPECT_EQ(a.radio.rate.spreading, 10U);

  world list(lorawan::us915);
  list.join(0x08, unhex("00ff0000000000000200000000000001"));
  EXPECT_EQ(list.node.state().mask, (array<std::uint16_t, 5>{0xFF00, 0, 0, 0, 2}));
}

TEST(Lorawan, AnOldAnswerDoesNotJoin) {
  world w(lorawan::eu868);
  w.join(0);
  ASSERT_TRUE(w.node.join());
  const std::vector<std::byte> request = w.transmit();
  --w.net.nonce;
  std::vector<std::byte> again = w.net.join(view(request), 0, 1);
  EXPECT_EQ(w.hears(again).kind, event_kind::nothing);
  const auto a = w.node.poll(w.now);
  EXPECT_EQ(w.node.silence(a.at).kind, event_kind::not_joined);
  EXPECT_FALSE(w.node.is_joined());
}

TEST(Lorawan, ObeysTheNetwork) {
  world w(lorawan::eu868);
  w.join(0);
  const auto is = [](const std::vector<std::byte> &got, std::string_view hex) { return got == unhex(hex); };
  // LinkADRReq: rate 3, 4 dB less, channels 1 and 2, each message twice
  EXPECT_TRUE(is(w.command("0332030002"), "0307"));
  EXPECT_EQ(w.node.state().rate, 3U);
  EXPECT_EQ(w.node.state().mask[0], 3U);
  EXPECT_EQ(w.node.state().repeats, 2U);
  EXPECT_EQ(w.last.power, 12);
  EXPECT_TRUE(is(w.command("0332080001"), "0304")); // a channel that there is not, and so no rate either
  EXPECT_TRUE(is(w.command("033f070001"), "0307"));
  EXPECT_EQ(w.node.state().power, 2U);              // 15: as it was
  EXPECT_TRUE(is(w.command("033c070001"), "0303")); // no such power
  EXPECT_TRUE(is(w.command("03e0070001"), "0305")); // no such rate
  EXPECT_TRUE(is(w.command("0350010001"
                           "0350060001"),
                 "03070307")); // both are one
  EXPECT_EQ(w.node.state().mask[0], 6U);
  // DutyCycleReq, DevStatusReq, and something unknown after which nothing counts
  w.node.set_battery(200);
  EXPECT_TRUE(is(w.command("0402"
                           "06"
                           "80"
                           "0400"),
                 "04"
                 "06c807"));
  EXPECT_EQ(w.node.state().duty, 2U);
  EXPECT_TRUE(is(w.command("0400"), "04"));
  // RXParamSetupReq: 869.525 MHz, one slower, rate 3; a frequency between the bands; no such offset
  EXPECT_TRUE(is(w.command("0513d2ad84"), "0507"));
  EXPECT_EQ(w.node.state().second_rate, 3U);
  EXPECT_EQ(w.node.state().offset, 1U);
  EXPECT_TRUE(is(w.command("0503a48b84"), "0506"));
  EXPECT_TRUE(is(w.command("0563d2ad84"), "0503"));
  EXPECT_EQ(w.node.state().offset, 1U);
  // NewChannelReq: 867.1 MHz; not the first ones; away with it
  EXPECT_TRUE(is(w.command("0703184f8450"), "0703"));
  EXPECT_EQ(w.node.state().channels[3].frequency, 867'100'000U);
  EXPECT_EQ(w.node.state().channels[3].fastest, 5U);
  EXPECT_TRUE(is(w.command("0701184f8450"), "0700"));
  EXPECT_TRUE(is(w.command("0704184f8405"), "0701")); // from 5 to 0
  // DlChannelReq
  EXPECT_TRUE(is(w.command("0a03e85684"), "0a03"));
  EXPECT_EQ(w.node.state().channels[3].answers, 867'300'000U);
  EXPECT_TRUE(is(w.command("0a09e85684"), "0a01"));
  EXPECT_TRUE(is(w.command("070300000050"), "0703"));
  EXPECT_EQ(w.node.state().mask[0] & 8U, 0U);
  // RXTimingSetupReq
  EXPECT_TRUE(is(w.command("0803"), "08"));
  EXPECT_EQ(w.node.state().delay, 3U);
  EXPECT_TRUE(is(w.command("0935"), "")); // not in Europe
  const lorawan::state stored = w.node.state();
  EXPECT_TRUE(w.node.resume(stored));
}

TEST(Lorawan, ObeysWith72Channels) {
  lorawan::settings s;
  s.most_power = 30;
  world w(lorawan::us915, s);
  w.join(0x08);
  EXPECT_EQ(w.command("0330020070"
                      "0330ff0001"),
            unhex("03070307")); // the usual way to one group of 8
  EXPECT_EQ(w.node.state().mask, (array<std::uint16_t, 5>{0xFF, 0, 0, 0, 2}));
  EXPECT_EQ(w.command("0330030051"), unhex("0307")); // by groups
  EXPECT_EQ(w.node.state().mask, (array<std::uint16_t, 5>{0xFFFF, 0, 0, 0, 3}));
  EXPECT_EQ(w.command("0340010071"), unhex("0307")); // only a wide one
  EXPECT_EQ(w.node.state().rate, 4U);
  EXPECT_EQ(w.last.rate.bandwidth, 500U);
  EXPECT_EQ(w.last.power, 26);
  EXPECT_EQ(w.command("0330010071"), unhex("0304")); // no narrow channel, so not that rate
  EXPECT_EQ(w.command("0330ff0061"), unhex("0307")); // all
  EXPECT_EQ(w.last.power, 30);
  EXPECT_EQ(w.command("0703184f8450"
                      "0a03e85684"
                      "06"),
            unhex("06ff07")); // not with these channels
}

TEST(Lorawan, TimeLimit) {
  world w(lorawan::as923_1);
  w.join(0x02);
  EXPECT_EQ(w.node.state().rate, 5U);
  EXPECT_EQ(w.command("0300030001"), unhex("0305")); // too slow for 400 ms
  EXPECT_EQ(w.command("0905"), unhex("09"));         // no limit, 16 dBm
  EXPECT_EQ(w.command("0300030001"), unhex("0307"));
  EXPECT_EQ(w.node.room(), 51U);
  EXPECT_EQ(w.command("0934"), unhex("09"));
  EXPECT_EQ(w.node.state().rate, 2U);
  EXPECT_EQ(w.node.room(), 11U);
  EXPECT_EQ(w.last.power, 14);
}

TEST(Lorawan, AnswersUntilTheNetworkKnows) {
  world w(lorawan::eu868);
  w.join(0);
  (void)w.say();
  answer a;
  a.options = unhex("0803"
                    "06");
  a.confirmed = true;
  std::vector<std::byte> m = w.net.say(a);
  const auto e = w.hears(m, -40);
  EXPECT_TRUE(e.wants_answer);
  EXPECT_EQ(w.node.room(), 242U - 4U);
  heard h = w.say(0);
  EXPECT_EQ(h.options, unhex("08"
                             "06ff20")); // at most 32 dB too weak
  EXPECT_TRUE(h.acknowledges);
  EXPECT_EQ(h.port, -1);
  EXPECT_EQ(w.silence(), event_kind::finished);
  h = w.say();
  EXPECT_EQ(h.options, unhex("08")); // that one again, as the network may not have heard it
  EXPECT_FALSE(h.acknowledges);
  m = w.net.say({});
  EXPECT_FALSE(w.hears(m).wants_answer);
  EXPECT_TRUE(w.say().options.empty());
}

TEST(Lorawan, AsksTheNetwork) {
  world w(lorawan::eu868);
  w.join(0);
  w.node.ask_link();
  w.node.ask_time();
  EXPECT_EQ(w.say().options, unhex("020d"));
  const instant sent = w.now;
  answer a;
  a.port = 0; // commands can also come like this
  a.payload = unhex("021403"
                    "0d8096984080");
  std::vector<std::byte> m = w.net.say(a);
  const auto e = w.hears(m);
  EXPECT_FALSE(e.port);
  ASSERT_TRUE(e.link && e.time);
  EXPECT_EQ(e.link->margin, 20U);
  EXPECT_EQ(e.link->gateways, 3U);
  EXPECT_EQ(e.time->seconds, 0x40989680U);
  EXPECT_EQ(e.time->fraction, 0x80U);
  EXPECT_EQ(e.time->at, sent);
  EXPECT_TRUE(w.say().options.empty());
}

TEST(Lorawan, RepeatsUntilAcknowledged) {
  lorawan::settings s;
  s.tries = 4;
  world w(lorawan::eu868, s);
  w.join(0);
  const unsigned before = w.sent;
  const heard first = w.say(3, true);
  EXPECT_TRUE(first.confirmed);
  for (unsigned i = 0; i < 3; ++i) {
    EXPECT_EQ(w.silence(), event_kind::nothing);
    const std::vector<std::byte> again = w.transmit();
    EXPECT_EQ(w.net.hear(view(again)).counter, first.counter); // the same again
  }
  EXPECT_EQ(w.silence(), event_kind::finished);
  EXPECT_EQ(w.sent - before, 4U);

  (void)w.say(3, true);
  answer no; // something else comes, but no acknowledgement
  no.port = 2;
  std::vector<std::byte> m = w.net.say(no);
  EXPECT_EQ(w.hears(m).kind, event_kind::message);
  (void)w.transmit();
  answer yes;
  yes.acknowledges = true;
  m = w.net.say(yes);
  const auto e = w.hears(m);
  EXPECT_EQ(e.kind, event_kind::finished);
  EXPECT_TRUE(e.acknowledged);
}

TEST(Lorawan, TakesNothingTwiceOrFromOthers) {
  world w(lorawan::eu868);
  w.join(0);
  (void)w.say();
  answer a;
  a.port = 1;
  a.payload = unhex("01");
  const std::vector<std::byte> original = w.net.say(a);
  std::vector<std::byte> m = original;
  EXPECT_EQ(w.hears(m).kind, event_kind::finished);
  (void)w.say();
  m = original;
  EXPECT_EQ(w.hears(m).kind, event_kind::nothing); // the second window is next
  (void)w.node.poll(w.now);
  EXPECT_EQ(w.node.silence(w.now).kind, event_kind::finished);
  (void)w.say();
  m = w.net.say(a);
  for (std::size_t i = 0; i < m.size(); ++i) {
    std::vector<std::byte> damaged = m;
    damaged.at(i) ^= std::byte{1};
    world other(lorawan::eu868);
    other.node.use_session(w.net.address, w.net.keys);
    other.net = w.net;
    other.net.up = 0;
    (void)other.say();
    EXPECT_EQ(other.hears(damaged).kind, event_kind::nothing);
  }
  EXPECT_EQ(w.hears(m).kind, event_kind::finished);
  w.net.down = 0x1'0005; // many were lost
  (void)w.say();
  m = w.net.say(a);
  EXPECT_EQ(w.hears(m).kind, event_kind::nothing); // only the lower half is in it, which is taken as 5
  (void)w.node.poll(w.now);
  EXPECT_EQ(w.node.silence(w.now).kind, event_kind::finished);
  w.net.down = 0xFFFF;
  (void)w.say();
  m = w.net.say(a);
  EXPECT_EQ(w.hears(m).kind, event_kind::finished);
  (void)w.say();
  m = w.net.say(a); // 0x10000
  EXPECT_EQ(w.hears(m).kind, event_kind::finished);
  EXPECT_EQ(w.node.state().down, 0x1'0001U);
}

TEST(Lorawan, GoesSlowerIfNobodyAnswers) {
  world w(lorawan::eu868);
  w.join(0);
  EXPECT_EQ(w.command("0352070001"), unhex("0307"));
  (void)w.say();
  std::vector<std::byte> m = w.net.say({});
  (void)w.hears(m);
  for (unsigned n = 0; n < 64 + 32 * 8; ++n) {
    w.now = w.now + duration::from_secs(1000);
    const heard h = w.say();
    EXPECT_EQ(h.asks, n >= 64) << n;
    EXPECT_EQ(w.silence(), event_kind::finished);
    const unsigned steps = n + 1U < 96 ? 0U : (n + 1U - 64U) / 32U;
    EXPECT_EQ(w.node.state().power, steps == 0 ? 2U : 0U) << n;
    EXPECT_EQ(w.node.state().rate, steps < 2 ? 5U : steps > 6 ? 0U : 6U - steps) << n;
  }
}

TEST(Lorawan, KeepsToItsPartOfTheTime) {
  world w(lorawan::eu868);
  w.join(0);
  const instant start = w.now;
  std::uint64_t took = 0;
  for (unsigned n = 0; n < 50; ++n) {
    (void)w.say(200);
    took += w.last.rate.airtime(213, true);
    EXPECT_EQ(w.silence(), event_kind::finished);
  }
  EXPECT_GE((w.now - start).as_micros(), took * 98U); // all three channels are in one band
}

/** @brief Sends @p count messages that nobody answers, and gives how often something was stored. */
unsigned run(device &node, network &net, instant &now, lorawan::state &flash, unsigned count) {
  unsigned stores = 0;
  for (unsigned n = 0; n < count; ++n) {
    const array<std::byte, 1> payload{};
    EXPECT_TRUE(node.send(1, payload));
    for (;;) {
      const auto a = node.poll(now);
      now = std::max(now, a.at);
      if (a.kind == action_kind::store) {
        flash = node.state();
        node.stored();
        ++stores;
      } else if (a.kind == action_kind::transmit) {
        const heard h = net.hear(node.frame());
        EXPECT_TRUE(h.good);
        node.transmitted(now);
      } else if (a.kind == action_kind::listen && node.silence(now).kind == event_kind::finished) {
        break;
      }
    }
  }
  return stores;
}

TEST(Lorawan, LosesPower) {
  world w(lorawan::eu868);
  lorawan::state flash{};
  w.join(0);
  EXPECT_LE(run(w.node, w.net, w.now, flash, 200), 4U);
  const std::uint32_t used = w.net.up;
  device again(lorawan::eu868, me);
  ASSERT_TRUE(again.resume(flash));
  EXPECT_TRUE(again.is_joined());
  EXPECT_LE(run(again, w.net, w.now, flash, 1), 1U);
  EXPECT_GT(w.net.up, used); // a counter that was never used
  EXPECT_LE(w.net.up, used + 65U);

  lorawan::state bad = flash;
  bad.rate = 9;
  EXPECT_EQ(again.resume(bad).error(), error::invalid_argument);
  bad = flash;
  bad.mask[0] = 0x8000;
  EXPECT_EQ(again.resume(bad).error(), error::invalid_argument);
  device elsewhere(lorawan::us915, me);
  EXPECT_EQ(elsewhere.resume(flash).error(), error::invalid_argument);
}

TEST(Lorawan, ListensAlways) { // class C
  lorawan::settings s;
  s.always_listening = true;
  world w(lorawan::eu868, s);
  w.join(0);
  (void)w.node.poll(w.now); // to store
  w.node.stored();
  auto a = w.node.poll(w.now);
  EXPECT_EQ(a.kind, action_kind::listen);
  EXPECT_EQ(a.symbols, 0U);
  EXPECT_FALSE(a.until);
  EXPECT_EQ(a.radio.frequency, 869'525'000U);
  answer say;
  say.port = 4;
  std::vector<std::byte> m = w.net.say(say);
  EXPECT_EQ(w.node.received(w.now, room(m), 1).kind, event_kind::message);

  (void)w.say(1, true);
  const instant sent = w.now;
  a = w.node.poll(w.now); // until the first window
  EXPECT_EQ(a.symbols, 0U);
  ASSERT_TRUE(a.until);
  EXPECT_LT((*a.until - sent).as_millis(), 1000U);
  say.acknowledges = true;
  m = w.net.say(say);
  const auto e = w.node.received(w.now, room(m), 1); // and it is there already
  EXPECT_EQ(e.kind, event_kind::finished);
  EXPECT_TRUE(e.acknowledged);
  EXPECT_TRUE(w.node.is_idle());
}

TEST(Lorawan, ListensBeforeItSends) {
  world w(lorawan::kr920);
  ASSERT_TRUE(w.node.join());
  unsigned tries = 0;
  while (tries < 10) {
    const auto a = w.node.poll(w.now);
    w.now = std::max(w.now, a.at);
    if (a.kind == action_kind::store) {
      w.node.stored();
    } else if (a.kind == action_kind::transmit) {
      EXPECT_EQ(a.radio.free_below, -65);
      EXPECT_EQ(a.radio.listen_for, 6000U);
      EXPECT_EQ(a.radio.power, 14);
      w.node.busy(w.now);
      ++tries;
    } else {
      ASSERT_EQ(a.kind, action_kind::wait);
      EXPECT_LE((a.at - w.now).as_millis(), 220U);
    }
  }
}

TEST(Lorawan, AnyNetwork) {
  for (unsigned seed = 0; seed < 900; ++seed) {
    reloco::xoshiro256ss r(seed);
    auto next = [&r](unsigned n) mutable { return static_cast<unsigned>(r.next() % n); };
    lorawan::settings s;
    s.adaptive = seed % 4U != 0;
    s.always_listening = seed % 5U == 0;
    s.sub_band = static_cast<std::uint8_t>(seed / 9U % 9U);
    s.tries = static_cast<std::uint8_t>(1U + seed % 15U);
    const char *wrong = lorawan_test::run_world<blocks>(lorawan_test::region_number(seed), s, 150, next);
    ASSERT_EQ(wrong, nullptr) << seed << ": " << wrong;
  }
}

} // namespace
