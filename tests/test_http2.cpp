// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// http2.hpp: a client and a server of it talk to each other, in pieces of any size; and what others may do wrong.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/byte_cursor.hpp>
#include <reloco/error.hpp>
#include <reloco/hpack.hpp>
#include <reloco/http.hpp>
#include <reloco/http2.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace http = reloco::http;
namespace http2 = reloco::http2;
using http2::event_kind;
using http2::reason;
using http2::stream_id;
using reloco::error;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

void append(bytes &to, span<const std::byte> what) {
  for (const std::byte b : what) {
    to.push_back(b);
  }
}
std::string text_of(string_view s) {
  std::string t;
  for (const char c : s) {
    t.push_back(c);
  }
  return t;
}
std::string text_of(const bytes &b) { return text_of(string_view::from_bytes(span<const std::byte>(b))); }
bytes many(std::size_t size) {
  bytes b;
  for (std::size_t i = 0; i < size; ++i) {
    b.push_back(static_cast<std::byte>(i * 7U & 0xFFU));
  }
  return b;
}

/** @brief An event that stays. */
struct happened {
  event_kind kind{};
  stream_id stream{0};
  bool end{false};
  unsigned status{0};
  reason why{};
  std::string line{}; // "GET /path host", or the headers
  bytes data{};
};

/** @brief One side with its memory. */
class RELOCO_OWNER peer {
public:
  explicit peer(http2::side which, const http2::settings &s = {}) : session(which, memory_.rooms(), s) {}
  peer(const peer &) = delete;
  peer &operator=(const peer &) = delete;
  ~peer() = default;

  /** @brief What happens next; nothing if more has to come or be sent. */
  reloco::optional<happened> next() {
    const auto e = session.next();
    if (!e) {
      failed = e.error();
      return reloco::nullopt;
    }
    if (e->kind == event_kind::none) {
      return reloco::nullopt;
    }
    happened h;
    h.kind = e->kind;
    h.stream = e->stream;
    h.end = e->end;
    h.status = e->status;
    h.why = e->why;
    if (e->kind == event_kind::request) {
      h.line = text_of(e->method) + " " + text_of(e->target) + " " + text_of(e->authority) + " ";
    }
    for (const http::header &one : e->headers.all()) {
      h.line += text_of(one.name) + "=" + text_of(one.value) + ";";
    }
    append(h.data, e->data);
    return h;
  }
  [[nodiscard]] happened last() const { return events.empty() ? happened() : events.at(events.size() - 1); }
  void receive(span<const std::byte> b) {
    span<const std::byte> rest = b;
    while (!rest.empty() && !failed.has_value()) {
      const span<std::byte> room = session.receive_room();
      const std::size_t n = std::min(room.size(), rest.size());
      ASSERT_GT(n, 0U);
      room.first(n).copy_from(rest.first(n));
      session.received(n);
      rest = rest.subspan(n);
      if (!rest.empty()) {
        run();
      }
    }
  }
  /** @brief Collects all that happens. */
  void run() {
    for (auto h = next(); h.has_value(); h = next()) {
      events.push_back(*h);
      if (h->kind == event_kind::data) {
        append(bodies[h->stream], h->data);
      }
    }
  }
  bytes take_output() {
    bytes b;
    append(b, session.output());
    const std::size_t n = b.size();
    session.sent(n);
    return b;
  }

private:
  http2::storage<8, 4096> memory_{};

public:
  http2::session session;
  reloco::optional<error> failed{};
  std::vector<happened> events{};
  std::map<stream_id, bytes> bodies{};
};

/** @brief Both sides, and what is on the way between them, which comes in pieces. */
class RELOCO_OWNER talk {
public:
  explicit talk(std::size_t piece, const http2::settings &s = {})
      : client(http2::side::client, s), server(http2::side::server, s), piece_(piece) {
    EXPECT_TRUE(client.session.start());
    EXPECT_TRUE(server.session.start());
    carry();
  }
  void carry() {
    for (bool more = true; more;) {
      const bool there = move(client, server, piece_);
      const bool back = move(server, client, piece_);
      more = there || back;
    }
  }

  peer client;
  peer server;

private:
  static bool move(peer &from, peer &to, std::size_t piece) {
    bytes b;
    const std::size_t n = std::min(from.session.output().size(), piece);
    append(b, from.session.output().first(n));
    from.session.sent(n);
    to.receive(b);
    to.run();
    return n != 0;
  }
  std::size_t piece_;
};

class Http2 : public ::testing::TestWithParam<std::size_t> {};
INSTANTIATE_TEST_SUITE_P(BytesAtOnce, Http2, ::testing::Values(1, 13, 100000));

TEST_P(Http2, RequestAndResponse) {
  talk t(GetParam());
  http2::request_head head;
  head.method = "POST";
  head.target = "/users?id=1";
  head.authority = "example.org";
  const reloco::array<http::header, 2> headers{{{"accept", "text/html"}, {"x-a", ""}}};
  head.headers = headers.as_span();
  const auto id = t.client.session.request(head, false);
  ASSERT_TRUE(id);
  EXPECT_EQ(t.client.session.write(*id, string_view("the body").as_bytes(), true), std::size_t{8});
  EXPECT_FALSE(t.client.session.write(*id, string_view("more").as_bytes(), true));
  t.carry();
  ASSERT_GE(t.server.events.size(), 2U);
  EXPECT_EQ(t.server.events.at(0).line, "POST /users?id=1 example.org accept=text/html;x-a=;");
  EXPECT_FALSE(t.server.events.at(0).end);
  EXPECT_TRUE(t.server.last().end);
  EXPECT_EQ(text_of(t.server.bodies[*id]), "the body");

  EXPECT_TRUE(t.server.session.respond(*id, 103, {{{"link", "</a.css>"}}}, false));
  EXPECT_TRUE(t.server.session.respond(*id, 200, {{{"content-type", "text/plain"}}}, false));
  EXPECT_EQ(t.server.session.respond(*id, 200, {}, true).error(), error::invalid_state);
  EXPECT_EQ(t.server.session.write(*id, string_view("hello").as_bytes(), false), std::size_t{5});
  EXPECT_TRUE(t.server.session.finish(*id, {{{"x-sum", "7"}}}));
  EXPECT_EQ(t.server.session.write(*id, string_view("hello").as_bytes(), false).error(), error::not_found);
  t.carry();
  const std::vector<happened> got = t.client.events;
  ASSERT_GE(got.size(), 4U);
  EXPECT_EQ(got.at(0).status, 103U);
  EXPECT_EQ(got.at(1).status, 200U);
  EXPECT_EQ(got.at(1).line, "content-type=text/plain;");
  EXPECT_EQ(t.client.last().kind, event_kind::trailers);
  EXPECT_EQ(t.client.last().line, "x-sum=7;");
  EXPECT_TRUE(t.client.last().end);
  EXPECT_EQ(text_of(t.client.bodies[*id]), "hello");
  EXPECT_EQ(t.client.session.open(), 0U);
  EXPECT_EQ(t.server.session.open(), 0U);
}
/** @brief Sends the same body on some streams. */
class RELOCO_OWNER sender {
public:
  explicit sender(std::size_t size) : body_(many(size)) {}
  void begin(talk &t, stream_id id) { ASSERT_TRUE(t.server.session.respond(id, 200, {}, false)); }
  void write(talk &t, stream_id id) {
    std::size_t &at = sent_[id];
    const auto n = t.server.session.write(id, span<const std::byte>(body_).subspan(at), true);
    ASSERT_TRUE(n);
    at += *n;
  }
  /** @brief Goes on as long as something moves. */
  void run(talk &t) {
    t.server.events.clear();
    for (bool more = true; more && !::testing::Test::HasFailure();) {
      t.carry();
      std::vector<stream_id> ready;
      for (const happened &h : t.server.events) {
        EXPECT_EQ(h.kind, event_kind::writable);
        ready.push_back(h.stream);
      }
      t.server.events.clear();
      for (const stream_id id : ready) {
        write(t, id);
      }
      more = !ready.empty();
    }
    t.carry();
  }
  [[nodiscard]] std::size_t sent(stream_id id) { return sent_[id]; }
  [[nodiscard]] const bytes &body() const RELOCO_LIFETIMEBOUND { return body_; }

private:
  bytes body_;
  std::map<stream_id, std::size_t> sent_{};
};
TEST_P(Http2, MuchOnManyStreams) {
  http2::settings small;
  small.window = 2000;
  small.connection_window = 65535;
  talk t(GetParam() == 1 ? 7 : GetParam(), small);
  sender s(100000);
  std::vector<stream_id> ids;
  for (int i = 0; i < 8; ++i) {
    const auto id = t.client.session.request({}, true);
    ASSERT_TRUE(id);
    ids.push_back(*id);
  }
  EXPECT_EQ(t.client.session.request({}, true).error(), error::busy);
  t.carry();
  for (const stream_id id : ids) {
    s.begin(t, id);
  }
  for (const stream_id id : ids) {
    s.write(t, id);
  }
  s.run(t);
  for (const stream_id id : ids) {
    EXPECT_EQ(t.client.bodies[id], s.body());
  }
  EXPECT_EQ(t.server.session.open(), 0U);
  EXPECT_FALSE(t.client.failed.has_value());
  EXPECT_FALSE(t.server.failed.has_value());
}
TEST(Http2Streams, PauseStopsOnlyOne) {
  http2::settings small;
  small.window = 65535;
  talk t(100000, small);
  const auto a = t.client.session.request({}, true);
  const auto b = t.client.session.request({}, true);
  ASSERT_TRUE(a && b);
  t.client.session.pause(*a);
  t.carry();
  sender s(300000);
  s.begin(t, *a);
  s.begin(t, *b);
  s.write(t, *a);
  s.write(t, *b);
  s.run(t);
  EXPECT_EQ(s.sent(*a), 65535U);
  EXPECT_EQ(s.sent(*b), 300000U);
  t.client.session.resume(*a);
  s.run(t);
  EXPECT_EQ(t.client.bodies[*a], s.body());
}
TEST(Http2Streams, SaysWhenHeadersFit) {
  talk t(100000);
  const std::string value(1900, 'X'); // two of these fit
  const reloco::array<http::header, 1> large{{{"cookie", string_view(value)}}};
  std::vector<stream_id> ids;
  for (int i = 0; i < 3; ++i) {
    const auto id = t.client.session.request({}, true);
    ASSERT_TRUE(id);
    ids.push_back(*id);
  }
  t.carry();
  t.server.events.clear();
  EXPECT_TRUE(t.server.session.respond(ids.at(0), 200, large.as_span(), true));
  EXPECT_TRUE(t.server.session.respond(ids.at(1), 200, large.as_span(), true));
  EXPECT_EQ(t.server.session.respond(ids.at(2), 200, large.as_span(), true).error(), error::busy);
  t.server.run();
  EXPECT_TRUE(t.server.events.empty());
  t.carry();
  ASSERT_EQ(t.server.events.size(), 1U);
  EXPECT_EQ(t.server.last().kind, event_kind::writable);
  EXPECT_EQ(t.server.last().stream, ids.at(2));
  EXPECT_TRUE(t.server.session.respond(ids.at(2), 200, large.as_span(), true));

  http2::request_head head;
  head.headers = large.as_span();
  EXPECT_TRUE(t.client.session.request(head, true));
  EXPECT_TRUE(t.client.session.request(head, true));
  EXPECT_EQ(t.client.session.request(head, true).error(), error::busy);
  t.client.events.clear();
  t.carry();
  bool told = false;
  for (const happened &h : t.client.events) {
    told = told || (h.kind == event_kind::writable && h.stream == 0);
  }
  EXPECT_TRUE(told);
  EXPECT_TRUE(t.client.session.request(head, true));
}
TEST(Http2Streams, AWindowAloneIsEnoughToGoOn) {
  http2::settings small;
  small.window = 2000;
  talk t(100000, small);
  const auto id = t.client.session.request({}, true);
  ASSERT_TRUE(id);
  t.carry();
  t.server.events.clear();
  ASSERT_TRUE(t.server.session.respond(*id, 200, {}, false));
  const bytes body = many(200000); // more than the first windows
  std::size_t at = 0;
  for (std::size_t n = 1; n != 0; at += n) {
    const bytes there = t.server.take_output();
    t.client.receive(there);
    n = t.server.session.write(*id, span<const std::byte>(body).subspan(at), true).value_or(0);
  }
  EXPECT_LT(at, body.size());
  t.client.run();
  const bytes back = t.client.take_output(); // nothing but windows
  t.server.receive(back);
  EXPECT_EQ(t.server.next()->kind, event_kind::writable);
}
TEST(Http2Streams, WritableMeansThatSomethingFits) {
  talk t(100000);
  const auto id = t.client.session.request({}, true);
  ASSERT_TRUE(id);
  t.carry();
  ASSERT_TRUE(t.server.session.respond(*id, 200, {}, false));
  const bytes piece = many(100);
  for (int i = 0; i < 1000; ++i) {
    const auto n = t.server.session.write(*id, piece, false);
    ASSERT_TRUE(n);
    if (*n < piece.size()) {
      const auto again = t.server.session.take_writable();
      if (!again.has_value()) {
        return;
      }
      EXPECT_NE(t.server.session.write(*id, piece, false), std::size_t{0});
    }
  }
  FAIL() << "it is never full";
}
TEST(Http2Streams, GivenUp) {
  talk t(100000);
  const auto a = t.client.session.request({}, true);
  const auto b = t.client.session.request({}, true);
  ASSERT_TRUE(a && b);
  t.carry();
  t.server.events.clear();
  t.client.session.reset(*a);
  t.carry();
  ASSERT_EQ(t.server.events.size(), 1U);
  EXPECT_EQ(t.server.events.at(0).kind, event_kind::reset);
  EXPECT_EQ(t.server.events.at(0).why, reason::cancel);
  EXPECT_EQ(t.server.session.respond(*a, 200, {}, true).error(), error::not_found);
  t.server.session.reset(*b, reason::refused);
  t.carry();
  ASSERT_EQ(t.client.events.size(), 1U);
  EXPECT_EQ(t.client.events.at(0).why, reason::refused);
}
TEST(Http2Streams, GoingAway) {
  talk t(100000);
  const auto a = t.client.session.request({}, true);
  ASSERT_TRUE(a);
  t.carry();
  t.server.session.go_away();
  const auto late = t.client.session.request({}, true); // it does not know that yet
  ASSERT_TRUE(late);
  t.carry();
  ASSERT_EQ(t.client.events.size(), 2U);
  EXPECT_EQ(t.client.events.at(0).kind, event_kind::going_away);
  EXPECT_EQ(t.client.events.at(1).stream, *late);
  EXPECT_EQ(t.client.events.at(1).why, reason::refused);
  EXPECT_EQ(t.client.session.request({}, true).error(), error::invalid_state);
  ASSERT_TRUE(t.server.session.respond(*a, 204, {}, true)); // what was begun goes on
  t.carry();
  EXPECT_EQ(t.client.last().status, 204U);
  EXPECT_EQ(t.server.session.open(), 0U);
}
TEST(Http2Streams, WhatMayNotBeSent) {
  talk t(100000);
  const auto refused = [](talk &to, const http::header &h) {
    const reloco::array<http::header, 1> one{{h}};
    http2::request_head head;
    head.headers = one.as_span();
    return to.client.session.request(head, true).error();
  };
  EXPECT_EQ(refused(t, {"Accept", "a"}), error::invalid_argument);
  EXPECT_EQ(refused(t, {"connection", "close"}), error::invalid_argument);
  EXPECT_EQ(refused(t, {"a", "b\r\nc: d"}), error::invalid_argument);
  EXPECT_EQ(refused(t, {":path", "/"}), error::invalid_argument);
  const std::string longest(5000, 'a');
  EXPECT_EQ(refused(t, {"a", string_view(longest)}), error::message_too_large);
}

/** @brief A server that hears a handmade client. */
class RELOCO_OWNER handmade {
public:
  handmade() : server(http2::side::server) {
    EXPECT_TRUE(server.session.start());
    server.receive(string_view("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n").as_bytes());
    frame(4, 0, 0, {});
    (void)server.take_output();
  }
  /** @brief Sends a frame; what it says to that is in `answer`. */
  void frame(std::uint8_t type, std::uint8_t flags, stream_id id, const bytes &payload) {
    bytes b;
    const std::size_t n = payload.size();
    for (const std::size_t v : {n >> 16U, n >> 8U, n, std::size_t{type}, std::size_t{flags}, std::size_t{id} >> 24U,
                                std::size_t{id} >> 16U, std::size_t{id} >> 8U, std::size_t{id}}) {
      b.push_back(static_cast<std::byte>(v & 0xFFU));
    }
    append(b, payload);
    server.receive(b);
    server.run();
    answer = server.take_output();
  }
  void headers(stream_id id, const std::vector<http::header> &list, std::uint8_t flags = 5) {
    bytes table; // it remembers nothing, so each block stands for itself
    hpack_out out(table);
    bytes room(5000);
    reloco::byte_writer w(room);
    for (const http::header &h : list) {
      EXPECT_TRUE(out.add(w, h));
    }
    const std::size_t size = w.position();
    room.resize(size);
    frame(1, flags, id, room);
  }
  void get(stream_id id, std::uint8_t flags = 5) {
    headers(id, {{":method", "GET"}, {":scheme", "https"}, {":path", "/"}}, flags);
  }
  /** @brief Whether the last thing it said is this kind of frame with this number at @p at. */
  [[nodiscard]] bool said(std::uint8_t type, std::size_t at, reason why) const {
    return answer.size() == 9 + at + 4 && answer.at(3) == static_cast<std::byte>(type) &&
           answer.at(answer.size() - 1) == static_cast<std::byte>(why);
  }
  [[nodiscard]] bool reset_it(reason why) const { return said(3, 0, why); }
  [[nodiscard]] bool ended_all(reason why) const { return said(7, 4, why) && server.failed.has_value(); }

  using hpack_out = reloco::hpack::encoder;
  peer server;
  bytes answer{};
};

TEST(Http2Wrong, Requests) {
  handmade h;
  const http::header get{":method", "GET"};
  const http::header https{":scheme", "https"};
  const http::header root{":path", "/"};
  h.headers(1, {get, https});
  EXPECT_TRUE(h.reset_it(reason::protocol));
  h.headers(3, {get, https, root, root});
  EXPECT_TRUE(h.reset_it(reason::protocol));
  h.headers(5, {get, https, root, {"a", "b"}, {":authority", "x"}});
  EXPECT_TRUE(h.reset_it(reason::protocol));
  h.headers(7, {get, https, root, {"Upper", "b"}});
  EXPECT_TRUE(h.reset_it(reason::protocol));
  h.headers(9, {get, https, root, {"transfer-encoding", "chunked"}});
  EXPECT_TRUE(h.reset_it(reason::protocol));
  h.headers(11, {get, https, root, {"a", "b\nc: d"}});
  EXPECT_TRUE(h.reset_it(reason::protocol));
  h.headers(13, {get, https, root, {"content-length", "5"}}); // and no body
  EXPECT_TRUE(h.reset_it(reason::protocol));
  EXPECT_TRUE(h.server.events.empty()); // nobody has to know
  h.headers(15, {get, https, root, {"content-length", "5"}}, 4);
  h.frame(0, 1, 15, bytes(6));
  EXPECT_TRUE(h.reset_it(reason::protocol));
  EXPECT_EQ(h.server.last().kind, event_kind::reset);
  h.get(17);
  EXPECT_EQ(h.server.last().line, "GET /  ");
  EXPECT_FALSE(h.server.failed.has_value());
}
TEST(Http2Wrong, Frames) {
  const auto ends = [](std::uint8_t type, std::uint8_t flags, stream_id id, const bytes &payload, reason why) {
    handmade h;
    h.frame(type, flags, id, payload);
    return h.ended_all(why);
  };
  EXPECT_TRUE(ends(0, 0, 1, bytes(1), reason::protocol));    // data without a request
  EXPECT_TRUE(ends(0, 0, 0, bytes(1), reason::protocol));    // of nothing
  EXPECT_TRUE(ends(1, 5, 2, bytes(1), reason::compression)); // no such header
  EXPECT_TRUE(ends(3, 0, 1, bytes(4), reason::protocol));    // resets what never was
  EXPECT_TRUE(ends(4, 0, 0, bytes(5), reason::frame_size));
  EXPECT_TRUE(ends(4, 0, 1, bytes(6), reason::protocol));
  EXPECT_TRUE(ends(5, 4, 1, bytes(6), reason::protocol)); // a client pushes nothing
  EXPECT_TRUE(ends(6, 0, 0, bytes(7), reason::frame_size));
  EXPECT_TRUE(ends(8, 0, 0, bytes(4), reason::protocol)); // a window of 0 more
  EXPECT_TRUE(ends(9, 4, 1, bytes(1), reason::protocol)); // more of no headers
  handmade large;
  large.frame(8, 0, 0, {std::byte{0x7F}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}});
  EXPECT_TRUE(large.ended_all(reason::flow_control));
  handmade between;
  between.get(1, 1);
  between.frame(6, 0, 0, bytes(8)); // in the middle of the headers
  EXPECT_TRUE(between.ended_all(reason::protocol));
  handmade old;
  old.frame(99, 0, 0, bytes(3)); // kinds that nobody knows are skipped
  old.frame(6, 0, 0, bytes(8));
  EXPECT_EQ(old.answer.size(), 17U);
}
TEST(Http2Wrong, NoHttp2) {
  peer p(http2::side::server);
  ASSERT_TRUE(p.session.start());
  p.receive(string_view("GET / HTTP/1.1\r\n").as_bytes());
  p.run();
  EXPECT_EQ(p.failed, error::bad_message);
}
TEST(Http2Wrong, TooMuch) {
  handmade many_resets;
  for (stream_id id = 1; id < 1001 && !many_resets.server.failed.has_value(); id += 2) {
    many_resets.get(id);
    many_resets.frame(3, 0, id, bytes(4));
  }
  EXPECT_TRUE(many_resets.ended_all(reason::calm));
  EXPECT_EQ(many_resets.server.failed, error::security_violation);

  handmade endless;
  endless.frame(1, 0, 1, bytes(1000));
  for (int i = 0; i < 1000 && !endless.server.failed.has_value(); ++i) {
    endless.frame(9, 0, 1, bytes(1000));
  }
  EXPECT_TRUE(endless.ended_all(reason::calm));
  EXPECT_EQ(endless.server.failed, error::message_too_large);

  handmade empty;
  empty.frame(1, 0, 1, {});
  for (int i = 0; i < 1000 && !empty.server.failed.has_value(); ++i) {
    empty.frame(9, 0, 1, {});
  }
  EXPECT_TRUE(empty.ended_all(reason::calm));

  handmade streams;
  for (stream_id id = 1; id < 17; id += 2) {
    streams.get(id);
  }
  EXPECT_EQ(streams.server.session.open(), 8U);
  streams.get(17);
  EXPECT_TRUE(streams.reset_it(reason::refused));
}
TEST(Http2Wrong, PaddingAndPriority) {
  handmade h;
  const bytes block = {std::byte{0x82}, std::byte{0x87}, std::byte{0x84}};
  bytes padded = {std::byte{2}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}};
  append(padded, block);
  padded.resize(padded.size() + 2);
  h.frame(1, 4 | 8 | 0x20, 1, padded);
  EXPECT_EQ(h.server.last().line, "GET /  ");
  h.frame(0, 8 | 1, 1, {std::byte{3}, std::byte{'h'}, std::byte{'i'}, std::byte{0}, std::byte{0}, std::byte{0}});
  EXPECT_EQ(text_of(h.server.bodies[1]), "hi");
  EXPECT_TRUE(h.server.last().end);
}

} // namespace
