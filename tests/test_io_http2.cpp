// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/http2.hpp: a client and a server, each on one end of a stream in memory.

#include <reloco/io/platform.hpp>
#include <reloco/io/reactor.hpp>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

#include "run_ready.hpp"
#include "test_cell.hpp"

#include <reloco/duration.hpp>
#include <reloco/error.hpp>
#include <reloco/http2.hpp>
#include <reloco/io/http2.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <list>
#include <map>
#include <string>
#include <vector>

namespace {

namespace io = reloco::io;
namespace http2 = reloco::http2;
using http2::event_kind;
using reloco::duration;
using reloco::error;
using reloco::span;
using reloco::string_view;
using reactor = io::reactor;
using stream_type = io::memory_stream<reactor>;
using connection = io::http2_connection<stream_type>;
using client = io::http2_client<connection>;
using fetch = io::http2_fetch<connection>;
using bytes = std::vector<std::byte>;

bytes many(std::size_t size) {
  bytes b;
  for (std::size_t i = 0; i < size; ++i) {
    b.push_back(static_cast<std::byte>(i * 7U & 0xFFU));
  }
  return b;
}

/** @brief Says again what is sent to it: "/echo"; has nothing at other targets, and never answers at "/never". */
class echo {
public:
  echo(const reactor &r RELOCO_LIFETIMEBOUND, const stream_type &s RELOCO_LIFETIMEBOUND)
      : session_(http2::side::server, memory_.rooms()), h2_(r, s, session_) {}
  echo(const echo &) = delete;
  echo &operator=(const echo &) = delete;
  ~echo() = default;

  void run() const noexcept {
    h2_->start_next([this](const reloco::result<http2::event> &e) noexcept { on(e); });
  }
  void leave() const noexcept { h2_->go_away(); }

  const test_cell<reloco::optional<error>> ended{};
  const test_cell<int> resets{0};

private:
  struct body {
    std::string target{};
    bool answered{false};
    bool whole{false};
    bytes data{};
    std::size_t at{0};
  };
  void on(const reloco::result<http2::event> &e) const noexcept {
    if (!e) {
      *ended = e.error();
      return;
    }
    body &b = (*bodies_)[e->stream];
    switch (e->kind) {
    case event_kind::request:
      for (const char c : e->target) {
        b.target.push_back(c);
      }
      go_on(e->stream, b);
      break;
    case event_kind::data:
      for (const std::byte v : e->data) {
        b.data.push_back(v);
      }
      b.whole = e->end;
      go_on(e->stream, b);
      break;
    case event_kind::writable:
      go_on(e->stream, b);
      break;
    case event_kind::reset:
      ++*resets;
      break;
    default:
      break;
    }
    run();
  }
  void go_on(http2::stream_id id, body &b) const noexcept {
    if (!b.answered && b.target != "/never") {
      const bool known = b.target == "/echo";
      const auto ok = h2_->respond(id, known ? 200 : 404, {}, !known);
      EXPECT_TRUE(ok || ok.error() == error::busy); // it says when there is room again
      b.answered = ok.has_value();
    }
    if (!b.whole || !b.answered || b.at == b.data.size()) {
      return;
    }
    const auto n = h2_->write(id, span<const std::byte>(b.data).subspan(b.at), true);
    EXPECT_TRUE(n);
    b.at += n ? *n : 0;
  }

  http2::storage<8, 2000> memory_{};
  http2::session session_;
  const test_cell<connection> h2_;
  const test_cell<std::map<http2::stream_id, body>> bodies_{};
};

/** @brief One request that is waited for. */
class asking {
public:
  asking(const reactor &r RELOCO_LIFETIMEBOUND, std::size_t room) : room_(room), op_(r) {}
  asking(const asking &) = delete;
  asking &operator=(const asking &) = delete;
  ~asking() = default;
  void start(client &c, string_view target RELOCO_LIFETIME_CAPTURE_BY_THIS,
             const bytes &body RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    head_.method = body.empty() ? "GET" : "POST";
    head_.target = target;
    const test_cell<reloco::optional<reloco::result<io::http2_response>>> &got = got_;
    c.start_fetch(op_, head_, body, room_, [&got](const reloco::result<io::http2_response> &r) noexcept { *got = r; });
  }
  [[nodiscard]] bool done() const { return got_->has_value(); }
  [[nodiscard]] unsigned status() const { return done() && **got_ ? (**got_)->status : 0; }
  [[nodiscard]] reloco::optional<error> failed() const {
    return done() && !**got_ ? reloco::optional<error>((*got_)->error()) : reloco::nullopt;
  }
  [[nodiscard]] bytes body() const {
    bytes b;
    if (done() && **got_) {
      for (const std::byte v : span<const std::byte>(room_).first((**got_)->size)) {
        b.push_back(v);
      }
    }
    return b;
  }

private:
  bytes room_;
  http2::request_head head_{};
  const test_cell<reloco::optional<reloco::result<io::http2_response>>> got_{};
  fetch op_;
};

class IoHttp2 : public ::testing::TestWithParam<std::size_t> {};
INSTANTIATE_TEST_SUITE_P(BytesOnTheWay, IoHttp2, ::testing::Values(33, 1 << 20));

TEST_P(IoHttp2, MoreRequestsThanStreams) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(GetParam()));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  const echo server(r, there);
  server.run();
  const bytes body = many(20000); // more than any room
  const bytes none;
  http2::storage<32, 2000> memory; // more than the server has, which refuses some
  http2::session session(http2::side::client, memory.rooms());
  connection h2(r, here, session);
  std::list<asking> all;
  for (int i = 0; i < 20; ++i) {
    all.emplace_back(r, body.size());
  }
  asking wrong(r, 10);
  client c(h2);
  for (asking &one : all) {
    one.start(c, "/echo", body);
  }
  wrong.start(c, "/other", none);
  const auto finished = [&all, &wrong] {
    bool yes = wrong.done();
    for (const asking &one : all) {
      yes = yes && one.done();
    }
    return yes;
  };
  for (int i = 0; i < 100000 && !finished(); ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
  }
  for (const asking &one : all) {
    EXPECT_EQ(one.status(), 200U);
    EXPECT_EQ(one.body(), body);
  }
  EXPECT_EQ(wrong.status(), 404U);
  EXPECT_FALSE(server.ended->has_value());
}

TEST(IoHttp2End, TooMuchTooLateOrGone) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(1 << 16));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  const echo server(r, there);
  server.run();
  const bytes body = many(100);
  const bytes none;
  http2::storage<8, 2000> memory;
  http2::session session(http2::side::client, memory.rooms());
  connection h2(r, here, session);
  asking large(r, 99);
  asking late(r, 10);
  asking good(r, 100);
  client c(h2, duration::from_millis(200));
  large.start(c, "/echo", body);
  late.start(c, "/never", none);
  ASSERT_TRUE(run_ready(r, duration::from_millis(400)));
  EXPECT_EQ(large.failed(), error::message_too_large);
  EXPECT_EQ(late.failed(), error::timed_out);
  EXPECT_EQ(*server.resets, 1); // it was told that nobody waits; the other one was whole
  good.start(c, "/echo", body); // the others did it no harm
  ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  EXPECT_EQ(good.body(), body);

  server.leave();
  ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  asking after(r, 100);
  after.start(c, "/echo", body);
  ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  EXPECT_TRUE(after.failed().has_value());
}
TEST(IoHttp2End, NoHttp2) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(1 << 16));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  const echo server(r, there);
  server.run();
  stream_type::write_operation write(r);
  here.start_write(
      write, string_view("GET / HTTP/1.1\r\n\r\n").as_bytes(), [](reloco::result<std::size_t>) noexcept {},
      reloco::nullopt);
  ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  EXPECT_EQ(*server.ended, error::bad_message);
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> ask_twice(client &c, std::string &got) {
  bytes room(100);
  http2::request_head head;
  head.method = "POST";
  head.target = "/echo";
  for (const string_view text : {string_view("one "), string_view("two")}) {
    const auto r = co_await c.fetch(head, text.as_bytes(), room);
    if (!r || r->status != 200) {
      co_return;
    }
    for (const std::byte b : span<const std::byte>(room).first(r->size)) {
      got.push_back(std::to_integer<char>(b));
    }
  }
}
TEST_P(IoHttp2, WithCoroutines) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(GetParam()));
  const stream_type here = pair.first();
  const stream_type there = pair.second();
  const echo server(r, there);
  server.run();
  http2::storage<8, 2000> memory;
  http2::session session(http2::side::client, memory.rooms());
  connection h2(r, here, session);
  std::string got;
  {
    client c(h2);
    ASSERT_TRUE(io::spawn(r, ask_twice(c, got)));
    ASSERT_TRUE(run_ready(r, duration::from_millis(20)));
  }
  EXPECT_EQ(got, "one two");
}
#endif

} // namespace

#endif
