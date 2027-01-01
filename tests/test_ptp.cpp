// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ptp.hpp: messages, and whole networks of clocks that run at different speeds.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/property.hpp>
#include <reloco/ptp.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <utility>
#include <vector>

namespace {

namespace ptp = reloco::ptp;
namespace property = reloco::property;
using reloco::array;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::span;
using bytes = std::vector<std::byte>;

constexpr std::int64_t second = 1'000'000'000;
constexpr std::int64_t start_of_time = 1'798'700'000 * second;

ptp::clock_identity identity(std::uint8_t n) { return ptp::clock_identity::from_mac({{2, 0, 0, 0, 0, n}}); }
bytes to_bytes(span<const std::byte> s) {
  bytes b;
  for (const std::byte v : s) {
    b.push_back(v);
  }
  return b;
}
span<const std::byte> view(const bytes &b RELOCO_LIFETIMEBOUND) { return {b.data(), b.size()}; }
bytes from_hex(const char *text) {
  bytes b;
  RELOCO_UNSAFE("a literal of pairs of digits") {
    for (; *text != 0; text += 2) {
      const char pair[3] = {text[0], text[1], 0};
      b.push_back(static_cast<std::byte>(std::strtoul(pair, nullptr, 16)));
    }
  }
  return b;
}

TEST(Ptp, Messages) {
  // An announcement and a follow_up, by hand from the tables of the standard.
  ptp::message a;
  a.type = ptp::message_type::announce;
  a.domain = 5;
  a.from = {identity(9), 2};
  a.sequence = 0x1234;
  a.log_interval = 1;
  a.about.priority1 = 100;
  a.about.clock_class = 6;
  a.about.accuracy = 0x21;
  a.about.variance = 0x4E5D;
  a.about.priority2 = 127;
  a.about.grandmaster = identity(7);
  a.about.steps_removed = 1;
  a.about.source = 0x20;
  a.about.utc_offset_valid = true;
  a.about.traceable = true;
  const auto out = ptp::write_message(a);
  EXPECT_FALSE(out.event);
  EXPECT_EQ(to_bytes(out.bytes()), from_hex("0b0200400500003c000000000000000000000000020000fffe0000090002123405"
                                            "01000000000000000000000025006406214e5d7f020000fffe000007000120"));
  ptp::message f;
  f.type = ptp::message_type::follow_up;
  f.correction = -3 * 65536;
  f.time = 0x1'0000'0002 * second + 5;
  const auto written = ptp::write_message(f);
  EXPECT_EQ(to_bytes(written.bytes()), from_hex("0802002c00000000fffffffffffd000000000000000000000000000000010000027f"
                                                "00010000000200000005"));
  const auto r = ptp::read_message(written.bytes());
  ASSERT_TRUE(r);
  EXPECT_EQ(r->correction_nanos(), -3);
  EXPECT_EQ(r->time, f.time);
}

TEST(Ptp, MessagesComeBackTheSame) {
  array<std::uint64_t, 256> choices{};
  const auto held = property::check(choices, [](property::source &any) noexcept {
    ptp::message m;
    constexpr array<ptp::message_type, 5> types{{ptp::message_type::sync, ptp::message_type::delay_request,
                                                 ptp::message_type::follow_up, ptp::message_type::delay_response,
                                                 ptp::message_type::announce}};
    m.type = any.pick(types.as_span());
    m.domain = any.any<std::uint8_t>();
    m.two_step = any.boolean();
    m.alternate = any.boolean();
    m.correction = any.any<std::int64_t>();
    m.from = {identity(any.any<std::uint8_t>()), any.any<std::uint16_t>()};
    m.sequence = any.any<std::uint16_t>();
    m.log_interval = any.any<std::int8_t>();
    m.time = any.in<std::int64_t>(0, (std::int64_t{1} << 33) * second - 1);
    m.to = {identity(any.any<std::uint8_t>()), any.any<std::uint16_t>()};
    m.about.leap = any.in<std::int8_t>(-1, 1);
    m.about.utc_offset = any.any<std::int16_t>();
    m.about.steps_removed = any.any<std::uint16_t>();
    const auto out = ptp::write_message(m);
    const auto r = ptp::read_message(out.bytes());
    if (!r || ptp::read_message(out.bytes().first(out.size - 1))) {
      return false;
    }
    const bool same = r->type == m.type && r->domain == m.domain && r->two_step == m.two_step &&
                      r->alternate == m.alternate && r->correction == m.correction && r->from == m.from &&
                      r->sequence == m.sequence && r->log_interval == m.log_interval && r->time == m.time;
    const bool to = m.type != ptp::message_type::delay_response || r->to == m.to;
    const bool about = m.type != ptp::message_type::announce ||
                       (r->about.leap == m.about.leap && r->about.utc_offset == m.about.utc_offset &&
                        r->about.steps_removed == m.about.steps_removed);
    return same && to && about;
  });
  EXPECT_TRUE(held);
}

TEST(Ptp, OtherMessages) {
  bytes m = to_bytes(ptp::write_message({}).bytes());
  const auto error_with = [&m](std::size_t at, std::uint8_t v) {
    bytes changed = m;
    changed.at(at) = std::byte{v};
    const auto r = ptp::read_message(view(changed));
    return r ? error{} : r.error();
  };
  EXPECT_EQ(error_with(1, 1), error::bad_message);            // version 1
  EXPECT_EQ(error_with(0, 13), error::unsupported_operation); // management
  EXPECT_EQ(error_with(3, 43), error::bad_message);
  EXPECT_EQ(error_with(3, 45), error::bad_message);
  EXPECT_EQ(error_with(34, 1), error::bad_message);    // in 9 million years
  EXPECT_EQ(error_with(40, 0x3C), error::bad_message); // more than a second of nanoseconds
  EXPECT_EQ(error_with(1, 0x12), error{});             // version 2.1
  m.push_back({});                                     // Ethernet fills up short frames
  EXPECT_TRUE(ptp::read_message(view(m)));
}

/** A clock with a quartz that is wrong, and its port. */
struct node {
  ptp::port port;
  ptp::servo servo{};
  std::int64_t time;  // what the clock shows now
  std::int64_t wrong; // ppb
  std::int64_t rest{0};
  std::int32_t ppb{0};
  bool alive{true};
  bool steered{true};
  std::int64_t offset{0}; // the last measured one
  int steps{0};
};
struct in_flight {
  std::size_t from{0};
  std::int64_t at{0};
  bytes data{};
};
/** Everything that anybody sends reaches everybody else. */
struct network {
  std::vector<node> nodes{};
  std::vector<in_flight> way{};
  std::int64_t now{0};
  reloco::splitmix64 random{1};
  std::int64_t delay{40'000};
  std::int64_t jitter{0};
  std::uint64_t lost{0}; // of 1000

  static instant at(std::int64_t t) { return instant() + duration::from_nanos(static_cast<std::uint64_t>(t)); }
  void add(ptp::options o, std::int64_t time, std::int64_t wrong, const ptp::servo_options &servo = {}) {
    o.self = {identity(static_cast<std::uint8_t>(nodes.size() + 1)), 1};
    nodes.push_back({ptp::port(o, at(now)), ptp::servo(servo), time, wrong});
  }
  // NOLINTNEXTLINE(misc-no-recursion): once more at most, for what follows a message with a time
  void send(std::size_t from, const ptp::outgoing &m) {
    const auto extra = static_cast<std::int64_t>(uniform_below(random, static_cast<std::uint64_t>(jitter) + 1));
    if (!bernoulli(random, lost, 1000)) {
      way.push_back({from, now + delay + extra, to_bytes(m.bytes())});
    }
    if (m.event) {
      if (const auto next = nodes.at(from).port.sent(nodes.at(from).time); next.has_value()) {
        send(from, *next);
      }
    }
  }
  void take(std::size_t to, const in_flight &m) {
    const auto got = nodes.at(to).port.received(view(m.data), nodes.at(to).time + (m.at - now), at(now));
    if (got.reply.has_value()) {
      send(to, *got.reply);
    }
    node &n = nodes.at(to);
    if (got.measured.has_value() && n.steered) {
      n.offset = got.measured->offset;
      const auto act = n.servo.sample(got.measured->offset, got.measured->at);
      n.time += act.step;
      n.steps += act.step != 0 ? 1 : 0;
      n.port.stepped(act.step);
      n.ppb = act.ppb;
    }
  }
  /** In steps of 0.1 ms, so that the clocks need not be continuous. */
  void run(std::int64_t nanos) {
    constexpr std::int64_t step = 100'000;
    for (const std::int64_t end = now + nanos; now < end; now += step) {
      std::vector<in_flight> later;
      const std::vector<in_flight> here = std::exchange(way, {});
      for (const in_flight &m : here) {
        if (m.at >= now + step) {
          later.push_back(m);
          continue;
        }
        for (std::size_t i = 0; i < nodes.size(); ++i) {
          if (i != m.from && nodes.at(i).alive) {
            take(i, m);
          }
        }
      }
      for (const in_flight &m : later) {
        way.push_back(m);
      }
      for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes.at(i).alive && nodes.at(i).port.due() <= at(now)) {
          for (auto m = nodes.at(i).port.poll(at(now)); m.has_value(); m = nodes.at(i).port.poll(at(now))) {
            send(i, *m);
          }
          EXPECT_GT(nodes.at(i).port.due(), at(now));
        }
        node &n = nodes.at(i);
        const std::int64_t part = step * (n.wrong + n.ppb) + n.rest;
        n.time += step + part / second;
        n.rest = part % second;
      }
    }
  }
  [[nodiscard]] std::int64_t apart(std::size_t a, std::size_t b) const {
    return std::abs(nodes.at(a).time - nodes.at(b).time);
  }
};

TEST(Ptp, Follows) {
  network w;
  ptp::options good;
  good.about.clock_class = 6;
  w.add(good, start_of_time, 0);
  w.add({}, 0, 80'000); // begins in 1970, and its quartz is bad
  w.add({}, start_of_time + 3 * second / 1000, -35'000);
  w.run(20 * second);
  EXPECT_EQ(w.nodes.at(0).port.role(), ptp::role::leader);
  for (std::size_t i = 1; i < 3; ++i) {
    EXPECT_EQ(w.nodes.at(i).port.role(), ptp::role::follower);
    EXPECT_TRUE(w.nodes.at(i).servo.locked());
    EXPECT_LE(w.nodes.at(i).steps, 2);
  }
  w.run(60 * second);
  for (std::size_t i = 1; i < 3; ++i) {
    EXPECT_LE(w.apart(0, i), 30) << i;
    EXPECT_NEAR(static_cast<double>(w.nodes.at(i).servo.speed()), static_cast<double>(-w.nodes.at(i).wrong), 30);
  }
  const auto leader = w.nodes.at(1).port.leader();
  ASSERT_TRUE(leader.has_value());
  EXPECT_EQ(leader->clock_class, 6);
  EXPECT_EQ(leader->grandmaster, identity(1));
}

TEST(Ptp, FollowsInABadNetwork) {
  network w;
  w.jitter = 20'000; // messages overtake each other
  w.lost = 100;
  ptp::options o;
  o.log_sync = -3;
  o.log_delay = -2;
  o.about.priority1 = 1;
  w.add(o, start_of_time, 0);
  o.about.priority1 = 2;
  ptp::servo_options gentle;
  gentle.proportional = 100;
  gentle.integral = 5;
  w.add(o, start_of_time - 7 * second, 20'000, gentle);
  w.run(60 * second);
  std::int64_t worst = 0;
  for (int i = 0; i < 60; ++i) {
    w.run(second);
    worst = std::max(worst, w.apart(0, 1));
  }
  EXPECT_LE(worst, 15'000);
  EXPECT_EQ(w.nodes.at(1).port.role(), ptp::role::follower);
}

TEST(Ptp, AnotherTakesOver) {
  network w;
  ptp::options o;
  for (const std::uint8_t priority : std::initializer_list<std::uint8_t>{30, 10, 20}) {
    o.about.priority2 = priority;
    w.add(o, start_of_time + priority, 0);
  }
  const auto leads = [](const network &net, std::size_t which) {
    for (std::size_t i = 0; i < net.nodes.size(); ++i) {
      if (net.nodes.at(i).alive) {
        EXPECT_EQ(net.nodes.at(i).port.role(), i == which ? ptp::role::leader : ptp::role::follower) << i;
        const auto l = net.nodes.at(i).port.leader();
        EXPECT_TRUE(l.has_value() && l->grandmaster == identity(static_cast<std::uint8_t>(which + 1))) << i;
      }
    }
  };
  w.run(20 * second);
  leads(w, 1);
  w.nodes.at(1).alive = false;
  w.run(20 * second);
  leads(w, 2);
  o.about.priority1 = 1; // the best of all comes
  w.add(o, start_of_time, 0);
  w.run(20 * second);
  leads(w, 3);
}

TEST(Ptp, RolesOfOthers) {
  network w;
  ptp::options o;
  o.about.clock_class = 6;
  o.about.accuracy = 0x21;
  w.add(o, start_of_time, 0);
  o.about.accuracy = 0x31; // GPS as well, but not as good
  w.add(o, start_of_time, 0);
  ptp::options only_follows;
  only_follows.can_lead = false;
  only_follows.about.priority1 = 0;
  w.add(only_follows, start_of_time, 0);
  only_follows.domain = 1;
  w.add(only_follows, start_of_time, 0);
  w.run(20 * second);
  EXPECT_EQ(w.nodes.at(0).port.role(), ptp::role::leader);
  EXPECT_EQ(w.nodes.at(1).port.role(), ptp::role::passive);
  EXPECT_EQ(w.nodes.at(2).port.role(), ptp::role::follower);
  EXPECT_EQ(w.nodes.at(3).port.role(), ptp::role::listening);
  EXPECT_FALSE(w.nodes.at(3).port.leader().has_value());
  w.nodes.at(0).alive = false;
  w.nodes.at(1).alive = false;
  w.run(20 * second);
  EXPECT_EQ(w.nodes.at(2).port.role(), ptp::role::listening);
}

TEST(Ptp, OneStepLeadersAndLateStamps) {
  ptp::options o;
  o.self = {identity(1), 1};
  o.about.priority1 = 200;
  ptp::port p(o, network::at(0));
  ptp::message m;
  m.from = {identity(2), 1};
  m.type = ptp::message_type::announce;
  m.about.grandmaster = identity(2);
  const auto give = [](ptp::port &to, const ptp::message &x, std::int64_t stamp, std::int64_t now) {
    return to.received(ptp::write_message(x).bytes(), stamp, network::at(now));
  };
  (void)give(p, m, 0, 0);
  EXPECT_EQ(p.role(), ptp::role::listening); // one may be a mistake
  (void)give(p, m, 0, second);
  ASSERT_EQ(p.role(), ptp::role::follower);
  m.type = ptp::message_type::sync;
  m.time = 10 * second;
  m.correction = 25 * 65536; // a switch took 25 ns
  // This clock is ahead by 1000 ns, and the wire takes 100.
  EXPECT_FALSE(give(p, m, 10 * second + 1125, second).measured.has_value());
  const auto ask = p.poll(network::at(2 * second));
  ASSERT_TRUE(ask.has_value());
  EXPECT_TRUE(ask->event);
  const auto asked = ptp::read_message(ask->bytes());
  ASSERT_TRUE(asked);
  EXPECT_EQ(asked->type, ptp::message_type::delay_request);
  ptp::message answer = m;
  answer.type = ptp::message_type::delay_response;
  answer.to = o.self;
  answer.sequence = asked->sequence;
  answer.time = 11 * second + 100 + 50 - 1000;
  answer.correction = 50 * 65536;
  (void)give(p, answer, 0, 2 * second); // before the hardware told when the question left
  EXPECT_FALSE(p.sent(11 * second).has_value());
  const auto got = give(p, m, 10 * second + 1125, 2 * second).measured;
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(got->delay, 100);
  EXPECT_EQ(got->offset, 1000);
  p.stepped(-1000);
  // Nobody else's words count.
  m.from.clock = identity(3);
  EXPECT_FALSE(give(p, m, 0, 2 * second).measured.has_value());
}

TEST(Ptp, Servo) {
  ptp::servo s;
  const auto off = s.sample(-5 * second, second);
  EXPECT_EQ(off.step, 5 * second);
  EXPECT_FALSE(s.locked());
  EXPECT_EQ(s.sample(1000, 6 * second).step, 0);
  const auto second_one = s.sample(3000, 7 * second); // 2000 ns ahead each second
  EXPECT_EQ(second_one.step, 0);
  EXPECT_EQ(second_one.ppb, -2000);
  EXPECT_TRUE(s.locked());
  const auto third = s.sample(1000, 8 * second);
  EXPECT_EQ(third.ppb, -2300 - 700);
  EXPECT_EQ(s.speed(), -2300);
  EXPECT_EQ(s.sample(900'000'000, 9 * second).ppb, -500'000);
  ptp::servo kept;
  kept.set_speed(777);
  EXPECT_EQ(kept.sample(5, second).ppb, 777);
}

} // namespace
