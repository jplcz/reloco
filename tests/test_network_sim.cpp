// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// network_sim.hpp and io/network_sim.hpp: what the network does to datagrams and streams, and then CoAP and MQTT on it,
// which have to get over all of it. QUIC is in test_quic.cpp. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/default_allocator.hpp>
#include <reloco/io/coap.hpp>
#include <reloco/io/manual_platform.hpp>
#include <reloco/io/mqtt.hpp>
#include <reloco/io/network_sim.hpp>
#include <reloco/network_sim.hpp>

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::default_allocator;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::network_conditions;
using reloco::network_sim;
using reloco::result;
using reloco::span;
using reloco::string_view;
namespace io = reloco::io;
namespace mqtt = reloco::mqtt;
using namespace std::string_literals;

constexpr duration ms(std::uint64_t n) { return duration::from_millis(n); }
instant at(std::uint64_t n) { return instant() + ms(1000 + n); }
std::uint64_t millis(const reloco::optional<instant> &t) {
  return t.has_value() ? t->abs_diff(at(0)).as_millis() : UINT64_MAX;
}
span<const std::byte> raw(const std::string &s RELOCO_LIFETIMEBOUND) {
  return string_view(s.data(), s.size()).as_bytes();
}
std::string text(span<const std::byte> s) {
  std::string t;
  for (const std::byte b : s) {
    t += static_cast<char>(b);
  }
  return t;
}
template <typename T> error error_of(const result<T> &r) { return r ? error{} : r.error(); }

// --- datagrams -------------------------------------------------------------------------------------------------------

/** What arrives at node @p to, each with the time. */
struct got {
  std::uint64_t when;
  std::string what;
  bool operator==(const got &o) const { return when == o.when && what == o.what; }
};
std::vector<got> all_to(network_sim &net, network_sim::node to) {
  std::vector<got> all;
  std::vector<std::byte> room(2000);
  while (const auto next = net.due(to)) {
    while (const auto a = net.receive(to, *next, room)) {
      all.push_back({millis(next), text(span<const std::byte>(room).first(a->size))});
    }
  }
  return all;
}
/** Sends the numbers from 0 on, one each millisecond. */
void send_many(network_sim &net, std::uint64_t count, std::size_t size = 20) {
  for (std::uint64_t i = 0; i < count; ++i) {
    std::string s = std::to_string(i);
    s.resize(size, '.');
    ASSERT_TRUE(net.send(0, 1, raw(s), at(i)));
  }
}
network_conditions with(std::uint32_t lost, std::uint32_t doubled, std::uint32_t damaged, std::uint64_t jitter = 0) {
  network_conditions c;
  c.lost = lost;
  c.doubled = doubled;
  c.damaged = damaged;
  c.jitter = ms(jitter);
  return c;
}

TEST(NetworkSim, DelaysWhatIsSent) {
  network_sim net(1);
  EXPECT_EQ(net.send(0, 1, raw("x"), at(0)).error(), error::out_of_bounds) << "not open";
  EXPECT_FALSE(net.open(0, default_allocator()));
  EXPECT_FALSE(net.open(257, default_allocator()));
  ASSERT_TRUE(net.open(3, default_allocator()));
  EXPECT_FALSE(net.due().has_value());
  ASSERT_TRUE(net.send(0, 1, raw("one"), at(0)));
  ASSERT_TRUE(net.send(2, 1, raw("two"), at(5)));
  ASSERT_TRUE(net.send(1, 1, raw(""), at(5)));
  EXPECT_FALSE(net.send(0, 3, raw("x"), at(0)));
  EXPECT_EQ(millis(net.due()), 10U);
  EXPECT_EQ(millis(net.due_after(at(10))), 15U);
  EXPECT_FALSE(net.due(0).has_value());
  reloco::array<std::byte, 2> room{};
  EXPECT_FALSE(net.receive(1, at(9), room.as_span()).has_value());
  const auto first = net.receive(1, at(10), room.as_span());
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(first->from, 0U);
  EXPECT_EQ(first->size, 2U) << "the rest is lost";
  EXPECT_EQ(net.receive(1, at(99), room.as_span())->from, 2U);
  EXPECT_EQ(net.receive(1, at(99), room.as_span())->size, 0U);
  EXPECT_FALSE(net.receive(1, at(99), room.as_span()).has_value());
  EXPECT_EQ(net.counts().arrived, 3U);
}

TEST(NetworkSim, TheSameSeedIsTheSameNetwork) {
  const auto run = [](std::uint64_t seed) {
    network_sim net(seed);
    EXPECT_TRUE(net.open(2, default_allocator()));
    net.set_conditions(with(200, 200, 100, 50));
    send_many(net, 200);
    return all_to(net, 1);
  };
  const auto first = run(7);
  EXPECT_EQ(first, run(7));
  EXPECT_NE(first, run(8));
}

TEST(NetworkSim, LosesDoublesAndDamages) {
  network_sim net(3);
  ASSERT_TRUE(net.open(2, default_allocator(), 4000));
  net.set_conditions(with(250, 100, 50));
  send_many(net, 2000);
  const auto c = net.counts();
  EXPECT_NEAR(static_cast<int>(c.lost), 500, 80);
  EXPECT_NEAR(static_cast<int>(c.doubled), 150, 40);
  EXPECT_NEAR(static_cast<int>(c.damaged), 82, 35);
  const auto here = all_to(net, 1);
  EXPECT_EQ(here.size(), 2000 - c.lost + c.doubled);
  std::uint64_t wrong = 0;
  for (const got &g : here) {
    std::string whole = std::to_string(g.when - 10);
    whole.resize(20, '.');
    int bits = 0;
    for (std::size_t i = 0; i < whole.size(); ++i) {
      for (int x = (whole.at(i) ^ g.what.at(i)) & 0xFF; x != 0; x &= x - 1) {
        ++bits;
      }
    }
    EXPECT_LE(bits, 1);
    wrong += bits != 0 ? 1U : 0U;
  }
  EXPECT_EQ(wrong, c.damaged);
}

TEST(NetworkSim, OvertakesUnlessItMayNot) {
  for (const bool in_order : {false, true}) {
    network_sim net(4);
    ASSERT_TRUE(net.open(2, default_allocator()));
    network_conditions c = with(0, 0, 0, 40);
    c.in_order = in_order;
    net.set_conditions(c);
    send_many(net, 100);
    const auto here = all_to(net, 1);
    ASSERT_EQ(here.size(), 100U);
    int overtaken = 0;
    for (std::size_t i = 1; i < here.size(); ++i) {
      overtaken += std::stoi(here.at(i).what) < std::stoi(here.at(i - 1).what) ? 1 : 0;
    }
    EXPECT_EQ(overtaken > 10, !in_order);
    EXPECT_EQ(overtaken == 0, in_order);
  }
}

TEST(NetworkSim, HasOnlySoMuchRoom) {
  network_sim net(5);
  ASSERT_TRUE(net.open(2, default_allocator(), 8, 1000));
  network_conditions c;
  c.bytes_per_second = 10'000; // 100 bytes take 10 ms
  c.longest_queue = ms(45);
  net.set_conditions(0, 1, c);
  for (int i = 0; i < 9; ++i) {
    ASSERT_TRUE(net.send(0, 1, raw(std::string(100, 'x')), at(0)));
  }
  std::vector<std::uint64_t> when;
  for (const got &g : all_to(net, 1)) {
    when.push_back(g.when);
  }
  EXPECT_EQ(when, (std::vector<std::uint64_t>{20, 30, 40, 50, 60}));
  // The way back is free, but it has 8 places, and nothing larger than 1000 gets through.
  ASSERT_TRUE(net.send(1, 0, raw(std::string(1001, 'x')), at(0)));
  EXPECT_FALSE(net.due(0).has_value());
  for (int i = 0; i < 9; ++i) {
    ASSERT_TRUE(net.send(1, 0, raw(std::string(1000, 'x')), at(0)));
  }
  EXPECT_EQ(all_to(net, 0).size(), 8U);
  c.largest = 50;
  net.set_conditions(c);
  ASSERT_TRUE(net.send(1, 0, raw(std::string(51, 'x')), at(0)));
  EXPECT_FALSE(net.due().has_value());
  EXPECT_EQ(net.counts().lost, 4U + 1 + 1 + 1);
}

bool reaches(network_sim &net, network_sim::node from, network_sim::node to) {
  EXPECT_TRUE(net.send(from, to, raw("x"), at(0)));
  return !all_to(net, to).empty();
}

TEST(NetworkSim, LinksAreCutAndHealed) {
  network_sim net(6);
  ASSERT_TRUE(net.open(3, default_allocator()));
  ASSERT_TRUE(net.send(0, 1, raw("on its way"), at(0)));
  net.cut(0, 1);
  EXPECT_TRUE(all_to(net, 1).empty());
  EXPECT_FALSE(reaches(net, 0, 1) || reaches(net, 1, 0));
  EXPECT_TRUE(reaches(net, 0, 2));
  net.heal(0, 1);
  EXPECT_TRUE(reaches(net, 0, 1));
  net.cut_one_way(0, 1);
  EXPECT_FALSE(reaches(net, 0, 1));
  EXPECT_TRUE(reaches(net, 1, 0));
  net.isolate(2);
  EXPECT_FALSE(reaches(net, 0, 2) || reaches(net, 2, 1));
  net.heal();
  EXPECT_TRUE(reaches(net, 0, 2) && reaches(net, 2, 1) && reaches(net, 0, 1));
  net.cut(0, 99); // there is none
}

// --- streams ---------------------------------------------------------------------------------------------------------

using reactor = io::basic_reactor<io::manual_platform>;
using stream = io::sim_stream<reactor>;

/** Reads a stream to its end, or sends a text and finishes. */
struct reading {
  explicit reading(const reactor &r RELOCO_LIFETIMEBOUND) : op(r) {}
  void start(const stream &s RELOCO_LIFETIME_CAPTURE_BY_THIS) {
    from = reloco::optional<const stream &>(s);
    next();
  }
  void next() {
    RELOCO_UNSAFE("the tests keep this in place until the reactor has run out") {
      reading *const self = this;
      from->start_read(op, room, [self](result<std::size_t> n) noexcept { self->take(n); }, reloco::nullopt);
    }
  }
  void take(const result<std::size_t> &n) {
    if (n && *n != 0) {
      got += text(span<const std::byte>(room).first(*n));
      ++reads;
      next();
      return;
    }
    end = error_of(n);
    ended = true;
  }
  reloco::optional<const stream &> from{};
  std::vector<std::byte> room = std::vector<std::byte>(100);
  std::string got{};
  int reads{0};
  bool ended{false};
  error end{};
  stream::read_operation op;
};
struct writing {
  explicit writing(const reactor &r RELOCO_LIFETIMEBOUND) : op(r), fin(r) {}
  void start(const stream &s RELOCO_LIFETIME_CAPTURE_BY_THIS, std::string what) {
    to = reloco::optional<const stream &>(s);
    left = std::move(what);
    next();
  }
  void next() {
    RELOCO_UNSAFE("the tests keep this in place until the reactor has run out") {
      writing *const self = this;
      if (left.empty()) {
        to->start_finish(fin, [](result<void>) noexcept {}, reloco::nullopt);
        ended = true;
        return;
      }
      to->start_write(op, raw(left), [self](result<std::size_t> n) noexcept { self->sent(n); }, reloco::nullopt);
    }
  }
  void sent(const result<std::size_t> &n) {
    if (!n) {
      end = n.error();
      ended = true;
      return;
    }
    left.erase(0, *n);
    next();
  }
  reloco::optional<const stream &> to{};
  std::string left{};
  bool ended{false};
  error end{};
  stream::write_operation op;
  stream::finish_operation fin;
};

std::string some_text(std::size_t size) {
  std::string s;
  for (std::size_t i = 0; i < size; ++i) {
    s += static_cast<char>('a' + (i * 7 + i / 26) % 26);
  }
  return s;
}

class NetworkSimStream : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(r.open());
    ASSERT_TRUE(line.open(1000, default_allocator()));
  }
  reactor r;
  io::sim_stream_pair<reactor> line{r, 1};
  const stream a = line.first();
  const stream b = line.second();
};

TEST_F(NetworkSimStream, ArrivesWholeAndInOrder) {
  const std::string there = some_text(20'000);
  const std::string back = some_text(3000);
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(line.open(i % 2 == 0 ? 1000 : 7, default_allocator()));
    io::sim_stream_conditions c;
    c.delay = ms(20);
    c.jitter = ms(i >= 2 ? 30 : 0);
    c.in_pieces = i % 2 == 0;
    line.set_conditions(c);
    reading at_a(r);
    reading at_b(r);
    writing of_a(r);
    writing of_b(r);
    at_a.start(a);
    at_b.start(b);
    of_a.start(a, there);
    of_b.start(b, back);
    ASSERT_TRUE(r.run());
    EXPECT_EQ(at_b.got, there);
    EXPECT_EQ(at_a.got, back);
    EXPECT_TRUE(at_a.ended && at_b.ended && of_a.ended && of_b.ended);
    EXPECT_EQ(at_a.end, error{});
  }
}

TEST_F(NetworkSimStream, TakesItsTime) {
  io::sim_stream_conditions c;
  c.delay = ms(50);
  c.bytes_per_second = 1000;
  line.set_conditions(c);
  const instant begin = r.now();
  reading at_b(r);
  writing of_a(r);
  at_b.start(b);
  of_a.start(a, some_text(500));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(at_b.got.size(), 500U);
  EXPECT_EQ(r.now().abs_diff(begin), ms(550));
}

TEST_F(NetworkSimStream, BreaksWhereItShould) {
  const std::string there = some_text(300);
  for (std::uint64_t n = 0; n <= 301; ++n) {
    ASSERT_TRUE(line.open(1000, default_allocator()));
    line.break_after(n);
    reading at_a(r);
    reading at_b(r);
    writing of_a(r);
    at_a.start(a);
    at_b.start(b);
    of_a.start(a, there);
    ASSERT_TRUE(r.run());
    EXPECT_EQ(at_b.got, there.substr(0, static_cast<std::size_t>(n)));
    EXPECT_EQ(at_b.end, n <= 300 ? error::connection_reset : error{});
    EXPECT_EQ(at_a.ended, n <= 300) << "the other side is told, too";
  }
}

TEST_F(NetworkSimStream, StallsAndGoesOn) {
  line.stall();
  reading at_b(r);
  writing of_a(r);
  at_b.start(b);
  of_a.start(a, some_text(1500));
  ASSERT_TRUE(r.run());
  EXPECT_FALSE(at_b.ended || of_a.ended);
  EXPECT_EQ(of_a.left.size(), 500U) << "there is no more room";
  line.go_on();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(at_b.got.size(), 1500U);
  EXPECT_TRUE(at_b.ended);
  EXPECT_EQ(line.arrived(), 1500U);
}

TEST_F(NetworkSimStream, Closes) {
  reading at_b(r);
  writing of_a(r);
  writing of_b(r);
  of_a.start(a, "goodbye");
  ASSERT_TRUE(r.run());
  a.close();
  at_b.start(b);
  of_b.start(b, "are you there");
  ASSERT_TRUE(r.run());
  EXPECT_EQ(at_b.got, "goodbye");
  EXPECT_EQ(at_b.end, error{});
  EXPECT_EQ(of_b.end, error::broken_pipe);
  const io::sim_stream_pair<reactor> closed(r, 1);
  const stream c = closed.first();
  reading at_c(r);
  at_c.start(c);
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(at_c.ended);
}

// --- MQTT on a connection that breaks
// ----------------------------------------------------------------------------------

/** What a server remembers about a client whose session is not clean; messages with `exactly_once` both ways. */
struct broker_memory {
  bool is_known{false};
  std::set<int> held{};                // came, and may come again
  std::vector<std::string> received{}; // passed on
  struct message {
    std::string data;
    int stage; // 0: not received, 1: received, 2: done
  };
  std::vector<message> ours{{"first", 0}, {"second", 0}};
};

std::string packet(int type, const std::string &body) {
  EXPECT_LT(body.size(), 128U);
  return std::string{static_cast<char>(type), static_cast<char>(body.size())} + body;
}
std::string number(int id) { return {static_cast<char>(id >> 8), static_cast<char>(id & 0xFF)}; }

/** One connection of it. */
struct broker {
  broker(const reactor &r RELOCO_LIFETIMEBOUND, broker_memory &memory RELOCO_LIFETIMEBOUND,
         const stream &on RELOCO_LIFETIMEBOUND)
      : m(memory), s(on), reads(r), writes(r) {}
  void read() {
    RELOCO_UNSAFE("the test keeps this in place until the reactor has run out") {
      broker *const self = this;
      s.start_read(
          reads, room,
          [self](result<std::size_t> n) noexcept {
            if (n && *n != 0) {
              self->in += text(span<const std::byte>(self->room).first(*n));
              self->look();
              self->read();
            }
          },
          reloco::nullopt);
    }
  }
  void look() {
    while (in.size() >= 2 && in.size() >= 2U + static_cast<unsigned char>(in.at(1))) {
      const std::size_t size = static_cast<unsigned char>(in.at(1));
      const int type = static_cast<unsigned char>(in.at(0));
      const std::string body = in.substr(2, size);
      in.erase(0, 2 + size);
      take(type, body);
    }
    write();
  }
  void take(int type, const std::string &body) {
    const auto id = [&body](std::size_t i) {
      return static_cast<unsigned char>(body.at(i)) * 256 + static_cast<unsigned char>(body.at(i + 1));
    };
    switch (type >> 4) {
    case 1:
      out += "\x20\x02"s + (m.is_known ? '\1' : '\0') + '\0';
      m.is_known = true;
      for (std::size_t i = 0; i < m.ours.size(); ++i) {
        const auto &o = m.ours.at(i);
        const int n = static_cast<int>(i) + 100;
        if (o.stage == 0) {
          out += packet(0x3C, "\0\2in"s + number(n) + o.data);
        } else if (o.stage == 1) {
          out += packet(0x62, number(n));
        }
      }
      break;
    case 3: {
      const auto topic = static_cast<std::size_t>(id(0));
      const int n = id(2 + topic);
      if (m.held.insert(n).second) {
        m.received.push_back(body.substr(4 + topic));
      }
      out += packet(0x50, number(n));
      break;
    }
    case 5:
      m.ours.at(static_cast<std::size_t>(id(0)) - 100).stage = 1;
      out += packet(0x62, number(id(0)));
      break;
    case 6:
      m.held.erase(id(0));
      out += packet(0x70, number(id(0)));
      break;
    case 7:
      m.ours.at(static_cast<std::size_t>(id(0)) - 100).stage = 2;
      break;
    default:
      break;
    }
  }
  void write() {
    if (writes.busy() || out.empty()) {
      return;
    }
    RELOCO_UNSAFE("the test keeps this in place until the reactor has run out") {
      broker *const self = this;
      s.start_write(
          writes, raw(out),
          [self](result<std::size_t> n) noexcept {
            self->out.erase(0, n ? *n : self->out.size());
            self->write();
          },
          reloco::nullopt);
    }
  }
  broker_memory &m;
  const stream &s;
  std::string in{};
  std::string out{};
  std::vector<std::byte> room = std::vector<std::byte>(64);
  stream::read_operation reads;
  stream::write_operation writes;
};

using mqtt_client = io::mqtt_client<reactor, 4>;

/** The program: three messages to send, each until the server has it, and those it gets. */
struct greenhouse {
  struct message {
    std::string data;
    std::uint16_t id;
  };
  std::vector<message> mine{{"one", 0}, {"two", 0}, {"three", 0}};
  std::vector<std::string> received{};
  std::size_t published{0};
  error end{};
};

/** One connection, which breaks after @p bytes, if that is a number. Returns how many bytes it took. */
std::uint64_t connect_once(const test_cell<greenhouse> &house, const mqtt_client &client, broker_memory &memory,
                           reloco::optional<std::uint64_t> bytes, std::uint64_t seed) {
  reactor r;
  EXPECT_TRUE(r.open());
  io::sim_stream_pair<reactor> line(r, seed);
  EXPECT_TRUE(line.open(500, default_allocator()));
  io::sim_stream_conditions c;
  c.delay = ms(5);
  c.in_pieces = true;
  line.set_conditions(c);
  if (bytes.has_value()) {
    line.break_after(*bytes);
  }
  const stream ours = line.first();
  const stream theirs = line.second();
  broker server(r, memory, theirs);
  server.read();
  mqtt::connect_options options;
  options.client_id = "greenhouse";
  options.clean_session = false;
  const auto on_event = [&house, &client](const mqtt::event &e) noexcept {
    mqtt::publish_options exact;
    exact.qos = mqtt::quality::exactly_once;
    if (e.kind == mqtt::event_kind::connected) {
      for (greenhouse::message &m : house->mine) {
        if (m.id == 0) {
          m.id = client.publish("out", string_view(m.data.data(), m.data.size()), exact).value_or(std::uint16_t{0});
          EXPECT_NE(m.id, 0);
        } else if (client.unacknowledged(m.id)) {
          EXPECT_TRUE(client.publish_again(m.id, "out", raw(m.data), exact));
        }
      }
    } else if (e.kind == mqtt::event_kind::message) {
      house->received.push_back(text(e.data));
    } else if (e.kind == mqtt::event_kind::published) {
      ++house->published;
    }
  };
  io::mqtt_run<stream, 4> run(r, client);
  typename reactor::timer goodbye;
  goodbye.on_expiry([&client]() noexcept { client.disconnect(); });
  if (!bytes.has_value()) {
    goodbye.start_after(r, duration::from_secs(5));
  }
  run.start(ours, options, on_event, [&house, &ours](result<void> end) noexcept {
    house->end = error_of(end);
    ours.close();
  });
  EXPECT_TRUE(r.run());
  EXPECT_FALSE(run.busy());
  return line.arrived();
}

void expect_all_once(const test_cell<greenhouse> &house, const broker_memory &memory) {
  EXPECT_EQ(house->end, error{});
  EXPECT_EQ(memory.received, (std::vector{"one"s, "two"s, "three"s}));
  EXPECT_EQ(house->received, (std::vector{"first"s, "second"s}));
  EXPECT_TRUE(memory.held.empty());
  for (const auto &o : memory.ours) {
    EXPECT_EQ(o.stage, 2);
  }
}

TEST(NetworkSimMqtt, ExactlyOnceWhereverItBreaks) {
  std::uint64_t whole = 1000;
  for (std::uint64_t n = 0; n < whole; ++n) {
    SCOPED_TRACE(n);
    const mqtt_client client;
    const test_cell<greenhouse> house{};
    broker_memory memory;
    if (n != 0) {
      (void)connect_once(house, client, memory, n, n);
      EXPECT_EQ(house->end, error::connection_reset);
      (void)connect_once(house, client, memory, n * 7 % 90 + 1, n); // and once more
    }
    const std::uint64_t took = connect_once(house, client, memory, reloco::nullopt, n);
    whole = n == 0 ? took : whole;
    expect_all_once(house, memory);
    if (HasFailure()) {
      return;
    }
  }
  EXPECT_GT(whole, 100U);
}

// --- CoAP on a bad network -------------------------------------------------------------------------------------------

#if RELOCO_IO_HAS_SOCKETS
using socket = io::sim_socket<reactor>;

TEST(NetworkSimSocket, SendsAndReceives) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::sim_network<reactor> net(r, 1);
  ASSERT_TRUE(net.open(3, default_allocator()));
  const socket a = net.socket(0);
  const socket b = net.socket(1);
  EXPECT_EQ(a.local_address(), net.address(0));
  const socket c = net.socket(2);
  const test_cell<std::string> got{};
  const test_cell<reloco::array<std::byte, 10>> room{};
  reloco::array<std::byte, 10> room2{};
  const reactor::cancel_signal stop(r);
  socket::send_operation send(r);
  socket::receive_operation receive(r);
  socket::receive_operation other(r);
  const auto take = [&got, &room, &net](const result<reloco::net::udp_socket::datagram> &d) noexcept {
    ASSERT_TRUE(d);
    EXPECT_EQ(d->sender, net.address(0));
    *got += text(room->as_span().first(d->size)) + ";";
  };
  const instant begin = r.now();
  io::async_receive_from(receive, b, room->as_span(), take);
  io::async_receive_from(
      other, c, room2.as_span(), [&got](auto d) noexcept { *got += d ? "?"s : "canceled"s; },
      reloco::optional<const reactor::cancel_signal &>(stop));
  io::async_send_to(send, a, string_view("hello").as_bytes(), net.address(1),
                    [](result<std::size_t> n) noexcept { EXPECT_EQ(n.value_or(0U), 5U); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*got, "hello;");
  EXPECT_EQ(r.now().abs_diff(begin), ms(10));
  io::async_send_to(send, a, string_view("nobody").as_bytes(), {reloco::net::ipv4_address(9, 9, 9, 9), 9},
                    [](result<std::size_t> n) noexcept { EXPECT_TRUE(n); });
  stop.emit();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*got, "hello;canceled");
}

struct coap_client {
  explicit coap_client(const reactor &r RELOCO_LIFETIMEBOUND) : get(r) {}
  void ask(const socket &s RELOCO_LIFETIME_CAPTURE_BY_THIS, const reloco::net::socket_address &server, int n) {
    reloco::coap::message_writer w(request.as_span());
    w.begin(reloco::coap::type::confirmable, reloco::coap::code::post, static_cast<std::uint16_t>(n));
    w.uri_path("add");
    size = w.finish(raw(std::to_string(n))).value().size();
    RELOCO_UNSAFE("the test keeps this in place until the reactor has run out") {
      coap_client *const self = this;
      get.start(s, server, request.as_span().first(size), room.as_span(),
                [self](result<reloco::coap::message> m) noexcept {
                  self->answer = m ? text(m->payload()) : std::string(1, '?');
                });
    }
  }
  reloco::array<std::byte, 100> request{};
  reloco::array<std::byte, 200> room{};
  std::size_t size{0};
  std::string answer{};
  io::coap_exchange<reactor, socket> get;
};

TEST(NetworkSimCoap, EachRequestCountsOnce) {
  int unanswered = 0;
  for (std::uint64_t seed = 0; seed < 20; ++seed) {
    SCOPED_TRACE(seed);
    reactor r;
    ASSERT_TRUE(r.open());
    io::sim_network<reactor> net(r, seed);
    ASSERT_TRUE(net.open(2, default_allocator()));
    net.set_conditions(with(150, 200, 0, 300));
    const socket ours = net.socket(0);
    const socket theirs = net.socket(1);
    const test_cell<std::vector<std::string>> served{};
    io::coap_server<reactor, 4, 200, socket> server(r);
    server.start(
        theirs,
        [&served](io::coap_call &call) noexcept {
          served->push_back(text(call.request().payload()));
          call.respond(reloco::coap::code::changed, raw("done " + served->at(served->size() - 1)));
        },
        [](result<void> end) noexcept { EXPECT_TRUE(end); });
    coap_client client(r);
    for (int n = 1; n <= 40; ++n) {
      client.ask(ours, net.address(1), n);
      ASSERT_TRUE(r.run());
      ASSERT_FALSE(client.get.busy());
      unanswered += client.answer == "?" ? 1 : 0;
      EXPECT_TRUE(client.answer == "?" || client.answer == "done " + std::to_string(n)) << client.answer;
    }
    std::set<std::string> once;
    for (const std::string &s : *served) {
      EXPECT_TRUE(once.insert(s).second) << s << " was done twice";
    }
    server.cancel();
    ASSERT_TRUE(r.run());
  }
  EXPECT_LT(unanswered, 20); // of 800
}
#endif

} // namespace
