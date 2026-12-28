// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// sse.hpp and io/sse.hpp. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/cell.hpp>
#include <reloco/io/http_client.hpp>
#include <reloco/io/http_server.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/sse.hpp>
#include <reloco/sse.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace {

using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::sse_event;
using reloco::sse_parser;
using reloco::string_view;

void add(std::string &to, string_view more) {
  for (const char c : more) {
    to += c;
  }
}
std::string shown(const sse_event &e) {
  std::string out;
  add(out, e.type);
  out += '|';
  add(out, e.data);
  out += '|';
  add(out, e.id);
  if (e.retry.has_value()) {
    out += "|" + std::to_string(e.retry->as_millis());
  }
  return out;
}

using list = std::vector<std::string>;
/** The events in @p text, given in pieces of @p size. */
list parse(string_view text, std::size_t size, std::size_t room = 64) {
  std::vector<char> storage(room);
  sse_parser parser(span<char>(storage.data(), storage.size()));
  list out;
  span<const std::byte> rest = text.as_bytes();
  while (!rest.empty()) {
    span<const std::byte> piece = rest.first(std::min(size, rest.size()));
    rest = rest.subspan(piece.size());
    for (;;) {
      const auto e = parser.next(piece);
      if (e && !e->has_value()) {
        break;
      }
      out.push_back(e ? shown(**e) : "too large");
    }
  }
  return out;
}
void expect(string_view text, const list &events, std::size_t room = 64) {
  for (std::size_t size = 1; size < 20; ++size) {
    EXPECT_EQ(parse(text, size, room), events) << size;
  }
  EXPECT_EQ(parse(text, 10000, room), events);
}

TEST(Sse, AsTheStandardSays) {
  expect("data: YHOO\ndata: +2\ndata: 10\n\n", {"message|YHOO\n+2\n10|"});
  expect(": test stream\n\ndata: first event\nid: 1\n\ndata:second event\nid\n\ndata:  third event\n\n",
         {"message|first event|1", "message|second event|", "message| third event|"});
  expect("data\n\ndata\ndata\n\ndata:", {"message||", "message|\n|"});
  expect("data:test\n\ndata: test\n\n", {"message|test|", "message|test|"});
  expect("event: add\ndata: 73857293\n\nevent: remove\ndata: 2153\n\n", {"add|73857293|", "remove|2153|"});
}
TEST(Sse, LinesAndFields) {
  expect("data: a\r\rdata: b\r\n\r\ndata: c\n\r\ndata: d\r\n\n",
         {"message|a|", "message|b|", "message|c|", "message|d|"});
  expect("\xEF\xBB\xBF"
         "data: a\n\n",
         {"message|a|"});
  expect("\xEF\xBB"
         "data: a\n\n",
         {});
  expect("\xEF\xEF\xBB\xBF"
         "data: a\n\n",
         {});
  expect("\ndata: a\n\n", {"message|a|"});
  expect("Data: a\ndatas: b\ndatadata: c\n data: d\n\n", {});
  expect("event: x\n\ndata: a\n\n", {"message|a|"});
  expect("event: x\nevent: y\ndata: a\n\n", {"y|a|"});
  expect("event: x\nevent:\ndata: a\n\n", {"message|a|"});
  expect("retry: 1500\ndata: a\n\nretry: 5x\ndata: b\n\nretry:\ndata: c\n\n",
         {"message|a||1500", "message|b|", "message|c|"});
  expect("id: 7\n\ndata: a\n\ndata: b\n\nid: 8\ndata: c\n\n", {"message|a|7", "message|b|7", "message|c|8"});
  expect(string_view("id: 7\ndata: a\n\nid: 8\0\ndata: b\n\n", 32), {"message|a|7", "message|b|7"});
}
TEST(Sse, WhatHasNoRoom) {
  expect("data: 1234567\n\ndata: 12345678\n\ndata: 123\ndata: 123\n\ndata: 123\ndata: 1234\n\ndata: ok\n\n",
         {"message|1234567|", "too large", "message|123\n123|", "too large", "message|ok|"}, 8);
  const std::string type = "event: " + std::string(65, 'x') + "\ndata: a\n\ndata: b\n\n";
  expect(type, {"too large", "message|b|"});
  const std::string id = "id: 1\nid: " + std::string(129, 'x') + "\ndata: a\n\ndata: b\n\n";
  expect(id, {"too large", "message|b|1"});
  expect("data: a\n\n", {"too large"}, 0);
}
TEST(Sse, ConnectsAgain) {
  reloco::array<char, 32> room{};
  sse_parser parser(room.as_span());
  span<const std::byte> in = string_view("id: 4\nretry: 20\ndata: a\n\nid: 5\nda").as_bytes();
  EXPECT_TRUE(parser.next(in).value().has_value());
  EXPECT_FALSE(parser.next(in).value().has_value());
  EXPECT_EQ(parser.last_id(), "5");
  parser.restart();
  in = string_view("ta: x\ndata: b\n\n").as_bytes();
  const auto e = parser.next(in);
  ASSERT_TRUE(e && e->has_value());
  EXPECT_EQ(shown(**e), "message|b|5");
  EXPECT_EQ(parser.retry()->as_millis(), 20U);
}
TEST(Sse, Writes) {
  reloco::array<char, 200> room{};
  sse_event e;
  e.type = "news";
  e.id = "12";
  e.retry = duration::from_millis(3000);
  e.data = "one\ntwo\r\nthree\rfour\n";
  const auto bytes = reloco::write_sse_event(room.as_span(), e);
  ASSERT_TRUE(bytes);
  EXPECT_EQ(string_view::from_bytes(*bytes),
            "event: news\nid: 12\nretry: 3000\ndata: one\ndata: two\ndata: three\ndata: four\ndata: \n\n");
  expect(string_view::from_bytes(*bytes), {"news|one\ntwo\nthree\nfour\n|12|3000"});
  e = sse_event{};
  EXPECT_EQ(string_view::from_bytes(reloco::write_sse_event(room.as_span(), e).value()), "data: \n\n");
  EXPECT_TRUE(reloco::write_sse_event(room.as_span().first(8), e));
  EXPECT_EQ(reloco::write_sse_event(room.as_span().first(7), e).error(), error::capacity_exceeded);
  e.id = "1\n2";
  EXPECT_EQ(reloco::write_sse_event(room.as_span(), e).error(), error::invalid_argument);
  e.id = string_view("1\0", 2);
  EXPECT_EQ(reloco::write_sse_event(room.as_span(), e).error(), error::invalid_argument);
  e.id = "";
  e.type = "a\rb";
  EXPECT_EQ(reloco::write_sse_event(room.as_span(), e).error(), error::invalid_argument);
  expect(reloco::sse_comment, {});
}

#if RELOCO_IO_HAS_DEFAULT_PLATFORM && RELOCO_IO_HAS_SOCKETS

namespace io = reloco::io;
namespace http = reloco::http;
using reactor = io::reactor;
using stream = io::memory_stream<reactor>;
using to_client = io::http_server_connection<stream, 8>;
using to_server = io::http_client_connection<stream, 8>;

/** Sends three events in two chunks, and ends the response. */
struct events_server {
  const test_cell<to_client> &c;
  const test_cell<reloco::array<char, 256>> room{};
  const test_cell<std::string> text{};

  void serve() const noexcept {
    c->start_next([this](result<bool> more) noexcept {
      if (!more || !*more) {
        return;
      }
      EXPECT_EQ(c->request().headers.find("last-event-id"), string_view("6"));
      c->start_response(200, io::sse_headers.as_span(), reloco::nullopt, [this](result<void> r) noexcept {
        EXPECT_TRUE(r);
        for (const char *data : {"one", "two"}) {
          sse_event e;
          e.data = data;
          add(*text, string_view::from_bytes(reloco::write_sse_event(room->as_span(), e).value()));
        }
        add(*text, "id: 7\nda");
        c->start_write(string_view(*text).as_bytes(), [this](result<void> first) noexcept {
          EXPECT_TRUE(first);
          c->start_write(string_view("ta: three\n\n").as_bytes(), [this](result<void> second) noexcept {
            EXPECT_TRUE(second);
            c->start_finish([this](result<void> end) noexcept {
              EXPECT_TRUE(end);
              serve();
            });
          });
        });
      });
    });
  }
};
using reader = io::sse_reader<to_server>;
struct events_client {
  const test_cell<to_server> &c;
  const test_cell<reader> &events;
  const stream &s;
  const test_cell<list> got{};

  void ask() const noexcept {
    const reloco::array<http::header, 1> last{{{string_view("Last-Event-ID"), string_view("6")}}};
    c->start_send("GET", "host", "/", last.as_span(), {}, [this](result<void> sent) noexcept {
      EXPECT_TRUE(sent);
      c->start_receive([this](result<void> head) noexcept {
        EXPECT_TRUE(head);
        EXPECT_TRUE(io::is_sse(c->response()));
        next();
      });
    });
  }
  void next() const noexcept {
    events->start_next([this](result<reloco::optional<sse_event>> e) noexcept {
      ASSERT_TRUE(e);
      if (!e->has_value()) {
        got->push_back("end");
        s.close();
        return;
      }
      got->push_back(shown(**e));
      next();
    });
  }
};

TEST(IoSse, WithHandlers) {
  reactor r;
  io::memory_stream_pair<reactor> pair{r};
  ASSERT_TRUE(r.open());
  ASSERT_TRUE(pair.open(7)); // everything arrives in small pieces
  const stream a = pair.first();
  const stream b = pair.second();
  const io::http_server_options server_options;
  const io::http_connection_options client_options;
  const test_cell<to_client> sc(server_options);
  const test_cell<to_server> cc(client_options);
  ASSERT_TRUE(sc->open(r, a));
  ASSERT_TRUE(cc->open(r, b));
  reloco::array<char, 64> room{};
  const test_cell<sse_parser> parser(room.as_span());
  const test_cell<reader> events(r, *cc, *parser);
  const events_server server{sc};
  const events_client client{cc, events, b};
  server.serve();
  client.ask();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*client.got, (list{"message|one|", "message|two|", "message|three|7", "end"}));
}

TEST(IoSse, MayGoWhileItWaits) {
  reactor r;
  io::memory_stream_pair<reactor> pair{r};
  ASSERT_TRUE(r.open());
  ASSERT_TRUE(pair.open(4096));
  const stream a = pair.first();
  const stream b = pair.second();
  const io::http_connection_options client_options;
  const test_cell<to_server> c(client_options);
  ASSERT_TRUE(c->open(r, b));
  io::stream_write_operation<stream> write(r);
  io::async_write(
      write, a,
      string_view("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\ndata: a\n\ndata: b\n\n").as_bytes(),
      [](result<std::size_t>) noexcept {});
  reloco::array<char, 64> room{};
  const test_cell<sse_parser> parser(room.as_span());
  reloco::cell<int> count{0};
  for (const int events : {1, 3}) { // gone while a kept event is on its way, and while the connection is asked
    const test_cell<reader> e(r, *c, *parser);
    if (events == 1) {
      c->start_send("GET", "host", "/", {}, {}, [](result<void>) noexcept {});
      ASSERT_TRUE(r.run());
      c->start_receive([](result<void> head) noexcept { EXPECT_TRUE(head); });
      ASSERT_TRUE(r.run());
      e->start_next(
          [&count](result<reloco::optional<sse_event>> x) noexcept { count.set(count.get() + (x ? 1 : 100)); });
      ASSERT_TRUE(r.run());
    }
    e->start_next([&count](result<reloco::optional<sse_event>>) noexcept { count.set(count.get() + 1000); });
  }
  ASSERT_TRUE(r.run());
  EXPECT_EQ(count.get(), 1);
}

TEST(IoSse, KnowsTheContentType) {
  const auto is = [](unsigned status, string_view type) {
    reloco::array<http::header, 1> h{{{string_view("Content-Type"), type}}};
    http::response_head head;
    head.status = status;
    head.headers = http::header_list(h.as_span());
    return io::is_sse(head);
  };
  EXPECT_TRUE(is(200, "text/event-stream"));
  EXPECT_TRUE(is(200, "Text/Event-Stream ; charset=utf-8"));
  EXPECT_FALSE(is(204, "text/event-stream"));
  EXPECT_FALSE(is(200, "text/event-streams"));
  EXPECT_FALSE(is(200, ""));
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> send_events(to_client &c) {
  const auto more = co_await c.next();
  EXPECT_TRUE(more && *more);
  co_await co_await c.begin_response(200, io::sse_headers.as_span());
  reloco::array<char, 64> room{};
  for (const char *data : {"one", "much longer than there is room for it", "two"}) {
    sse_event e;
    e.data = data;
    co_await co_await c.write(co_await reloco::write_sse_event(room.as_span(), e));
    co_await co_await c.write(reloco::sse_comment.as_bytes());
  }
  co_await co_await c.finish();
}
reloco::task<void> read_events(const reactor &r, to_server &c, list &got) {
  co_await co_await c.send("GET", "host", "/");
  co_await co_await c.receive();
  reloco::array<char, 16> room{};
  sse_parser parser(room.as_span());
  reader events(r, c, parser);
  for (;;) {
    const auto e = co_await events.next();
    if (e && !e->has_value()) {
      break;
    }
    got.push_back(e ? shown(**e) : "too large");
  }
}
TEST(IoSse, WithCoroutines) {
  reactor r;
  io::memory_stream_pair<reactor> pair{r};
  ASSERT_TRUE(r.open());
  ASSERT_TRUE(pair.open(7)); // everything arrives in small pieces
  const stream a = pair.first();
  const stream b = pair.second();
  const io::http_server_options server_options;
  const io::http_connection_options client_options;
  to_client sc(server_options);
  to_server cc(client_options);
  ASSERT_TRUE(sc.open(r, a));
  ASSERT_TRUE(cc.open(r, b));
  list got;
  EXPECT_TRUE(io::spawn(r, send_events(sc)));
  EXPECT_TRUE(io::spawn(r, read_events(r, cc, got)));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got, (list{"message|one|", "too large", "message|two|"}));
}
#endif

#endif

} // namespace
