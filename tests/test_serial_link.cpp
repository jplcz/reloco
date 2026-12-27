// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// serial_link.hpp, over lines that lose, damage and invent bytes, with ends that restart.

#include <gtest/gtest.h>

#include <reloco/lifetime.hpp>
#include <reloco/serial_link.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <random>
#include <vector>

namespace {

using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::span;
using bytes = std::vector<std::byte>;
using link = reloco::serial_link<40, 4>;

span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }

bytes packet_of(std::uint32_t number) {
  bytes out(4 + number % 37U, static_cast<std::byte>(number * 7U));
  for (std::size_t i = 0; i < 4; ++i) {
    out.at(i) = static_cast<std::byte>(number >> (8U * i) & 0xFFU);
  }
  return out;
}

struct line {
  std::vector<std::byte> bytes_{};
  std::size_t taken_{0};
  unsigned loss{0}; // of 10000 bytes

  void carry(span<const std::byte> data, std::mt19937 &random) {
    for (const std::byte b : data) {
      const auto r = static_cast<unsigned>(random() % 10'000U);
      if (r >= loss) {
        bytes_.push_back(b);
      } else if (r % 3U == 0) {
        bytes_.push_back(b ^ static_cast<std::byte>(1U << (random() % 8U)));
      } else if (r % 3U == 1) {
        bytes_.push_back(b);
        bytes_.push_back(static_cast<std::byte>(random()));
      }
    }
  }
  bytes take(std::size_t most) {
    bytes out;
    while (taken_ < bytes_.size() && out.size() < most) {
      out.push_back(bytes_.at(taken_));
      ++taken_;
    }
    return out;
  }
};

/** A program at one end: it counts what it sends, and checks what comes. */
struct station {
  std::optional<link> end{};
  std::uint32_t next{0};
  std::vector<std::uint32_t> got{};
  int restarts{0};

  void boot(std::uint32_t id) { end.emplace(id, duration::from_millis(20)); }

  void send(std::uint32_t limit) {
    while (next < limit) {
      const bytes p = packet_of(next);
      if (!end.value().send(view(p))) {
        break;
      }
      ++next;
    }
  }
  void write(line &out, instant now, std::mt19937 &random) {
    reloco::array<std::byte, link::max_frame> frame;
    for (;;) {
      const std::size_t n = end.value().transmit(frame.as_span(), now);
      if (n == 0) {
        break;
      }
      out.carry(frame.as_span().first(n), random);
    }
  }
  void read(const bytes &in, instant now) {
    span<const std::byte> left = view(in);
    while (!left.empty()) {
      const auto part = end.value().receive(left, now);
      left = left.subspan(part.consumed);
      restarts += part.restarted ? 1 : 0;
      if (part.packet.has_value()) {
        ASSERT_GE(part.packet->size(), 4U);
        bytes p;
        for (const std::byte b : *part.packet) {
          p.push_back(b);
        }
        std::uint32_t number = 0;
        for (std::size_t i = 0; i < 4; ++i) {
          number |= std::to_integer<std::uint32_t>(p.at(i)) << (8U * i);
        }
        ASSERT_EQ(p, packet_of(number));
        got.push_back(number);
      }
    }
  }
};

struct pair {
  station a{};
  station b{};
  line ab{};
  line ba{};
  instant now{};
  std::mt19937 random;

  explicit pair(unsigned seed, unsigned loss) : random(seed) {
    a.boot(1);
    b.boot(2);
    ab.loss = loss;
    ba.loss = loss;
  }
  void step() {
    a.write(ab, now, random);
    b.write(ba, now, random);
    b.read(ab.take(random() % 60U), now);
    a.read(ba.take(random() % 60U), now);
    now = now + duration::from_millis(1);
  }
};

void expect_all(const std::vector<std::uint32_t> &got, std::uint32_t count) {
  ASSERT_EQ(got.size(), count);
  for (std::uint32_t i = 0; i < count; ++i) {
    ASSERT_EQ(got.at(i), i);
  }
}

TEST(SerialLinkTest, DeliversEachPacketOnceInOrder) {
  for (const unsigned loss : {0U, 5U, 50U, 300U}) {
    for (unsigned seed = 0; seed < 4; ++seed) {
      pair p(seed, loss);
      int steps = 0;
      while (p.a.got.size() < 600 || p.b.got.size() < 600 || !p.a.end.value().idle() || !p.b.end.value().idle()) {
        ASSERT_LT(++steps, 200'000) << loss;
        p.a.send(600);
        p.b.send(600);
        p.step();
      }
      expect_all(p.a.got, 600);
      expect_all(p.b.got, 600);
      EXPECT_EQ(p.a.restarts + p.b.restarts, 0);
      if (loss == 0) {
        EXPECT_EQ(p.a.end.value().dropped() + p.b.end.value().dropped(), 0U);
        EXPECT_FALSE(p.a.end.value().next_timeout().has_value()); // nothing is waited for
      }
    }
  }
}

TEST(SerialLinkTest, NoticesRestarts) {
  for (const bool same_id : {false, true}) {
    for (unsigned seed = 0; seed < 30; ++seed) {
      pair p(seed, seed % 3U * 50U);
      std::uint32_t boots = 0;
      for (int round = 0; round < 6; ++round) {
        const int steps = static_cast<int>(p.random() % 300U);
        for (int i = 0; i < steps; ++i) {
          p.a.send(1'000'000);
          p.b.send(1'000'000);
          p.step();
        }
        p.a.boot(same_id ? 1 : 100 + ++boots); // the lines keep what is on them
        p.a.next = 0;
        p.b.got.clear();
        // What it receives from here on is in order, and nothing is there twice
        const std::uint32_t before = p.b.next;
        p.a.got.clear();
        int wait = 0;
        while (p.a.got.size() < 20 || p.b.got.size() < 20) {
          ASSERT_LT(++wait, 20'000);
          p.a.send(1'000'000);
          p.b.send(1'000'000);
          p.step();
        }
        for (std::size_t i = 1; i < p.a.got.size(); ++i) {
          ASSERT_EQ(p.a.got.at(i), p.a.got.at(i - 1) + 1U);
        }
        ASSERT_LE(p.a.got.at(0), before + 8U);
        // b may first get packets of the old a that were still on the line
        bool begun = false;
        std::uint32_t expected = 0;
        for (const std::uint32_t number : p.b.got) {
          begun = begun || number == 0;
          if (begun) {
            ASSERT_EQ(number, expected);
            ++expected;
          }
        }
        ASSERT_TRUE(begun);
      }
      EXPECT_GE(p.b.restarts, 1);
      EXPECT_EQ(p.a.restarts, 0);
    }
  }
}

TEST(SerialLinkTest, Limits) {
  link l(7, duration::from_millis(10));
  EXPECT_FALSE(l.connected());
  EXPECT_FALSE(l.next_timeout().has_value());
  EXPECT_EQ(l.send(view(bytes(41))).error(), error::message_too_large);
  for (int i = 0; i < 4; ++i) {
    EXPECT_TRUE(l.send(view(bytes(40, std::byte{1}))));
  }
  EXPECT_EQ(l.room(), 0U);
  EXPECT_EQ(l.send({}).error(), error::try_again);
}

TEST(SerialLinkTest, WaitsLongerAndLonger) {
  link l(7, duration::from_millis(10));
  reloco::array<std::byte, link::max_frame> frame;
  instant now{};
  std::vector<std::uint64_t> waits;
  for (int i = 0; i < 7; ++i) {
    EXPECT_NE(l.transmit(frame.as_span(), now), 0U);
    EXPECT_EQ(l.transmit(frame.as_span(), now), 0U);
    const auto next = l.next_timeout();
    ASSERT_TRUE(next.has_value());
    waits.push_back((*next - now).as_millis());
    now = *next;
  }
  EXPECT_EQ(waits, (std::vector<std::uint64_t>{10, 10, 20, 40, 80, 160, 160}));
  EXPECT_EQ(l.attempts(), 6U);
}

TEST(SerialLinkTest, LongFrameFits) { // no zeros to take out, and a full packet
  using big = reloco::serial_link<1000, 1, reloco::crc16_modbus>;
  big a(1, duration::from_millis(10));
  big b(2, duration::from_millis(10));
  reloco::array<std::byte, big::max_frame> frame;
  const bytes packet(1000, std::byte{0xFF});
  EXPECT_TRUE(a.send(view(packet)));
  bool came = false;
  for (int i = 0; i < 4; ++i) {
    std::size_t n = a.transmit(frame.as_span(), instant{});
    const auto got = b.receive(frame.as_span().first(n), instant{});
    if (got.packet.has_value()) {
      came = true;
      EXPECT_EQ(bytes(got.packet->begin(), got.packet->end()), packet);
    }
    n = b.transmit(frame.as_span(), instant{});
    (void)a.receive(frame.as_span().first(n), instant{});
  }
  EXPECT_TRUE(came);
  EXPECT_TRUE(a.idle());
}

} // namespace
