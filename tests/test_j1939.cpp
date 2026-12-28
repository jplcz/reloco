// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// j1939.hpp, with several devices on one bus.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/j1939.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace j1939 = reloco::j1939;
using reloco::can_frame;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::span;
using bytes = std::vector<std::byte>;
using device = j1939::node<1785>;

span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
bytes some(std::size_t n) {
  bytes out;
  for (std::size_t i = 0; i < n; ++i) {
    out.push_back(static_cast<std::byte>(i * 7 + i / 256 + 1));
  }
  return out;
}

struct got {
  std::uint32_t pgn{0};
  std::uint8_t source{0};
  std::uint8_t destination{0};
  bytes data{};
};

/** All frames go to all the others. */
class RELOCO_OWNER bus {
public:
  std::size_t add(std::uint64_t name, std::uint8_t address, bool can_change = false, std::uint8_t at_once = 16) {
    j1939::node_options o;
    o.name = name;
    o.address = address;
    o.can_change = can_change;
    o.packets_at_once = at_once;
    nodes_.push_back(std::make_unique<device>(o));
    in.emplace_back();
    errors.push_back(0);
    return nodes_.size() - 1;
  }
  device &operator[](std::size_t i) RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("add() puts no null in there") { return *nodes_.at(i); }
  }

  /** Frames at the time it is; whether there were any. */
  bool step() {
    bool any = false;
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
      if (const auto f = (*this)[i].transmit(now); f.has_value()) {
        any = true;
        ++frames;
        if (frames != lost && !(cut && frames > lost)) {
          put(*f, i);
        }
      }
    }
    return any;
  }
  void put(const can_frame &f, std::size_t from) {
    sent.push_back(f);
    for (std::size_t k = 0; k < nodes_.size(); ++k) {
      if (k == from) {
        continue;
      }
      const auto m = (*this)[k].receive(f, now);
      if (!m) {
        ++errors.at(k);
      } else if (m->has_value() && (*m)->pgn != j1939::pgn_address_claim) {
        got g;
        g.pgn = (*m)->pgn;
        g.source = (*m)->source;
        g.destination = (*m)->destination;
        for (const std::byte b : (*m)->data) {
          g.data.push_back(b);
        }
        in.at(k).push_back(g);
      }
    }
  }
  /** Until nobody has anything to do, or for so long. */
  void run(duration most = duration::from_secs(60)) {
    const instant end = now + most;
    for (;;) {
      while (step()) {
      }
      reloco::optional<instant> next;
      for (std::size_t i = 0; i < nodes_.size(); ++i) {
        const auto t = (*this)[i].next_timeout();
        if (t.has_value() && (!next.has_value() || *t < *next)) {
          next = t;
        }
      }
      if (!next.has_value() || end < *next) {
        return;
      }
      ASSERT_LE(now, *next);
      now = std::max(now, *next);
    }
  }
  void start() {
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
      (*this)[i].start(now);
    }
    run();
  }

  instant now{};
  std::vector<std::vector<got>> in{};
  std::vector<int> errors{};
  std::vector<can_frame> sent{};
  std::size_t frames{0};
  std::size_t lost{0}; // this one does not arrive
  bool cut{false};     // nor do those after it

private:
  std::vector<std::unique_ptr<device>> nodes_;
};

j1939::header to(std::uint32_t pgn, std::uint8_t destination = j1939::everybody) {
  j1939::header h;
  h.pgn = pgn;
  h.destination = destination;
  return h;
}

TEST(J1939, Ids) {
  j1939::header h = to(0xF004);
  h.priority = 3;
  EXPECT_EQ(j1939::make_id(h).value_or(0), 0x0CF00400U); // engine speed, from the engine
  EXPECT_EQ(j1939::read_id(0x0CF00400), h);
  h = to(0xEA00, 0x21);
  h.source = 0xF9;
  EXPECT_EQ(j1939::make_id(h).value_or(0), 0x18EA21F9U);
  EXPECT_EQ(j1939::read_id(0x18EA21F9), h);
  h = to(0x1F801); // NMEA 2000: position
  h.priority = 2;
  h.source = 1;
  EXPECT_EQ(j1939::make_id(h).value_or(0), 0x09F80101U);
  EXPECT_EQ(j1939::read_id(0x09F80101), h);
  EXPECT_FALSE(j1939::make_id(to(0xF004, 3)));
  EXPECT_FALSE(j1939::make_id(to(0xEA01)));
  EXPECT_FALSE(j1939::make_id(to(0x40000)));
  h.priority = 8;
  EXPECT_FALSE(j1939::make_id(h));
}
TEST(J1939, Names) {
  j1939::name n;
  n.identity = 0x1FFFFF;
  n.function = 0x81;
  n.industry = 2;
  n.can_change = true;
  EXPECT_EQ(n.value(), 0xA0008100001FFFFFU);
  for (const std::uint64_t v :
       reloco::array<std::uint64_t, 3>{0xA0008100001FFFFFU, 0x123456789ABCDEFU & ~(std::uint64_t{1} << 48U), 0}) {
    EXPECT_EQ(j1939::name::of(v).value(), v);
  }
}

TEST(J1939, SendsMessages) {
  for (const std::size_t size : {0U, 1U, 8U, 9U, 14U, 15U, 112U, 113U, 1785U}) {
    bus b;
    const auto x = b.add(1, 0x10);
    const auto y = b.add(2, 0x20, false, 5);
    const auto z = b.add(3, 0x30);
    b.start();
    EXPECT_EQ(b[x].address(), 0x10);
    const bytes data = some(size);
    ASSERT_TRUE(b[x].send(to(0xEF00, 0x20), view(data)));
    b.run();
    EXPECT_TRUE(b[x].status());
    ASSERT_EQ(b.in.at(y).size(), 1U) << size;
    EXPECT_EQ(b.in.at(y).at(0).pgn, 0xEF00U);
    EXPECT_EQ(b.in.at(y).at(0).source, 0x10);
    EXPECT_EQ(b.in.at(y).at(0).destination, 0x20);
    EXPECT_EQ(b.in.at(y).at(0).data, data);
    EXPECT_TRUE(b.in.at(z).empty());

    const instant before = b.now;
    ASSERT_TRUE(b[x].send(to(0xFEEC), view(data)));
    b.run();
    EXPECT_TRUE(b[x].status());
    ASSERT_EQ(b.in.at(y).size(), 2U);
    ASSERT_EQ(b.in.at(z).size(), 1U);
    EXPECT_EQ(b.in.at(z).at(0).pgn, 0xFEECU);
    EXPECT_EQ(b.in.at(z).at(0).destination, j1939::everybody);
    EXPECT_EQ(b.in.at(z).at(0).data, data);
    EXPECT_EQ((b.now - before).as_millis(), size > 8 ? (size + 6) / 7 * 50 : 0U);
    EXPECT_EQ(b.errors, (std::vector<int>{0, 0, 0}));
  }
}
TEST(J1939, ManyAtATime) {
  bus b;
  const auto x = b.add(1, 0x10);
  const auto y = b.add(2, 0x20);
  const auto z = b.add(3, 0x30);
  b.start();
  const bytes data = some(500);
  ASSERT_TRUE(b[x].send(to(0xEF00, 0x20), view(data)));
  EXPECT_EQ(b[x].send(to(0xEF00, 0x20), view(data)).error(), error::busy);
  EXPECT_EQ(b[x].status().error(), error::busy);
  ASSERT_TRUE(b[x].send(to(0xFF00), view(some(8))));
  EXPECT_EQ(b[x].send(to(0xFF00), view(some(8))).error(), error::busy);
  ASSERT_TRUE(b[y].send(to(0xEF00, 0x10), view(data)));
  ASSERT_TRUE(b[z].send(to(0xFEEC), view(data)));
  b.run();
  EXPECT_EQ(b.in.at(x).size(), 2U);
  EXPECT_EQ(b.in.at(y).size(), 3U);
  EXPECT_EQ(b.in.at(z).size(), 1U);
  EXPECT_EQ(b.errors, (std::vector<int>{0, 0, 0}));
  // Two that want to send something long to the same one: the second is told to wait.
  ASSERT_TRUE(b[x].send(to(0xEF00, 0x20), view(data)));
  ASSERT_TRUE(b[z].send(to(0xEF00, 0x20), view(data)));
  b.run();
  EXPECT_TRUE(b[x].status());
  EXPECT_EQ(b[z].status().error(), error::connection_aborted);
}
TEST(J1939, AnyFrameMayBeLost) {
  for (const bool cut : {false, true}) {
    for (std::size_t lost = 1; lost < 32; ++lost) {
      bus b;
      const auto x = b.add(1, 0x10);
      const auto y = b.add(2, 0x20, false, 4);
      b.start();
      b.frames = 0;
      b.lost = lost;
      b.cut = cut;
      const bytes data = some(100);
      ASSERT_TRUE(b[x].send(to(0xEF00, 0x20), view(data)));
      b.run();
      const auto how = b[x].status();
      EXPECT_FALSE(!how && how.error() == error::busy);
      for (const got &g : b.in.at(y)) {
        EXPECT_EQ(g.data, data);
      }
      if (how) { // what was reported as received is there
        EXPECT_EQ(b.in.at(y).size(), 1U) << lost;
      }
      // And it goes on.
      b.cut = false;
      b.lost = 0;
      b.in.at(y).clear();
      ASSERT_TRUE(b[x].send(to(0xEF00, 0x20), view(data)));
      b.run();
      EXPECT_TRUE(b[x].status());
      EXPECT_EQ(b.in.at(y).size(), 1U);
    }
  }
}
TEST(J1939, Addresses) {
  bus b;
  const auto first = b.add(5, 0x80, true);
  const auto smaller = b.add(4, 0x80, true);
  const auto fixed = b.add(6, 0x80, false);
  b.start();
  EXPECT_EQ(b[smaller].address(), 0x80);
  EXPECT_EQ(b[first].address(), 0x81);
  EXPECT_EQ(b[fixed].address(), j1939::no_address);
  EXPECT_EQ(b[fixed].send(to(0xFF00), {}).error(), error::not_connected);

  // All of them answer, also the one that has none.
  b.sent.clear();
  ASSERT_TRUE(b[first].request(j1939::pgn_address_claim));
  b.run();
  std::vector<std::uint8_t> from;
  for (const can_frame &f : b.sent) {
    const auto h = j1939::read_id(f.id);
    if (h.pgn == j1939::pgn_address_claim) {
      from.push_back(h.source);
    }
  }
  std::sort(from.begin(), from.end());
  EXPECT_EQ(from, (std::vector<std::uint8_t>{0x80, j1939::no_address})); // and the asker knows its own

  // Other requests are for the program.
  ASSERT_TRUE(b[first].request(0xFEEC, 0x80));
  b.run();
  ASSERT_EQ(b.in.at(smaller).size(), 1U);
  EXPECT_EQ(b.in.at(smaller).at(0).pgn, j1939::pgn_request);
  EXPECT_EQ(j1939::requested(view(b.in.at(smaller).at(0).data)).value_or(0), 0xFEECU);
  EXPECT_FALSE(j1939::requested({}));
}
TEST(J1939, LosesItsAddressInTheMiddle) {
  bus b;
  const auto x = b.add(5, 0x10);
  const auto y = b.add(6, 0x20);
  const auto z = b.add(1, 0x10);
  b[x].start(b.now);
  b[y].start(b.now);
  b.run();
  ASSERT_TRUE(b[x].send(to(0xFEEC), view(some(100))));
  b.run(duration::from_millis(200));
  EXPECT_EQ(b[x].status().error(), error::busy);
  b[z].start(b.now);
  b.run();
  EXPECT_EQ(b[x].status().error(), error::not_connected);
  EXPECT_EQ(b[x].address(), j1939::no_address);
  EXPECT_EQ(b[z].address(), 0x10);
  EXPECT_TRUE(b.in.at(y).empty());
}
TEST(J1939, WhatIsWrong) {
  bus b;
  const auto x = b.add(1, 0x10);
  EXPECT_EQ(b[x].send(to(0xFF00), {}).error(), error::not_connected);
  EXPECT_FALSE(b[x].transmit(b.now).has_value());
  b.start();
  EXPECT_EQ(b[x].send(to(0xFF00, 0x20), {}).error(), error::invalid_argument);
  EXPECT_EQ(b[x].send(to(0xEF00, 0x10), {}).error(), error::invalid_argument);
  EXPECT_EQ(b[x].send(to(0xFF00), view(some(1786))).error(), error::message_too_large);

  // Nobody is there.
  ASSERT_TRUE(b[x].send(to(0xEF00, 0x20), view(some(20))));
  b.run();
  EXPECT_EQ(b[x].status().error(), error::timed_out);

  const auto give = [x](bus &on, std::uint32_t id, reloco::array<std::uint8_t, 8> data) {
    can_frame f;
    f.id = id;
    f.extended = true;
    f.size = 8;
    for (std::size_t i = 0; i < 8; ++i) {
      f.data[i] = std::byte{data[i]};
    }
    return on[x].receive(f, on.now);
  };
  EXPECT_FALSE(give(b, 0x1CEC1020, {99, 0, 0, 0, 0, 0, 0xEF, 0}));
  EXPECT_FALSE(give(b, 0x1CEC1020, {16, 20, 0, 9, 255, 0, 0xEF, 0})); // 20 bytes in 9 parts
  EXPECT_FALSE(give(b, 0x1CECFF20, {16, 20, 0, 3, 255, 0, 0xEF, 0})); // to all, but expecting answers
  EXPECT_FALSE(give(b, 0x1CEC1020, {32, 20, 0, 3, 255, 0, 0xEF, 0}));
  EXPECT_TRUE(give(b, 0x1CEB1020, {1, 0, 0, 0, 0, 0, 0, 0})); // of nothing that we know
  EXPECT_TRUE(give(b, 0x1CEC1020, {17, 0, 0, 0, 0, 0, 0xEF, 0}));

  // The other end keeps asking for the same.
  ASSERT_TRUE(b[x].send(to(0xEF00, 0x20), view(some(20))));
  int parts = 0;
  for (int i = 0; i < 20; ++i) {
    while (b[x].transmit(b.now).has_value()) {
      ++parts;
    }
    EXPECT_TRUE(give(b, 0x1CEC1020, {17, 3, 1, 255, 255, 0, 0xEF, 0}));
  }
  EXPECT_EQ(b[x].status().error(), error::protocol_error);
  EXPECT_LT(parts, 20);
}

} // namespace
