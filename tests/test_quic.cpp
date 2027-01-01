// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// quic.hpp: a client and a server over a network that loses, delays, doubles and mixes up what it is given. It needs
// the crypto library that RELOCO_CRYPTO_* names; without one there is nothing to test.

#include <gtest/gtest.h>

#include "quic_network.hpp"

#include <reloco/detail/crypto/block_engine.hpp>
#include <reloco/unique_ptr.hpp>

#include <algorithm>

namespace quic_tests {
namespace {

using quic::event_kind;
using reloco::error;

[[maybe_unused]] std::byte pattern(quic::stream_id id, std::uint64_t i) {
  return static_cast<std::byte>((i * 31 + i / 251 + id * 17) & 0xFF);
}

template <typename Block> struct world {
  static constexpr std::size_t slots = 8;
  using connection = quic::connection<toy_tls, Block>;
  using memory = quic::storage<slots, 4096, 64>;

  reloco::unique_ptr<memory> client_memory = reloco::unique_ptr<memory>::try_create().value();
  reloco::unique_ptr<memory> server_memory = reloco::unique_ptr<memory>::try_create().value();
  static constexpr reloco::network_sim::node at_client = 0;
  static constexpr reloco::network_sim::node at_server = 1;
  reloco::network_sim net;
  reloco::xoshiro256ss random;
  std::uint64_t now{0};
  reloco::array<std::byte, 1200> room{};

  explicit world(std::uint64_t seed, const reloco::network_conditions &c = {}, toy_tls server_tls = toy_tls(),
                 toy_tls client_tls = toy_tls())
      : net(seed), random(seed + 1), client(quic::side::client, client_tls, client_memory->rooms(), few(), seed_of(1)),
        server(quic::side::server, server_tls, server_memory->rooms(), few(), seed_of(100)) {
    EXPECT_TRUE(net.open(2, reloco::default_allocator()));
    net.set_conditions(c);
  }

  static quic::settings few() {
    quic::settings s;
    s.their_streams = 3;
    s.their_one_way = 1;
    return s;
  }
  /** @brief Sends what is to be sent, and goes to the next moment when something happens. */
  void step() {
    pump();
    std::uint64_t t = millis_of(net.due());
    for (const auto &w : {client.wake_at(), server.wake_at()}) {
      if (w) {
        const std::uint64_t ms = w->saturating_duration_since(at_millis(0)).as_micros() / 1000 + 1;
        t = std::min(t, ms);
      }
    }
    if (t != ~std::uint64_t{0}) {
      now = std::max(now, t);
    }
    while (const auto got = net.receive(at_server, at_millis(now), room.as_span())) {
      const auto r = server.handle(room.as_span().first(got->size), at_millis(now));
      EXPECT_TRUE(r || net.counts().damaged != 0);
      pump();
    }
    while (const auto got = net.receive(at_client, at_millis(now), room.as_span())) {
      const auto r = client.handle(room.as_span().first(got->size), at_millis(now));
      EXPECT_TRUE(r);
      pump();
    }
    pump();
  }
  /** @brief The same, but no further than @p t. */
  void step_until(std::uint64_t t) {
    pump();
    while (now < t) {
      if (millis_of(net.due()) > t) {
        now = t;
        pump();
        return;
      }
      step();
    }
  }
  void pump() {
    while (const std::size_t n = client.poll(room.as_span(), at_millis(now))) {
      ASSERT_LE(n, 1200U);
      EXPECT_TRUE(net.send(at_client, at_server, room.as_span().first(n), at_millis(now)));
    }
    while (const std::size_t n = server.poll(room.as_span(), at_millis(now))) {
      ASSERT_LE(n, 1200U);
      EXPECT_TRUE(net.send(at_server, at_client, room.as_span().first(n), at_millis(now)));
    }
  }
  /** @brief Until both have finished the handshake. */
  bool connect() {
    EXPECT_TRUE(client.start(at_millis(now)));
    for (int i = 0; i < 2000 && !(client.ready() && server.ready()); ++i) {
      step();
    }
    const bool good = client.ready() && server.ready();
    EXPECT_EQ(client.next().kind, good ? event_kind::ready : event_kind::closed);
    EXPECT_EQ(server.next().kind, good ? event_kind::ready : event_kind::closed);
    return good;
  }
  /** @brief The next event @p at one side that is not `none`. */
  quic::event wait(quic::side at, int most = 2000) {
    for (int i = 0; i < most; ++i) {
      const quic::event e = at == quic::side::client ? client.next() : server.next();
      if (e.kind != event_kind::none) {
        return e;
      }
      step();
    }
    return {};
  }

  connection client;
  connection server;
};

/** @brief Moves so many bytes on several streams both ways; the server sends back what it gets. */
template <typename World> void echo(World &w, std::uint64_t total, std::size_t streams, bool change_keys = false) {
  struct progress {
    quic::stream_id id{0};
    std::uint64_t written{0};
    std::uint64_t got{0};
    bool ended{false};
  };
  reloco::array<progress, 4> mine{};
  std::size_t opened = 0;
  int changed = 0;
  int steps = 0;
  std::size_t ended = 0;
  while (ended < streams) {
    ASSERT_LT(++steps, 60000);
    ASSERT_FALSE(w.client.finished());
    ASSERT_FALSE(w.server.finished());
    while (opened < streams) {
      const auto id = w.client.open(quic::direction::both);
      if (!id) {
        break;
      }
      mine[opened].id = *id;
      ++opened;
    }
    for (std::size_t i = 0; i < opened; ++i) {
      progress &p = mine[i];
      reloco::array<std::byte, 700> text{};
      const std::uint64_t n = std::min<std::uint64_t>(text.size(), total - p.written);
      for (std::uint64_t k = 0; k < n; ++k) {
        text[k] = pattern(p.id, p.written + k);
      }
      if (n != 0) {
        const auto r = w.client.write(p.id, text.as_span().first(n), p.written + n == total);
        ASSERT_TRUE(r);
        p.written += *r;
      }
      const auto r = w.client.read(p.id);
      for (std::size_t k = 0; k < r.data.size(); ++k) {
        ASSERT_EQ(r.data[k], pattern(p.id, p.got + k)) << p.id << ' ' << p.got + k;
      }
      p.got += r.data.size();
      ended += r.end && !p.ended ? 1U : 0U;
      p.ended = p.ended || r.end;
      const std::size_t size = r.data.size();
      w.client.consume(p.id, size);
    }
    for (std::uint64_t k = 0; k < streams; ++k) { // the echo
      const quic::stream_id id = 4 * k;
      const auto r = w.server.read(id);
      if (r.data.empty() && !r.end) {
        continue;
      }
      reloco::array<std::byte, 4096> text{};
      const std::size_t size = r.data.size();
      const bool end = r.end;
      text.as_span().first(size).copy_from(r.data);
      const auto n = w.server.write(id, text.as_span().first(size), end);
      if (n) {
        w.server.consume(id, *n);
      }
    }
    if (change_keys && steps % 50 == 0) {
      changed += (steps % 100 == 0 ? w.client : w.server).update_keys() ? 1 : 0;
    }
    w.step();
  }
  EXPECT_TRUE(!change_keys || total < 100'000 || changed > 3);
  for (std::size_t i = 0; i < streams; ++i) {
    EXPECT_EQ(mine[i].got, total);
  }
}

// Clocks do not begin with a connection.
QUIC_TEST(Quic, FirstProbeAfterASecond) {
  world<Block> w(11);
  constexpr int start = 5'000'000;
  ASSERT_TRUE(w.client.start(at_millis(start)));
  EXPECT_EQ(w.client.poll(w.room.as_span(), at_millis(start)), 1200U);
  EXPECT_EQ(w.client.poll(w.room.as_span(), at_millis(start)), 0U); // the hello is sent once
  const auto at = w.client.wake_at();
  ASSERT_TRUE(at);
  EXPECT_GT(*at, at_millis(start + 900));
  EXPECT_LT(*at, at_millis(start + 1100));
  EXPECT_EQ(w.client.poll(w.room.as_span(), at_millis(start + 1100)), 1200U);
}

QUIC_TEST(Quic, CleanNetwork) {
  world<Block> w(1);
  ASSERT_TRUE(w.connect());
  EXPECT_LE(w.now, 60U); // hello, hello and certificates, end: a round trip has 20 ms
  echo(w, 100'000, 4);
  w.client.close(7, at_millis(w.now));
  EXPECT_EQ(w.client.next().kind, event_kind::closed);
  quic::event e = w.wait(quic::side::server);
  while (e.kind == event_kind::readable || e.kind == event_kind::writable) {
    e = w.wait(quic::side::server);
  }
  EXPECT_EQ(e.kind, event_kind::closed);
  EXPECT_EQ(e.code, 7U);
  EXPECT_TRUE(e.by_application && e.by_them);
  for (int i = 0; i < 20; ++i) {
    w.step();
  }
  EXPECT_TRUE(w.client.finished() && w.server.finished());
  EXPECT_FALSE(w.client.wake_at());
}

QUIC_TEST(Quic, BadNetworks) {
  for (std::uint64_t seed = 0; seed < 24; ++seed) {
    SCOPED_TRACE(seed);
    const auto part = static_cast<std::uint32_t>(seed);
    world<Block> w(100 + seed, conditions(part % 4 * 80, part % 3 * 100, seed % 5 * 10),
                   toy_tls(seed % 2 == 0 ? 200 : 4500));
    ASSERT_TRUE(w.connect());
    echo(w, 20'000, 1 + seed % 4, seed % 6 == 5);
    if (testing::Test::HasFatalFailure()) {
      return;
    }
  }
}

// Whoever sends first must not keep the real client out.
QUIC_TEST(Quic, DamagedFirstPacketBeginsNothing) {
  for (std::size_t i = 0; i < 1200; i += i < 64 ? 1 : 71) {
    SCOPED_TRACE(i);
    world<Block> w(20);
    ASSERT_TRUE(w.client.start(at_millis(0)));
    const std::size_t n = w.client.poll(w.room.as_span(), at_millis(0));
    ASSERT_EQ(n, 1200U);
    auto bad = w.room;
    bad[i] ^= std::byte{4};
    EXPECT_EQ(w.server.handle(bad.as_span(), at_millis(0)).error(), error::bad_message);
    EXPECT_FALSE(w.server.wake_at());
    EXPECT_EQ(w.server.poll(bad.as_span(), at_millis(0)), 0U);
    EXPECT_TRUE(w.server.handle(w.room.as_span(), at_millis(1)));
    for (int k = 0; k < 50 && !(w.client.ready() && w.server.ready()); ++k) {
      w.step();
    }
    ASSERT_TRUE(w.client.ready() && w.server.ready());
  }
}

// Everything at once, and for a while nothing at all gets through.
QUIC_TEST(Quic, Storms) {
  std::uint64_t damaged = 0;
  // With the last three, the server's hello is lost while what follows it fills the window.
  constexpr reloco::array<std::uint64_t, 27> seeds{0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10,     11,      12,     13,
                                                   14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 80'289, 110'266, 150'401};
  for (const std::uint64_t seed : seeds) {
    SCOPED_TRACE(seed);
    reloco::network_conditions c = conditions(50, 100, 60);
    c.damaged = 100;
    c.bytes_per_second = seed % 2 == 0 ? 50'000 : 0;
    world<Block> w(1000 + seed, c, toy_tls(3000));
    ASSERT_TRUE(w.connect());
    echo(w, 8'000, 1 + seed % 4);
    auto id = w.client.open(quic::direction::both);
    for (int i = 0; i < 500 && !id; ++i) { // the other side has to hear that the ones before have ended
      w.step();
      id = w.client.open(quic::direction::both);
    }
    ASSERT_TRUE(id);
    w.net.cut_one_way(seed % 4 < 2 ? w.at_client : w.at_server, seed % 4 < 2 ? w.at_server : w.at_client);
    ASSERT_TRUE(w.client.write(*id, string_view("is anybody there").as_bytes(), true));
    w.step_until(w.now + 4000);
    EXPECT_FALSE(w.client.finished() || w.server.finished());
    w.net.heal();
    bool came = false;
    for (int i = 0; i < 2000 && !came; ++i) {
      w.step();
      came = w.server.read(*id).end;
    }
    EXPECT_TRUE(came);
    damaged += w.net.counts().damaged;
    if (testing::Test::HasFailure()) {
      return;
    }
  }
  EXPECT_GT(damaged, 100U);
}

// The server changes its keys, and the last thing that it said of the handshake was lost: a client has to take the new
// ones before it knows that.
QUIC_TEST(Quic, KeysChangeBeforeTheClientKnows) {
  for (const std::uint32_t seed : {8177U, 10'547U, 11'051U}) { // networks on which it happens
    SCOPED_TRACE(seed);
    world<Block> w(seed, conditions(seed % 4 * 80, seed % 3 * 100, seed % 5 * 10), toy_tls(4500));
    ASSERT_TRUE(w.connect());
    echo(w, 20'000, 1 + seed % 4, true);
    if (testing::Test::HasFatalFailure()) {
      return;
    }
  }
}

QUIC_TEST(Quic, KeysChange) {
  world<Block> w(5);
  ASSERT_TRUE(w.connect());
  echo(w, 300'000, 2, true);
}

QUIC_TEST(Quic, ManyStreams) { // one after another: the other side allows new ones as old ones end
  world<Block> w(2);
  ASSERT_TRUE(w.connect());
  for (int i = 0; i < 60; ++i) {
    auto id = w.client.open(i % 3 == 0 ? quic::direction::send_only : quic::direction::both);
    for (int k = 0; k < 50 && !id; ++k) {
      EXPECT_EQ(id.error(), error::busy);
      w.step();
      id = w.client.open(i % 3 == 0 ? quic::direction::send_only : quic::direction::both);
    }
    ASSERT_TRUE(id) << i;
    ASSERT_TRUE(w.client.write(*id, string_view("question").as_bytes(), true));
    quic::event e = w.wait(quic::side::server);
    while (e.kind != event_kind::readable && e.kind != event_kind::none) {
      e = w.wait(quic::side::server);
    }
    ASSERT_EQ(e.kind, event_kind::readable) << i;
    ASSERT_EQ(e.stream, *id);
    const auto r = w.server.read(*id);
    EXPECT_TRUE(r.end);
    EXPECT_EQ(string_view(r.data.as_chars()), string_view("question"));
    w.server.consume(*id, 8);
    if (quic::is_both_ways(*id)) {
      ASSERT_TRUE(w.server.write(*id, {}, true)); // nothing but the end
      e = w.wait(quic::side::client);
      ASSERT_EQ(e.kind, event_kind::readable);
      const auto answer = w.client.read(*id);
      EXPECT_TRUE(answer.end && answer.data.empty());
    }
  }
}

QUIC_TEST(Quic, SlowReaderStopsTheOther) {
  world<Block> w(3);
  ASSERT_TRUE(w.connect());
  const auto id = w.client.open(quic::direction::both);
  ASSERT_TRUE(id);
  const reloco::array<std::byte, 500> some{};
  std::uint64_t taken = 0;
  for (int i = 0; i < 100; ++i) {
    const auto n = w.client.write(*id, some.as_span(), false);
    ASSERT_TRUE(n);
    taken += *n;
    w.step_until(w.now + 40);
  }
  EXPECT_EQ(taken, 2 * 4096U); // as much as fits into the memory of both
  EXPECT_EQ(w.server.read(*id).data.size(), 4096U);
  // And on it goes.
  w.server.consume(*id, 4096);
  quic::event e = w.wait(quic::side::client);
  EXPECT_EQ(e.kind, event_kind::writable);
  EXPECT_EQ(e.stream, *id);
}

QUIC_TEST(Quic, GivingUpStreams) {
  world<Block> w(4);
  ASSERT_TRUE(w.connect());
  const auto a = w.client.open(quic::direction::both);
  const auto b = w.client.open(quic::direction::both);
  ASSERT_TRUE(a && b);
  ASSERT_TRUE(w.client.write(*a, string_view("half").as_bytes(), false));
  ASSERT_TRUE(w.client.write(*b, string_view("half").as_bytes(), false));
  EXPECT_EQ(w.wait(quic::side::server).kind, event_kind::readable);
  w.client.reset(*a, 99);
  EXPECT_EQ(w.client.write(*a, string_view("more").as_bytes(), false).error(), error::broken_pipe);
  w.server.stop(*b, 77);
  bool reset = false;
  for (int i = 0; i < 6 && !reset; ++i) {
    const quic::event e = w.wait(quic::side::server, 20);
    if (e.kind == event_kind::reset && e.stream == *a) {
      EXPECT_EQ(e.code, 99U);
      reset = true;
    }
  }
  EXPECT_TRUE(reset);
  const quic::event e = w.wait(quic::side::client);
  EXPECT_EQ(e.kind, event_kind::stopped);
  EXPECT_EQ(e.stream, *b);
  EXPECT_EQ(e.code, 77U);
  EXPECT_EQ(w.server.write(1, {}, true).error(), error::not_found);
  // One of which the end was seen, but not all was taken.
  const auto c = w.client.open(quic::direction::send_only);
  ASSERT_TRUE(c);
  ASSERT_TRUE(w.client.write(*c, string_view("whole").as_bytes(), true));
  EXPECT_EQ(w.wait(quic::side::server).kind, event_kind::readable);
  EXPECT_TRUE(w.server.read(*c).end);
  w.server.stop(*c, 1);
  EXPECT_TRUE(w.server.read(*c).data.empty());
}

QUIC_TEST(Quic, StoppedStreamsLeaveNothing) { // although the other side had sent all before it heard of it
  world<Block> w(12);
  ASSERT_TRUE(w.connect());
  const reloco::array<std::byte, 3000> some{};
  for (int i = 0; i < 40; ++i) { // many times what fits
    const auto id = w.client.open(quic::direction::send_only);
    ASSERT_TRUE(id) << i;
    const auto n = w.client.write(*id, some.as_span(), true);
    ASSERT_TRUE(n);
    ASSERT_EQ(*n, some.size()) << i;
    quic::event e = w.wait(quic::side::server);
    ASSERT_EQ(e.kind, event_kind::readable) << i;
    if (i % 2 == 0) {
      w.step_until(w.now + 100);
    }
    w.server.stop(*id, 1);
    EXPECT_TRUE(w.server.read(*id).data.empty());
    w.step_until(w.now + 100);
    for (e = w.client.next(); e.kind != event_kind::none; e = w.client.next()) {
      EXPECT_NE(e.kind, event_kind::closed);
    }
    for (e = w.server.next(); e.kind != event_kind::none; e = w.server.next()) {
      EXPECT_EQ(e.kind, event_kind::reset);
    }
  }
}

// The other side gives up what it had not sent, or what was lost: that comes never.
QUIC_TEST(Quic, StoppedStreamsLeaveNothingOnABadNetwork) {
  world<Block> w(14, conditions(200, 0, 20));
  ASSERT_TRUE(w.connect());
  const reloco::array<std::byte, 4000> some{};
  int streams = 0;
  for (int turn = 0; streams < 100; ++turn) {
    ASSERT_LT(turn, 5000) << streams; // or else one after the other is lost
    while (const auto id = w.client.open(quic::direction::send_only)) {
      ++streams;
      (void)w.client.write(*id, some.as_span(), true);
    }
    for (quic::event e = w.server.next(); e.kind != event_kind::none; e = w.server.next()) {
      ASSERT_NE(e.kind, event_kind::closed);
      if (e.kind == event_kind::readable) {
        w.server.stop(e.stream, 1);
      }
    }
    for (quic::event e = w.client.next(); e.kind != event_kind::none; e = w.client.next()) {
      ASSERT_NE(e.kind, event_kind::closed);
    }
    w.step_until(w.now + 10);
  }
}

QUIC_TEST(Quic, MoreSmallPacketsThanRecords) { // 64 of them, and all may be lost
  for (const bool lost : {false, true}) {
    world<Block> w(13);
    ASSERT_TRUE(w.connect());
    const auto id = w.client.open(quic::direction::both);
    ASSERT_TRUE(id);
    std::size_t sent = 0;
    w.net.set_conditions(conditions(lost ? 1000 : 0, 0, 0));
    for (int i = 0; i < 300; ++i) {
      const auto n = w.client.write(*id, string_view("x").as_bytes(), false);
      ASSERT_TRUE(n);
      sent += *n;
      int packets = 0;
      while (const std::size_t size = w.client.poll(w.room.as_span(), at_millis(w.now))) {
        ASSERT_LT(++packets, 10) << i;
        ASSERT_TRUE(w.net.send(w.at_client, w.at_server, w.room.as_span().first(size), at_millis(w.now)));
      }
    }
    w.net.set_conditions({});
    std::size_t got = 0;
    for (int i = 0; i < 100 && got < sent; ++i) {
      w.step();
      got = w.server.read(*id).data.size();
    }
    EXPECT_EQ(got, 300U);
  }
}

QUIC_TEST(Quic, HandshakeFails) {
  world<Block> w(6, {}, toy_tls(), toy_tls(0, true));
  EXPECT_FALSE(w.connect());
  EXPECT_EQ(w.client.next().kind, event_kind::none);
  EXPECT_TRUE(w.server.finished());
}

QUIC_TEST(Quic, SilenceEndsIt) {
  world<Block> w(7);
  ASSERT_TRUE(w.connect());
  w.net.isolate(w.at_client);
  for (int i = 0; i < 200 && !(w.client.finished() && w.server.finished()); ++i) {
    w.step();
  }
  EXPECT_TRUE(w.client.finished() && w.server.finished());
  EXPECT_GE(w.now, 30'000U);
  EXPECT_LE(w.now, 31'000U);
  const quic::event e = w.client.next();
  EXPECT_EQ(e.kind, event_kind::closed);
  EXPECT_EQ(e.code, 0U);
}

QUIC_TEST(Quic, NoiseIsIgnored) {
  world<Block> w(8);
  reloco::array<std::byte, 1200> noise{};
  for (std::byte &b : noise) {
    b = static_cast<std::byte>(reloco::next_u64(w.random) & 0xFFU);
  }
  EXPECT_FALSE(w.server.handle(noise.as_span(), at_millis(0))); // begins nothing
  ASSERT_TRUE(w.connect());
  for (int i = 0; i < 500; ++i) {
    for (std::byte &b : noise) {
      b = static_cast<std::byte>(reloco::next_u64(w.random) & 0xFFU);
    }
    if (i % 2 == 0) { // looks like one that is for it
      noise[0] = std::byte{0x43};
      noise.as_span().subspan(1).first(8).copy_from(w.server.id().bytes());
    }
    EXPECT_TRUE(w.server.handle(noise.as_span().first(1 + reloco::uniform_below(w.random, 1200)), at_millis(w.now)));
  }
  echo(w, 5'000, 2);
}

QUIC_TEST(Quic, InitialPacketsFillTheirDatagrams) {
  for (std::size_t hello = 0; hello <= 1200; hello += hello < 1000 ? 100 : 1) {
    world<Block> w(9, {}, toy_tls(hello % 3 == 0 ? 0 : 900, false, hello));
    ASSERT_TRUE(w.client.start(at_millis(0)));
    std::size_t n = w.client.poll(w.room.as_span(), at_millis(0));
    ASSERT_EQ(n, 1200U);
    ASSERT_TRUE(w.server.handle(w.room.as_span().first(n), at_millis(0)));
    while ((n = w.server.poll(w.room.as_span(), at_millis(0))) != 0) {
      if ((std::to_integer<unsigned>(w.room[0]) & 0xF0U) == 0xC0U) { // all with parts of the hello
        ASSERT_EQ(n, 1200U) << hello;
      }
    }
  }
}

QUIC_TEST(Quic, ClosingEarly) {
  for (const bool client : {true, false}) {
    world<Block> w(10, {}, toy_tls(4500));
    ASSERT_TRUE(w.client.start(at_millis(0)));
    ASSERT_EQ(w.client.poll(w.room.as_span(), at_millis(0)), 1200U);
    ASSERT_TRUE(w.server.handle(w.room.as_span(), at_millis(0)));
    if (client) {
      w.client.close(3, at_millis(1));
      ASSERT_EQ(w.client.poll(w.room.as_span(), at_millis(1)), 1200U);
      ASSERT_TRUE(w.server.handle(w.room.as_span(), at_millis(1)));
      EXPECT_EQ(w.server.next().kind, event_kind::closed);
    } else {
      w.server.close(3, at_millis(1));
      ASSERT_EQ(w.server.poll(w.room.as_span(), at_millis(1)), 1200U);
      ASSERT_TRUE(w.client.handle(w.room.as_span(), at_millis(1)));
      const quic::event e = w.client.next();
      EXPECT_EQ(e.kind, event_kind::closed);
      EXPECT_EQ(e.code, 0x0CU); // the reason itself is told only behind the handshake
      EXPECT_FALSE(e.by_application);
      EXPECT_EQ(w.client.next().kind, event_kind::none);
    }
  }
}

QUIC_TEST(Quic, NoAmplification) { // a server that hears nothing more sends no more than three times what came
  world<Block> w(9, {}, toy_tls(4500));
  ASSERT_TRUE(w.client.start(at_millis(0)));
  const std::size_t n = w.client.poll(w.room.as_span(), at_millis(0));
  ASSERT_EQ(n, 1200U);
  ASSERT_TRUE(w.server.handle(w.room.as_span().first(n), at_millis(0)));
  std::size_t sent = 0;
  for (std::uint64_t t = 0; t < 20'000; t += 100) {
    while (const std::size_t m = w.server.poll(w.room.as_span(), at_millis(t))) {
      sent += m;
    }
  }
  EXPECT_LE(sent, 3600U);
  EXPECT_GT(sent, 2400U);
}

} // namespace
} // namespace quic_tests
