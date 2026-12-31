// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// http3.hpp: a client and a server over a simulated network, and each of them against somebody who does not keep to the
// rules. It needs the crypto library that RELOCO_CRYPTO_* names; without one there is nothing to test.

#include <gtest/gtest.h>

#include "quic_network.hpp"

#include <reloco/http3.hpp>
#include <reloco/unique_ptr.hpp>

#include <algorithm>
#include <map>
#include <string>

namespace quic_tests {
namespace {

namespace http = reloco::http;
namespace http3 = reloco::http3;
using http3::event_kind;
using http3::reason;
using reloco::error;

constexpr std::size_t slots = 9;
constexpr std::size_t window = 4096;

/** @brief Two connections and what is between them. */
template <typename Block> struct link {
  using connection = quic::connection<toy_tls, Block>;
  using memory = quic::storage<slots, window, 64>;

  reloco::unique_ptr<memory> client_memory = reloco::unique_ptr<memory>::try_create().value();
  reloco::unique_ptr<memory> server_memory = reloco::unique_ptr<memory>::try_create().value();
  reloco::unique_ptr<wire> to_server = reloco::unique_ptr<wire>::try_create().value();
  reloco::unique_ptr<wire> to_client = reloco::unique_ptr<wire>::try_create().value();
  wire::conditions how{};
  reloco::xoshiro256ss random{1};
  std::uint64_t now{0};
  reloco::array<std::byte, 1200> room{};

  [[nodiscard]] instant time() const { return at_millis(now); }
  void pump(connection &client, connection &server) {
    while (const std::size_t n = client.poll(room.as_span(), time())) {
      to_server->send(room.as_span().first(n), now, how, random);
    }
    while (const std::size_t n = server.poll(room.as_span(), time())) {
      to_client->send(room.as_span().first(n), now, how, random);
    }
  }
  /** @brief To the next moment when something happens, but no further than 20 ms. */
  void step(connection &client, connection &server) {
    pump(client, server);
    now = std::min({now + 20, std::max(now + 1, to_server->next()), std::max(now + 1, to_client->next())});
    while (const std::size_t n = to_server->receive(now, room.as_span())) {
      EXPECT_TRUE(server.handle(room.as_span().first(n), time()));
    }
    while (const std::size_t n = to_client->receive(now, room.as_span())) {
      EXPECT_TRUE(client.handle(room.as_span().first(n), time()));
    }
    pump(client, server);
  }
};

template <typename Block, std::size_t Table = 0, std::uint16_t Pushes = 0> struct world {
  using connection = typename link<Block>::connection;
  using session = http3::session<connection>;

  link<Block> net;
  http3::storage<slots, 2048, Table> client_rooms;
  http3::storage<slots, 2048, Table> server_rooms;
  connection client_quic{quic::side::client, toy_tls(200), net.client_memory->rooms(), http3::for_client(Pushes),
                         seed_of(1)};
  connection server_quic{quic::side::server, toy_tls(200), net.server_memory->rooms(),
                         http3::for_server(Pushes != 0  ? 1
                                           : Table == 0 ? 5
                                                        : 3),
                         seed_of(100)};
  session client{client_quic, client_rooms.rooms()};
  session server{server_quic, server_rooms.rooms()};

  world() { EXPECT_TRUE(client.quic().start(at_millis(0))); }
  void step() { net.step(client.quic(), server.quic()); }
};

/** @brief What a program keeps of an event. */
struct seen {
  event_kind kind{event_kind::none};
  http3::stream_id stream{0};
  bool end{false};
  unsigned status{0};
  reason why{reason::none};
  std::uint64_t code{0};
  std::string text{}; // the target, then the headers; or the data
  reloco::optional<std::uint64_t> push{};
};
void add(std::string &to, string_view text) {
  for (const char c : text) {
    to.push_back(c);
  }
}
[[maybe_unused]] seen keep(const http3::event &e) {
  seen s;
  s.kind = e.kind;
  s.stream = e.stream;
  s.end = e.end;
  s.status = e.status;
  s.why = e.why;
  s.code = e.code;
  s.push = e.push;
  add(s.text, e.method);
  add(s.text, e.target);
  for (const http::header &h : e.headers.all()) {
    add(s.text, "|");
    add(s.text, h.name);
    add(s.text, "=");
    add(s.text, h.value);
  }
  for (const std::byte b : e.data) {
    s.text.push_back(static_cast<char>(std::to_integer<unsigned char>(b)));
  }
  return s;
}
template <typename World> seen wait(World &w, bool at_client, int most = 200) {
  for (int i = 0; i < most; ++i) {
    const auto e = at_client ? w.client.next(w.net.time()) : w.server.next(w.net.time());
    EXPECT_TRUE(e);
    if (!e) {
      return {};
    }
    if (e->kind != event_kind::none) {
      return keep(*e);
    }
    w.step();
  }
  return {};
}

QUIC_TEST(Http3, RequestAndResponse) {
  world<Block> w;
  EXPECT_EQ(w.client.request({}, true).error(), error::busy); // the connection is not there yet
  seen e = wait(w, true);
  ASSERT_EQ(e.kind, event_kind::may_request);
  const reloco::array<http::header, 2> headers{{{"user-agent", "test"}, {"x-a", "b"}}};
  http3::request_head head;
  head.method = "POST";
  head.target = "/a?b";
  head.authority = "example.org";
  head.headers = headers.as_span();
  const auto id = w.client.request(head, false);
  ASSERT_TRUE(id);
  EXPECT_EQ(w.client.write(*id, string_view("hello").as_bytes(), true).value_or(0), 5U);
  e = wait(w, false);
  ASSERT_EQ(e.kind, event_kind::request);
  EXPECT_EQ(e.text, "POST/a?b|user-agent=test|x-a=b");
  EXPECT_FALSE(e.end);
  e = wait(w, false);
  ASSERT_EQ(e.kind, event_kind::data);
  EXPECT_EQ(e.text, "hello");
  EXPECT_TRUE(e.end);
  EXPECT_EQ(w.server.write(e.stream, {}, true).error(), error::invalid_state); // no response yet
  ASSERT_TRUE(w.server.respond(e.stream, 103, {}, false));
  ASSERT_TRUE(w.server.respond(e.stream, 200, headers.as_span(), false));
  EXPECT_EQ(w.server.respond(e.stream, 200, {}, false).error(), error::invalid_state);
  ASSERT_TRUE(w.server.write(e.stream, string_view("answer").as_bytes(), false));
  const reloco::array<http::header, 1> trailers{{{"x-sum", "1"}}};
  ASSERT_TRUE(w.server.finish(e.stream, trailers.as_span()));
  EXPECT_EQ(w.server.open(), 0U);
  e = wait(w, true);
  EXPECT_TRUE(e.kind == event_kind::response && e.status == 103 && !e.end);
  e = wait(w, true);
  EXPECT_TRUE(e.kind == event_kind::response && e.status == 200 && !e.end);
  EXPECT_EQ(e.text, "|user-agent=test|x-a=b");
  e = wait(w, true);
  EXPECT_TRUE(e.kind == event_kind::data && e.text == "answer");
  e = wait(w, true);
  EXPECT_TRUE(e.kind == event_kind::trailers && e.end && e.text == "|x-sum=1");
  EXPECT_EQ(wait(w, true, 10).kind, event_kind::none);
  EXPECT_EQ(w.client.open(), 0U);
  w.client.quic().close(static_cast<std::uint64_t>(reason::none), w.net.time());
  e = wait(w, false);
  EXPECT_EQ(e.kind, event_kind::closed);
  EXPECT_EQ(e.code, 0x100U);
}

template <typename Block, std::size_t Table> void many_large_ones() {
  world<Block, Table> w;
  w.net.how.lost = 10;
  w.net.how.doubled = 10;
  w.net.how.slowest = 15;
  constexpr int requests = 40;
  static constexpr std::size_t size = 9000; // static: MSVC wants it captured otherwise
  std::string body;
  for (std::size_t i = 0; i < size; ++i) {
    body.push_back(static_cast<char>('a' + (i * 7 + i / 100) % 26));
  }
  struct one {
    std::size_t sent{0};
    std::string got{};
    bool done{false};
  };
  const reloco::array<http::header, 3> headers{
      {{"user-agent", "somebody with a name"}, {"x-much-used", "again and again"}, {"cookie", "chocolate"}}};
  const std::string seen_headers = "|user-agent=somebody with a name|x-much-used=again and again|cookie=chocolate";
  http3::request_head head;
  head.headers = headers.as_span();
  std::map<http3::stream_id, one> asked;
  std::map<http3::stream_id, one> served;
  int begun = 0;
  int done = 0;
  const auto more = [&body](auto &session, http3::stream_id id, one &o) {
    while (o.sent < size) {
      const auto n = session.write(id, string_view(body).substr(o.sent, size - o.sent).as_bytes(), true);
      ASSERT_TRUE(n);
      o.sent += *n;
      if (*n == 0) {
        break;
      }
    }
  };
  for (int turn = 0; done < requests || w.client.open() != 0; ++turn) { // an answer may end before its request does
    ASSERT_LT(turn, 20000);
    while (begun < requests) {
      const auto id = w.client.request(head, false);
      if (!id) {
        ASSERT_EQ(id.error(), error::busy);
        break;
      }
      ++begun;
      more(w.client, *id, asked[*id]);
    }
    for (;;) {
      const auto e = w.server.next(w.net.time());
      ASSERT_TRUE(e);
      if (e->kind == event_kind::none) {
        break;
      }
      const seen s = keep(*e);
      one &o = served[s.stream];
      if (s.kind == event_kind::request) {
        EXPECT_EQ(s.text, "GET/" + seen_headers);
        ASSERT_TRUE(w.server.respond(s.stream, 200, headers.as_span(), false));
        more(w.server, s.stream, o);
      } else if (s.kind == event_kind::writable) {
        more(w.server, s.stream, o);
      } else {
        ASSERT_EQ(s.kind, event_kind::data);
        o.got += s.text;
        if (s.end) {
          EXPECT_TRUE(o.got == body);
        }
      }
    }
    for (;;) {
      const auto e = w.client.next(w.net.time());
      ASSERT_TRUE(e);
      if (e->kind == event_kind::none) {
        break;
      }
      const seen s = keep(*e);
      if (s.kind == event_kind::writable) {
        more(w.client, s.stream, asked[s.stream]);
      } else if (s.kind == event_kind::data) {
        one &o = asked[s.stream];
        o.got += s.text;
        if (s.end) {
          EXPECT_TRUE(o.got == body);
          ++done;
        }
      } else {
        ASSERT_TRUE(s.kind == event_kind::response || s.kind == event_kind::may_request)
            << static_cast<int>(s.kind) << ' ' << s.stream << " why " << std::hex << static_cast<std::uint64_t>(s.why)
            << " code " << s.code;
        EXPECT_TRUE(s.kind != event_kind::response || s.text == seen_headers);
      }
    }
    w.step();
  }
  EXPECT_EQ(done, requests);
}
QUIC_TEST(Http3, ManyLargeOnesOnABadNetwork) { many_large_ones<Block, 0>(); }
QUIC_TEST(Http3, ManyLargeOnesWithATable) { many_large_ones<Block, 1024>(); }

QUIC_TEST(Http3, GivingUp) {
  world<Block> w;
  (void)wait(w, true, 10);
  const auto a = w.client.request({}, false);
  const auto b = w.client.request({}, false);
  ASSERT_TRUE(a && b);
  EXPECT_EQ(wait(w, false).kind, event_kind::request);
  EXPECT_EQ(wait(w, false).kind, event_kind::request);
  w.client.reset(*a);
  seen e = wait(w, false);
  EXPECT_TRUE(e.kind == event_kind::reset && e.stream == *a && e.why == reason::cancelled);
  EXPECT_EQ(w.server.respond(*a, 200, {}, true).error(), error::not_found);
  w.server.reset(*b, reason::rejected);
  e = wait(w, true);
  EXPECT_TRUE(e.kind == event_kind::reset && e.stream == *b && e.why == reason::rejected);
  EXPECT_EQ(w.client.open(), 0U);
  EXPECT_EQ(w.server.open(), 0U);
}

QUIC_TEST(Http3, GoingAway) {
  world<Block> w;
  (void)wait(w, true, 10);
  const auto a = w.client.request({}, true);
  ASSERT_TRUE(a);
  EXPECT_EQ(wait(w, false).kind, event_kind::request);
  w.server.go_away();
  const auto late = w.client.request({}, true); // crosses with it
  ASSERT_TRUE(late);
  seen e = wait(w, false, 10);
  EXPECT_EQ(e.kind, event_kind::none); // that one is not for the program
  e = wait(w, true);
  EXPECT_TRUE(e.kind == event_kind::reset && e.stream == *late && e.why == reason::rejected);
  EXPECT_EQ(wait(w, true).kind, event_kind::going_away);
  EXPECT_EQ(w.client.request({}, true).error(), error::invalid_state);
  ASSERT_TRUE(w.server.respond(*a, 204, {}, true));
  e = wait(w, true);
  EXPECT_TRUE(e.kind == event_kind::response && e.status == 204 && e.end);
}

QUIC_TEST(Http3, PausedStreamsStopTheOtherSide) {
  world<Block> w;
  (void)wait(w, true, 10);
  const auto a = w.client.request({}, false);
  ASSERT_TRUE(a);
  EXPECT_EQ(wait(w, false).kind, event_kind::request);
  w.server.pause(*a);
  const reloco::array<std::byte, 4096> some{};
  std::size_t taken = 0;
  for (int i = 0; i < 60; ++i) {
    const auto n = w.client.write(*a, some.as_span(), false);
    ASSERT_TRUE(n);
    taken += *n;
    ASSERT_TRUE(w.client.next(w.net.time()));
    const auto e = w.server.next(w.net.time());
    ASSERT_TRUE(e);
    EXPECT_EQ(e->kind, event_kind::none);
    w.step();
  }
  EXPECT_LE(taken, 2 * window);
  EXPECT_GT(taken, window);
  w.server.resume(*a);
  EXPECT_EQ(wait(w, false).kind, event_kind::data);
}

QUIC_TEST(Http3, WhatMayBeSent) {
  world<Block> w;
  (void)wait(w, true, 10);
  const reloco::array<http::header, 1> large_name{{{"X-A", "b"}}};
  const reloco::array<http::header, 1> of_connection{{{"connection", "close"}}};
  http3::request_head head;
  head.headers = large_name.as_span();
  EXPECT_EQ(w.client.request(head, true).error(), error::invalid_argument);
  head.headers = of_connection.as_span();
  EXPECT_EQ(w.client.request(head, true).error(), error::invalid_argument);
  head.headers = {};
  head.target = "";
  EXPECT_EQ(w.client.request(head, true).error(), error::invalid_argument);
  head.target = "/";
  std::string much;
  for (int i = 0; i < 2100; ++i) {
    much.push_back('~');
  }
  const reloco::array<http::header, 1> large{{{"x", string_view(much)}}};
  head.headers = large.as_span();
  EXPECT_EQ(w.client.request(head, true).error(), error::message_too_large);
  EXPECT_EQ(w.client.open(), 0U);
}

/** @brief A session, and somebody who writes what they like. */
template <typename Block, std::size_t Table = 0> struct against {
  using connection = typename link<Block>::connection;
  link<Block> net;
  http3::storage<slots, 2048, Table> rooms;
  connection raw;
  connection own;
  http3::session<connection> session;
  bool server;

  explicit against(bool is_server, quic::settings own_settings = http3::for_server(Table == 0 ? 5 : 3))
      : raw(is_server ? quic::side::client : quic::side::server, toy_tls(0), net.client_memory->rooms(),
            is_server ? http3::for_client() : http3::for_server(5), seed_of(1)),
        own(is_server ? quic::side::server : quic::side::client, toy_tls(0), net.server_memory->rooms(), own_settings,
            seed_of(100)), // a client would allow no streams: see what it says to them
        session(own, rooms.rooms()), server(is_server) {
    EXPECT_TRUE((server ? raw : session.quic()).start(at_millis(0)));
    for (int i = 0; i < 10; ++i) {
      EXPECT_TRUE(session.next(net.time()));
      step();
    }
    while (raw.next().kind != quic::event_kind::none) {
    }
  }
  void step() {
    if (server) {
      net.step(raw, session.quic());
    } else {
      net.step(session.quic(), raw);
    }
  }
  template <std::size_t N> quic::stream_id send(quic::direction d, const reloco::array<int, N> &v, bool end) {
    const auto id = raw.open(d);
    EXPECT_TRUE(id);
    const quic::stream_id where = id.value_or(0);
    send_on(where, v, end);
    return where;
  }
  template <std::size_t N> void send_on(quic::stream_id id, const reloco::array<int, N> &v, bool end) {
    reloco::array<std::byte, N> b{};
    for (std::size_t i = 0; i < N; ++i) {
      b[i] = static_cast<std::byte>(v[i]);
    }
    EXPECT_TRUE(raw.write(id, b.as_span(), end));
  }
  /** @brief The next event, if there is one within a short time. */
  seen event() {
    for (int i = 0; i < 12; ++i) {
      const auto e = session.next(net.time());
      if (!e) {
        return {};
      }
      if (e->kind != event_kind::none) {
        return keep(*e);
      }
      step();
    }
    return {};
  }
  /** @brief With what the session ends the connection; 0 if it does not. */
  std::uint64_t code() {
    for (int i = 0; i < 12; ++i) {
      (void)session.next(net.time());
      step();
      for (auto e = raw.next(); e.kind != quic::event_kind::none; e = raw.next()) {
        if (e.kind == quic::event_kind::closed) {
          return e.by_application ? e.code : 1;
        }
      }
    }
    return 0;
  }
  /** @brief With what it ends the stream. */
  std::uint64_t reset_code() {
    for (int i = 0; i < 12; ++i) {
      EXPECT_TRUE(session.next(net.time()));
      step();
      for (auto e = raw.next(); e.kind != quic::event_kind::none; e = raw.next()) {
        EXPECT_NE(e.kind, quic::event_kind::closed) << std::hex << e.code;
        if (e.kind == quic::event_kind::reset) {
          return e.code;
        }
      }
    }
    return 0;
  }
};
constexpr auto both = quic::direction::both;
constexpr auto one_way = quic::direction::send_only;
template <typename... T> constexpr reloco::array<int, sizeof...(T)> these(T... v) { return {v...}; }

template <typename Block, std::size_t Table = 0, std::size_t N = 0>
std::uint64_t code_for(bool server, quic::direction d, const reloco::array<int, N> &v, bool end = false) {
  against<Block, Table> w(server);
  (void)w.send(d, v, end);
  return w.code();
}
template <typename Block, std::size_t N> std::uint64_t reset_for(const reloco::array<int, N> &v) {
  against<Block> w(true);
  (void)w.send(both, v, true);
  return w.reset_code();
}

QUIC_TEST(Http3, BadControlStreams) {
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 0)), 0U);           // no settings to speak of
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 7, 1, 0)), 0x10AU);    // something before them
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 0, 4, 0)), 0x105U); // twice
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 2, 2, 0)), 0x109U); // a setting of HTTP/2
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 4, 6, 9, 6, 9)), 0x109U);
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 1, 6)), 0x106U);       // half a setting
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 0, 0, 1, 1)), 0x105U); // data
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 0), true), 0x104U);    // it may not end
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 0, 7, 2, 0, 0)), 0x106U);
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 0, 13, 1, 5, 13, 1, 4)), 0x108U); // allows fewer pushes
  EXPECT_EQ(code_for<Block>(false, one_way, these(0, 4, 0, 13, 1, 5)), 0x105U);          // a server says nothing of it
  EXPECT_EQ(code_for<Block>(false, one_way, these(0, 4, 0, 7, 1, 4, 7, 1, 8)), 0x108U);  // goes away later than it said
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 0, 0x21, 3, 1, 2, 3, 0x21, 0)), 0U); // unknown ones
  EXPECT_EQ(code_for<Block>(true, one_way, these(1, 0)), 0x103U);                           // a push of a client
  EXPECT_EQ(code_for<Block>(false, one_way, these(1, 0)), 0x108U);
  EXPECT_EQ(code_for<Block>(true, one_way, these(2, 0x20)), 0U);
  EXPECT_EQ(code_for<Block>(true, one_way, these(2, 0x3F, 0x10)), 0x201U); // a table
  EXPECT_EQ(code_for<Block>(true, one_way, these(3, 0x41, 0x7F, 0x80, 0x01)), 0U);
  EXPECT_EQ(code_for<Block>(true, one_way, these(3, 0x81)), 0x202U); // saw headers that were never sent
  EXPECT_EQ(code_for<Block>(false, both, these(0)), 0x103U);         // a server that asks
  against<Block> w(true);
  (void)w.send(one_way, these(0, 4, 0), false);
  (void)w.send(one_way, these(0, 4, 0), false);
  EXPECT_EQ(w.code(), 0x103U); // two
}

QUIC_TEST(Http3, BadRequests) {
  // :method GET, :scheme https, :path /
  EXPECT_EQ(code_for<Block>(true, both, these(0, 1, 1)), 0x105U);                            // data first
  EXPECT_EQ(code_for<Block>(true, both, these(4, 0)), 0x105U);                               // settings
  EXPECT_EQ(code_for<Block>(true, both, these(1, 5, 0, 0, 0xD1, 0xD7, 0xC1, 5, 0)), 0x105U); // a push
  EXPECT_EQ(code_for<Block>(true, both, these(1, 5, 0, 0, 0xD1), true), 0x106U);             // cut off
  EXPECT_EQ(code_for<Block>(true, both, these(1, 5, 0, 0, 0xD1, 0xD7, 0xC1, 0, 2, 1), true), 0x106U);
  EXPECT_EQ(code_for<Block>(true, both, these(1, 3, 2, 0, 0x80)), 0x200U);        // needs a table
  EXPECT_EQ(reset_for<Block>(these(0x21, 0)), 0x10DU);                            // no headers at all
  EXPECT_EQ(reset_for<Block>(these(1, 4, 0, 0, 0xD1, 0xD7)), 0x10EU);             // no path
  EXPECT_EQ(reset_for<Block>(these(1, 6, 0, 0, 0xD1, 0xD1, 0xD7, 0xC1)), 0x10EU); // two methods
  EXPECT_EQ(reset_for<Block>(these(1, 6, 0, 0, 0xD1, 0xD7, 0xC1, 0xD9)), 0x10EU); // a status
  EXPECT_EQ(reset_for<Block>(these(1, 8, 0, 0, 0xD1, 0xD7, 0xC1, 0x54, 1, '3', 0, 2, 1, 2)), 0x10EU); // not 3 bytes
  EXPECT_EQ(reset_for<Block>(these(1, 8, 0, 0, 0xD1, 0xD7, 0xC1, 0x54, 1, '1', 0, 2, 1, 2)), 0x10EU);
  EXPECT_EQ(reset_for<Block>(these(1, 0x4F, 0xFF, 0)), 0x107U); // larger than any
}

QUIC_TEST(Http3, UnusualButRight) {
  against<Block> w(true);
  // An unknown frame before, between and after; the end comes on its own.
  const auto id = w.send(both, these(0x21, 1, 9, 1, 5, 0, 0, 0xD1, 0xD7, 0xC1, 0x40, 0x21, 0, 0, 1, 'x', 0, 0), false);
  seen e = w.event();
  EXPECT_TRUE(e.kind == event_kind::request && !e.end);
  EXPECT_EQ(e.text, "GET/");
  e = w.event();
  EXPECT_TRUE(e.kind == event_kind::data && e.text == "x" && !e.end);
  EXPECT_EQ(w.event().kind, event_kind::none);
  w.send_on(id, these(0x21, 0), true);
  e = w.event();
  EXPECT_TRUE(e.kind == event_kind::data && e.text.empty() && e.end);
  ASSERT_TRUE(w.session.respond(id, 200, {}, true));
  EXPECT_EQ(w.session.open(), 0U);
  // Byte by byte.
  const auto slow = w.send(both, these(1), false);
  for (const int b : {5, 0, 0, 0xD1, 0xD7}) {
    EXPECT_EQ(w.event().kind, event_kind::none);
    w.send_on(slow, these(b), false);
  }
  w.send_on(slow, these(0xC1), true);
  e = w.event();
  EXPECT_TRUE(e.kind == event_kind::request && e.end && e.stream == slow);
}

TEST(HttpPriority, ReadsAndWrites) {
  const auto is = [](string_view text, int urgency, bool incremental) {
    const auto p = http::read_priority(text);
    return p && p->urgency == urgency && p->incremental == incremental;
  };
  EXPECT_TRUE(is("", 3, false));
  EXPECT_TRUE(is("u=0", 0, false));
  EXPECT_TRUE(is("  u=5 ,\t i  ", 5, true));
  EXPECT_TRUE(is("i=?0, u=7", 7, false));
  EXPECT_TRUE(is("i=?1", 3, true));
  EXPECT_TRUE(is("u=8, i=1", 3, false)); // these make no sense
  EXPECT_TRUE(is("u=-1", 3, false));
  EXPECT_TRUE(is("u=1.5", 3, false));
  EXPECT_TRUE(is("u=2, u=1", 1, false));
  EXPECT_TRUE(is("u", 3, false));
  EXPECT_TRUE(is("a=\"x,\\\"u=1\", b=:YQ==:, c=(1 \"a\";q to/k);z, d=@12, *e.f=*x;y=1.5, u=4;v", 4, false));
  for (const string_view bad : {"u=", "u=1,", "U=1", "u=1 i", "=1", "u=1;", "a=\"x", "a=(1", "a=(1\"b\")", "i=?2",
                                "u=1,,i", "a=@1.5", "a=1.", "a=\"\\", "u=12345678901234567"}) {
    std::string name;
    add(name, bad);
    EXPECT_FALSE(http::read_priority(bad)) << name;
  }
  EXPECT_EQ(http::priority_text({9, true}).view(), "u=7, i");
  EXPECT_EQ(http::priority_text({0, false}).view(), "u=0");
  EXPECT_TRUE(http::read_priority("i", {1, false})->urgency == 1);
}

/** @brief Asks for three things of 3000 bytes, and gives the order in which they came to their end. */
template <typename Block>
std::string order_of(http::priority a, http::priority b, http::priority c, bool change, bool by_server = false) {
  world<Block> w;
  (void)wait(w, true, 10);
  reloco::array<http3::stream_id, 3> ids{};
  const reloco::array<http::priority, 3> all{{a, b, c}};
  for (std::size_t i = 0; i < 3; ++i) {
    http3::request_head head;
    if (!change) {
      head.priority = all[i];
    }
    ids[i] = w.client.request(head, true).value_or(99);
    EXPECT_TRUE(!change || by_server || w.client.prioritize(ids[i], all[i]));
  }
  for (int i = 0; i < 3; ++i) {
    const auto e = w.server.next(w.net.time());
    if (!e || e->kind != event_kind::request) {
      w.step();
      --i;
      continue;
    }
    EXPECT_TRUE(change || e->priority.urgency == all[e->stream / 4].urgency);
  }
  for (int i = 0; i < 5; ++i) { // so that changes have come, and the window of the network is all there
    w.step();
    const auto e = w.server.next(w.net.time());
    EXPECT_TRUE(e && e->kind == event_kind::none);
  }
  const reloco::array<std::byte, 3000> body{};
  for (const http3::stream_id id : ids) {
    EXPECT_TRUE(!by_server || w.server.prioritize(id, all[id / 4]));
    EXPECT_TRUE(w.server.respond(id, 200, {}, false));
    EXPECT_EQ(w.server.write(id, body.as_span(), true).value_or(0), body.size());
  }
  std::string order;
  while (w.net.now < 5000 && order.size() < 3) {
    // One datagram at a time.
    const std::size_t n = w.server.quic().poll(w.net.room.as_span(), w.net.time());
    if (n == 0) {
      w.step();
    } else {
      EXPECT_TRUE(w.client.quic().handle(w.net.room.as_span().first(n), w.net.time()));
    }
    for (;;) {
      const auto e = w.client.next(w.net.time());
      EXPECT_TRUE(e);
      if (!e || e->kind == event_kind::none) {
        break;
      }
      if (e->end) {
        order.push_back(static_cast<char>('a' + e->stream / 4));
      }
    }
  }
  return order;
}

QUIC_TEST(Http3, WhatIsUrgentComesFirst) {
  EXPECT_EQ(order_of<Block>({}, {}, {}, false), "abc");
  EXPECT_EQ(order_of<Block>({5, false}, {3, false}, {0, false}, false), "cba");
  EXPECT_EQ(order_of<Block>({3, false}, {1, true}, {2, true}, true), "bca");
  EXPECT_EQ(order_of<Block>({3, false}, {7, false}, {3, false}, true), "acb");
  EXPECT_EQ(order_of<Block>({3, false}, {2, false}, {1, false}, true, true), "cba");
}

QUIC_TEST(Http3, PrioritiesThatComeEarly) {
  against<Block> w(true);
  const auto control = w.send(one_way, these(0, 4, 0), false);
  // PRIORITY_UPDATE of the first request, twice, and of the second: "u=1", then "u=6", and nonsense.
  w.send_on(control, these(0x80, 0x0F, 0x07, 0x00, 4, 0, 'u', '=', '1', 0x80, 0x0F, 0x07, 0x00, 4, 0, 'u', '=', '6'),
            false);
  w.send_on(control, these(0x80, 0x0F, 0x07, 0x00, 3, 4, 'u', '='), false);
  EXPECT_EQ(w.event().kind, event_kind::none);
  const auto id = w.send(both, these(1, 5, 0, 0, 0xD1, 0xD7, 0xC1), true);
  for (int i = 0; i < 20; ++i) {
    const auto e = w.session.next(w.net.time());
    ASSERT_TRUE(e);
    if (e->kind == event_kind::request) {
      EXPECT_EQ(e->stream, id);
      EXPECT_EQ(e->priority.urgency, 6);
      break;
    }
    w.step();
  }
  EXPECT_EQ(w.session.open(), 1U);
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 0, 0x80, 0x0F, 0x07, 0x00, 1, 2)), 0x108U); // no request
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 0, 0x80, 0x0F, 0x07, 0x00, 0)), 0x106U);
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 0, 0x80, 0x0F, 0x07, 0x01, 1, 0)), 0x108U); // a push
  EXPECT_EQ(code_for<Block>(false, one_way, these(0, 4, 0, 0x80, 0x0F, 0x07, 0x00, 1, 0)), 0x105U);
}

QUIC_TEST(Http3, HeadersThatWaitForTheTable) {
  against<Block, 1024> w(true);
  // Two requests that need two entries, and one that needs none; the first is given up while it waits.
  const auto a = w.send(both, these(1, 6, 0x03, 0x00, 0xD1, 0xD7, 0xC1, 0x80), true);
  const auto b = w.send(both, these(1, 7, 0x03, 0x00, 0xD1, 0xD7, 0xC1, 0x80, 0x81), true);
  const auto c = w.send(both, these(1, 5, 0x00, 0x00, 0xD1, 0xD7, 0xC1), true);
  seen e = w.event();
  EXPECT_TRUE(e.kind == event_kind::request && e.stream == c);
  EXPECT_EQ(w.event().kind, event_kind::none);
  w.raw.stop(a, 0x10C);
  w.session.reset(a); // the program does not know it, but may
  const auto lines = w.send(one_way, these(2, 0x3F, 0xE1, 0x07, 0x41, 'a', 1), false); // half of a line
  EXPECT_EQ(w.event().kind, event_kind::none);
  w.send_on(lines, these('1', 0x41, 'b', 1, '2'), false);
  e = w.event();
  EXPECT_TRUE(e.kind == event_kind::request && e.stream == b);
  EXPECT_EQ(e.text, "GET/|b=2|a=1");
  // What this side has said on the stream of its decoder: that a was given up, and b was read.
  std::string said;
  for (int i = 0; i < 5; ++i) {
    w.step();
    EXPECT_TRUE(w.session.next(w.net.time()));
  }
  for (quic::stream_id id = 3; id < 12; id += 4) {
    const auto part = w.raw.read(id).data;
    if (!part.empty() && part[0] == std::byte{3}) {
      for (const std::byte x : part) {
        said.push_back(static_cast<char>(std::to_integer<unsigned char>(x)));
      }
    }
  }
  ASSERT_GE(said.size(), 3U);
  EXPECT_NE(said.find(static_cast<char>(0x40 | a)), std::string::npos);
  EXPECT_NE(said.find(static_cast<char>(0x80 | b)), std::string::npos);
  EXPECT_EQ((code_for<Block, 1024>(true, one_way, these(2, 0x3F, 0xE2, 0x07))), 0x201U); // more than the table has
  EXPECT_EQ((code_for<Block, 1024>(true, one_way, these(3, 0x01))), 0x202U);             // nothing was sent yet
  EXPECT_EQ((code_for<Block, 1024>(true, both, these(1, 3, 0xFF, 0, 0x80))), 0x200U);    // more than there can be
}

[[maybe_unused]] http3::request_head pushed(string_view target RELOCO_LIFETIMEBOUND) {
  http3::request_head head;
  head.target = target;
  head.authority = "example.org";
  return head;
}

template <typename Block, std::size_t Table> void one_push() {
  world<Block, Table, 2> w;
  (void)wait(w, true, 10);
  const auto a = w.client.request({}, true);
  ASSERT_TRUE(a);
  ASSERT_EQ(wait(w, false).kind, event_kind::request);
  EXPECT_EQ(w.server.push(*a, pushed("/b")).error(), error::unsupported_operation); // the client has not allowed it
  w.client.allow_pushes(2);
  (void)wait(w, true, 5);
  (void)wait(w, false, 5);
  http3::request_head bad = pushed("/b");
  bad.method = "POST";
  EXPECT_EQ(w.server.push(*a, bad).error(), error::invalid_argument);
  EXPECT_EQ(w.server.push(*a + 4, pushed("/b")).error(), error::not_found);
  EXPECT_EQ(w.client.push(*a, pushed("/b")).error(), error::invalid_state);

  const auto b = w.server.push(*a, pushed("/b"));
  const auto c = w.server.push(*a, pushed("/c"));
  ASSERT_TRUE(b && c);
  EXPECT_EQ(w.server.push(*a, pushed("/d")).error(), error::busy);
  const reloco::array<http::header, 1> headers{{{"server", "test"}}};
  ASSERT_TRUE(w.server.respond(*c, 200, headers.as_span(), false));
  EXPECT_EQ(w.server.write(*c, string_view("answer").as_bytes(), true).value_or(0), 6U);
  ASSERT_TRUE(w.server.respond(*b, 404, {}, true));
  ASSERT_TRUE(w.server.respond(*a, 200, headers.as_span(), true));
  EXPECT_EQ(w.server.open(), 0U);

  std::string all; // the promises, and what came of them
  std::map<std::uint64_t, std::string> of;
  for (int i = 0; i < 6; ++i) {
    const seen e = wait(w, true, 50);
    if (e.kind == event_kind::promise) {
      EXPECT_EQ(e.stream, *a);
      add(all, "p");
    } else if (e.stream == *a) {
      EXPECT_TRUE(e.kind == event_kind::response && !e.push);
      add(all, "a");
      continue;
    }
    ASSERT_TRUE(e.push);
    std::string &text = of[*e.push];
    text += e.text;
    if (e.status != 0) {
      text += std::to_string(e.status);
    }
    if (e.end) {
      add(text, ".");
    }
  }
  EXPECT_EQ(all, "ppa");
  EXPECT_EQ(of[0], "GET/b404.");
  EXPECT_EQ(of[1], "GET/c|server=test200answer.");
  EXPECT_EQ(wait(w, true, 5).kind, event_kind::none);
  EXPECT_EQ(w.client.open(), 0U);
  (void)wait(w, false, 5);
  EXPECT_EQ(w.server.push(*a, pushed("/d")).error(), error::not_found); // that answer has ended
}
QUIC_TEST(Http3, Pushes) { one_push<Block, 0>(); }
QUIC_TEST(Http3, PushesWithATable) { one_push<Block, 512>(); }

template <typename Block> void many_pushes(std::uint64_t slowest) {
  world<Block, 512, 2> w;
  w.net.how.lost = 10;
  w.net.how.doubled = 10;
  w.net.how.slowest = slowest;
  w.client.allow_pushes(2);
  while (!w.client.request({}, true)) {
    (void)wait(w, true, 1);
    w.step();
  }
  constexpr int most = 60;
  int promised = 0;
  int answered = 0;
  int ended = 0;
  int given_up = 0;
  int known = 0; // one that is taken back before its promise comes is never heard of
  const std::string body(3000, 'x');
  std::map<std::uint64_t, std::size_t> got;
  reloco::optional<http3::stream_id> request;
  std::map<http3::stream_id, std::size_t> sent;
  for (int turn = 0; promised < most || ended + given_up < known || w.client.open() != 1 || w.server.open() != 1;
       ++turn) {
    ASSERT_LT(turn, 20000) << promised << ' ' << answered << ' ' << ended << ' ' << given_up;
    for (;;) {
      const auto e = w.server.next(w.net.time());
      ASSERT_TRUE(e);
      if (e->kind == event_kind::none) {
        break;
      }
      if (e->kind == event_kind::request) {
        request = e->stream;
        ASSERT_TRUE(w.server.respond(*request, 200, {}, false));
      } else if (e->kind == event_kind::reset) {
        ASSERT_TRUE(e->push);
        RELOCO_UNSAFE("erases by the key") { sent.erase(e->stream); }
      } else {
        ASSERT_EQ(e->kind, event_kind::writable);
      }
    }
    while (request && promised < most) {
      const auto id = w.server.push(*request, pushed("/x"));
      if (!id) {
        ASSERT_TRUE(id.error() == error::busy || (promised == 0 && id.error() == error::unsupported_operation));
        break;
      }
      ++promised;
      if (promised % 7 == 0) {
        w.server.reset(*id);
      } else {
        ASSERT_TRUE(w.server.respond(*id, 200, {}, false));
        sent[*id] = 0;
      }
    }
    for (auto &[id, n] : sent) {
      if (n < body.size()) {
        const auto k = w.server.write(id, string_view(body).substr(n, body.size() - n).as_bytes(), true);
        n += k.value_or(0);
      }
    }
    for (;;) {
      const auto e = w.client.next(w.net.time());
      ASSERT_TRUE(e);
      if (e->kind == event_kind::none) {
        break;
      }
      const seen s = keep(*e);
      known += s.kind == event_kind::promise ? 1 : 0;
      if (s.kind == event_kind::promise && *s.push % 5 == 0) {
        const auto refused = w.client.refuse_push(*s.push);
        EXPECT_TRUE(refused);
        EXPECT_EQ(w.client.refuse_push(*s.push).error(), error::not_found);
        ++given_up;
      } else if (s.kind == event_kind::response && s.push) {
        ++answered;
      } else if (s.kind == event_kind::data) {
        ASSERT_TRUE(s.push);
        got[*s.push] += s.text.size();
        if (s.end) {
          EXPECT_EQ(got[*s.push], body.size());
          ++ended;
        }
      } else if (s.kind == event_kind::reset) {
        EXPECT_TRUE(s.push);
        ++given_up;
      }
    }
    w.step();
  }
  EXPECT_GT(ended, 30);
  EXPECT_EQ(ended + given_up, known);
  EXPECT_LE(known, most);
}
QUIC_TEST(Http3, ManyPushesOnABadNetwork) {
  for (std::uint64_t slowest = 5; slowest <= 40 && !testing::Test::HasFatalFailure(); ++slowest) {
    many_pushes<Block>(slowest); // each has the parts come in other orders
  }
}

QUIC_TEST(Http3, ThePushComesBeforeItsPromise) {
  against<Block> w(false, http3::for_client(2));
  w.session.allow_pushes(2);
  ASSERT_TRUE(w.session.request({}, true));
  (void)w.event();
  (void)w.send(one_way, these(1, 0, 1, 3, 0, 0, 0xD9, 0, 2, 'h', 'i'), true); // push 0: 200, "hi"
  EXPECT_EQ(w.event().kind, event_kind::none);
  EXPECT_EQ(w.event().kind, event_kind::none); // it is seen a second time
  w.send_on(0, these(5, 9, 0, 0, 0, 0xD1, 0xD7, 0xC1, 0x50, 1, 'w'), false);
  const seen promise = w.event();
  EXPECT_EQ(promise.kind, event_kind::promise);
  const seen head = w.event();
  EXPECT_EQ(head.kind, event_kind::response);
  EXPECT_EQ(head.status, 200U);
  EXPECT_EQ(head.push, reloco::optional<std::uint64_t>(0));
}

QUIC_TEST(Http3, BadPushes) {
  // A client that allows two, and a server that writes what it likes.
  const auto code = [](auto on_request, auto one_way_stream) -> std::uint64_t {
    against<Block> w(false, http3::for_client(2));
    w.session.allow_pushes(2);
    EXPECT_TRUE(w.session.request({}, true));
    (void)w.event();
    w.send_on(0, on_request, false);
    (void)w.event();
    (void)w.send(one_way, one_way_stream, false);
    (void)w.event();
    return w.code();
  };
  // GET https / www, as the promise of number 1.
  EXPECT_EQ(code(these(5, 10, 1, 0, 0, 0xD1, 0xD7, 0xC1, 0x50, 1, 'w', 0x00), these(1, 1)), 0x200U); // cut off
  EXPECT_EQ(code(these(5, 9, 1, 0, 0, 0xD1, 0xD7, 0xC1, 0x50, 1, 'w'), these(1, 1)), 0U);
  EXPECT_EQ(code(these(5, 9, 1, 0, 0, 0xD1, 0xD7, 0xC1, 0x50, 1, 'w'), these(1, 1, 5, 1, 0)), 0x105U); // on a push
  EXPECT_EQ(code(these(5, 9, 2, 0, 0, 0xD1, 0xD7, 0xC1, 0x50, 1, 'w'), these(1, 1)), 0x108U);
  EXPECT_EQ(code(these(5, 6, 0, 0, 0, 0xD1, 0xD7, 0xC1), these(1, 0)), 0x10EU);               // no authority
  EXPECT_EQ(code(these(5, 9, 0, 0, 0, 0xD4, 0xD7, 0xC1, 0x50, 1, 'w'), these(1, 0)), 0x10EU); // POST
  EXPECT_EQ(code(these(5, 0), these(1, 0)), 0x106U);
  EXPECT_EQ(code(these(0x21, 0), these(1, 2)), 0x108U);
  EXPECT_EQ(code(these(0x21, 0), these(0, 4, 0, 3, 1, 1)), 0U);
  EXPECT_EQ(code(these(0x21, 0), these(0, 4, 0, 3, 1, 2)), 0x108U);
  EXPECT_EQ(code_for<Block>(true, one_way, these(0, 4, 0, 3, 1, 0)), 0x108U); // a client refuses what was not promised
}

QUIC_TEST(Http3, TakingBackAllTheTime) {
  against<Block> w(true);
  for (int i = 0; i < 1000; ++i) {
    const auto id = w.raw.open(both);
    if (id) {
      w.raw.reset(*id, 0x10C);
    }
    w.step();
    while (w.raw.next().kind != quic::event_kind::none) {
    }
    const auto e = w.session.next(w.net.time());
    if (!e) {
      EXPECT_EQ(e.error(), error::security_violation);
      EXPECT_GT(i, 100);
      return;
    }
  }
  FAIL();
}

} // namespace
} // namespace quic_tests
