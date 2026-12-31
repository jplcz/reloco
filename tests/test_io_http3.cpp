// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/http3.hpp: a server and clients on UDP sockets of this machine, with a handshake that only looks like TLS.

#include <reloco/io/platform.hpp>
#include <reloco/io/reactor.hpp>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

#include "quic_network.hpp"
#include "run_ready.hpp"
#include "test_cell.hpp"

#include <reloco/array.hpp>
#include <reloco/duration.hpp>
#include <reloco/error.hpp>
#include <reloco/http3.hpp>
#include <reloco/io/http3.hpp>
#include <reloco/io/quic.hpp>
#include <reloco/io/sockets.hpp>
#include <reloco/optional.hpp>
#include <reloco/quic.hpp>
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
namespace net = reloco::net;
namespace quic = reloco::quic;
namespace http3 = reloco::http3;
using http3::event_kind;
using quic_tests::toy_tls;
using reloco::duration;
using reloco::error;
using reloco::span;
using reloco::string_view;
using reactor = io::reactor;
using endpoint = io::quic_endpoint<reactor>;
using bytes = std::vector<std::byte>;

[[maybe_unused]] net::udp_socket udp() { return io::udp_bind({net::ipv4_address::loopback(), 0}).value(); }

/** @brief The first bytes are the names of a connection, which must differ on one socket. */
[[maybe_unused]] reloco::array<std::byte, 32> seed_of(std::uint8_t v) {
  reloco::array<std::byte, 32> seed = quic_tests::seed_of(v);
  seed[0] = static_cast<std::byte>(v);
  seed[8] = static_cast<std::byte>(v + 128U);
  return seed;
}

[[maybe_unused]] bytes many(std::size_t size) {
  bytes b;
  for (std::size_t i = 0; i < size; ++i) {
    b.push_back(static_cast<std::byte>(i * 7U & 0xFFU));
  }
  return b;
}

/** @brief A connection with all that it needs. */
template <typename Block> struct place {
  static constexpr std::size_t streams = 12;
  using quic_type = quic::connection<toy_tls, Block>;
  using session_type = http3::session<quic_type>;
  using connection = io::http3_connection<session_type, reactor>;

  template <typename Who>
  place(const endpoint &udp RELOCO_LIFETIMEBOUND, quic::side side, std::uint8_t seed, const Who &who)
      : quic_(side, toy_tls(), streams_->rooms(),
              side == quic::side::server ? http3::for_server(6) : http3::for_client(), seed_of(seed)),
        session_(*quic_, rooms_->rooms()), h3(udp, *session_, who) {}
  place(const place &) = delete;
  place &operator=(const place &) = delete;
  ~place() = default;

private:
  const test_cell<quic::storage<streams, 8 * 1024>> streams_{};
  const test_cell<http3::storage<streams, 4 * 1024, 1024>> rooms_{};
  const test_cell<quic_type> quic_;
  const test_cell<session_type> session_;

public:
  const test_cell<connection> h3;
};

/** @brief Says again what is sent to it: "/echo"; has nothing at other targets, and never answers at "/never". */
template <typename Block> class echo {
public:
  echo(const endpoint &udp RELOCO_LIFETIMEBOUND, std::uint8_t seed, const io::quic_incoming &first)
      : place_(udp, quic::side::server, seed, first) {
    run();
  }
  echo(const echo &) = delete;
  echo &operator=(const echo &) = delete;
  ~echo() = default;

  const test_cell<reloco::optional<error>> ended{};
  const test_cell<int> resets{0};
  void leave() const noexcept { place_.h3->go_away(); }

private:
  struct body {
    std::string target{};
    bool answered{false};
    bool whole{false};
    bytes data{};
    std::size_t at{0};
  };
  void run() const noexcept {
    place_.h3->start_next([this](const reloco::result<http3::event> &e) noexcept { on(e); });
  }
  void on(const reloco::result<http3::event> &e) const noexcept {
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
      b.whole = e->end;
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
  void go_on(http3::stream_id id, body &b) const noexcept {
    if (!b.answered && b.target != "/never") {
      const bool known = b.target == "/echo";
      const auto ok = place_.h3->respond(id, known ? 200 : 404, {}, !known);
      EXPECT_TRUE(ok || ok.error() == error::busy); // it says when there is room again
      b.answered = ok.has_value();
    }
    if (!b.whole || !b.answered || b.at == b.data.size()) {
      return;
    }
    const auto n = place_.h3->write(id, span<const std::byte>(b.data).subspan(b.at), true);
    EXPECT_TRUE(n);
    b.at += n ? *n : 0;
  }

  const place<Block> place_;
  const test_cell<std::map<http3::stream_id, body>> bodies_{};
};

template <typename Block> class server {
public:
  explicit server(const reactor &r RELOCO_LIFETIMEBOUND) : udp_(r, socket_) { listen(); }
  server(const server &) = delete;
  server &operator=(const server &) = delete;
  ~server() = default;
  [[nodiscard]] net::socket_address address() const { return socket_.local_address().value(); }

private:
  void listen() const noexcept {
    udp_.start_accept([this](const reloco::result<io::quic_incoming> &first) noexcept {
      ASSERT_TRUE(first);
      all->emplace_back(udp_, static_cast<std::uint8_t>(100 + all->size()), *first);
      listen();
    });
  }
  net::udp_socket socket_ = udp();
  const endpoint udp_;

public:
  const test_cell<std::list<echo<Block>>> all{}; // goes before the socket
};

/** @brief One request that is waited for. */
template <typename Connection> class asking {
public:
  asking(const reactor &r RELOCO_LIFETIMEBOUND, std::size_t room) : room_(room), op_(r) {}
  asking(const asking &) = delete;
  asking &operator=(const asking &) = delete;
  ~asking() = default;
  void start(io::http3_client<Connection> &c, string_view target RELOCO_LIFETIME_CAPTURE_BY_THIS,
             const bytes &body RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    head_.method = body.empty() ? "GET" : "POST";
    head_.target = target;
    head_.authority = "example.org";
    const test_cell<reloco::optional<reloco::result<io::http3_response>>> &got = got_;
    c.start_fetch(op_, head_, body, room_, [&got](const reloco::result<io::http3_response> &r) noexcept { *got = r; });
  }
  [[nodiscard]] bool done() const { return got_->has_value(); }
  [[nodiscard]] unsigned status() const { return done() && **got_ ? (**got_)->status : 0; }
  [[nodiscard]] reloco::optional<error> failed() const {
    return done() && !**got_ ? reloco::optional<error>((*got_)->error()) : reloco::nullopt;
  }
  [[nodiscard]] bool holds(const bytes &body) const {
    bytes b;
    if (done() && **got_) {
      for (const std::byte v : span<const std::byte>(room_).first((**got_)->size)) {
        b.push_back(v);
      }
    }
    return b == body;
  }

private:
  bytes room_;
  http3::request_head head_{};
  const test_cell<reloco::optional<reloco::result<io::http3_response>>> got_{};
  io::http3_fetch<Connection> op_;
};

template <typename Done> void run_until(const reactor &r, Done done, int most = 5000) {
  for (int i = 0; i < most && !done(); ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(1)));
  }
  EXPECT_TRUE(done());
}

QUIC_TEST(IoHttp3, MoreRequestsThanStreams) {
  using connection = typename place<Block>::connection;
  reactor r;
  ASSERT_TRUE(r.open());
  const server<Block> there(r);
  const net::udp_socket socket = udp();
  const endpoint here(r, socket);
  const bytes body = many(30000); // more than any room
  const bytes none;
  const place<Block> one(here, quic::side::client, 1, there.address());
  const place<Block> two(here, quic::side::client, 2, there.address());
  std::list<asking<connection>> all;
  for (int i = 0; i < 40; ++i) {
    all.emplace_back(r, body.size());
  }
  asking<connection> wrong(r, 10);
  io::http3_client first(*one.h3);
  io::http3_client second(*two.h3);
  bool odd = false;
  for (asking<connection> &a : all) {
    a.start(odd ? first : second, "/echo", body);
    odd = !odd;
  }
  wrong.start(first, "/other", none);
  run_until(r, [&all, &wrong] {
    bool yes = wrong.done();
    for (const asking<connection> &a : all) {
      yes = yes && a.done();
    }
    return yes;
  });
  for (const asking<connection> &a : all) {
    EXPECT_EQ(a.status(), 200U);
    EXPECT_TRUE(a.holds(body));
  }
  EXPECT_EQ(wrong.status(), 404U);
  EXPECT_EQ(there.all->size(), 2U);
}

QUIC_TEST(IoHttp3, TooMuchTooLateOrGone) {
  using connection = typename place<Block>::connection;
  reactor r;
  ASSERT_TRUE(r.open());
  const server<Block> there(r);
  const net::udp_socket socket = udp();
  const endpoint here(r, socket);
  const bytes body = many(100);
  const bytes none;
  asking<connection> large(r, 99);
  asking<connection> late(r, 10);
  asking<connection> good(r, 100);
  asking<connection> after(r, 100);
  {
    const place<Block> one(here, quic::side::client, 1, there.address());
    io::http3_client c(*one.h3, duration::from_millis(300));
    large.start(c, "/echo", body);
    late.start(c, "/never", none);
    run_until(r, [&large, &late] { return large.done() && late.done(); });
    EXPECT_EQ(large.failed(), error::message_too_large);
    EXPECT_EQ(late.failed(), error::timed_out);
    good.start(c, "/echo", body); // the others did it no harm
    run_until(r, [&good] { return good.done(); });
    EXPECT_TRUE(good.holds(body));

    for (const echo<Block> &e : *there.all) {
      EXPECT_GE(*e.resets, 1); // it was told that nobody waits
      e.leave();
    }
    ASSERT_TRUE(run_ready(r, duration::from_millis(20)));
    after.start(c, "/echo", body);
    run_until(r, [&after] { return after.done(); });
    EXPECT_TRUE(after.failed().has_value());
  }
  run_until(r, [&there] { // the client has said goodbye
    bool all = there.all->size() == 1;
    for (const echo<Block> &e : *there.all) {
      all = all && *e.ended == error::connection_reset;
    }
    return all;
  });
}

#if RELOCO_HAS_COROUTINES
template <typename Connection> reloco::task<void> ask_twice(io::http3_client<Connection> &c, std::string &got) {
  bytes room(100);
  http3::request_head head;
  head.method = "POST";
  head.target = "/echo";
  head.authority = "example.org";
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
template <typename Block> reloco::task<void> serve_one(const endpoint &udp, std::string &log) {
  const auto first = co_await udp.accept();
  if (!first) {
    co_return;
  }
  const place<Block> one(udp, quic::side::server, 100, *first);
  while (const auto e = co_await one.h3->next()) {
    if (e->kind == event_kind::request) {
      log.push_back('r');
      if (!one.h3->respond(e->stream, 200, {}, false)) {
        co_return;
      }
    } else if (e->kind == event_kind::data) {
      log.push_back('d');
      if (!one.h3->write(e->stream, e->data, e->end)) {
        co_return;
      }
    } else if (e->kind == event_kind::closed) {
      log.push_back('c');
    }
  }
  log.push_back('.');
}
QUIC_TEST(IoHttp3, WithCoroutines) {
  reactor r;
  ASSERT_TRUE(r.open());
  const net::udp_socket a = udp();
  const net::udp_socket b = udp();
  const endpoint here(r, a);
  const endpoint there(r, b);
  std::string got;
  std::string log;
  ASSERT_TRUE(io::spawn(r, serve_one<Block>(there, log)));
  {
    const place<Block> one(here, quic::side::client, 1, b.local_address().value());
    io::http3_client c(*one.h3);
    ASSERT_TRUE(io::spawn(r, ask_twice(c, got)));
    run_until(r, [&got] { return got == "one two"; });
  }
  run_until(r, [&log] { return !log.empty() && log.find("c.") != std::string::npos; });
}
#endif

} // namespace

#endif
