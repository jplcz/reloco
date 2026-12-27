// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/http_server.hpp, in memory and over sockets. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include "reactor_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/cell.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/http_server.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/lifetime.hpp>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM && RELOCO_IO_HAS_SOCKETS

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace http = reloco::http;
namespace io = reloco::io;
namespace net = reloco::net;
using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using reactor = io::reactor;
using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;
using stream = io::memory_stream<reactor>;
using connection = io::http_server_connection<stream, 8>;

std::string str(span<const std::byte> b) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const string_view s = string_view::from_bytes(b);
    return {s.begin(), s.end()};
  }
}
string_view sv(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }

/** Without the Date header, which changes. */
std::string undated(std::string text) {
  for (std::size_t at = 0; (at = text.find("Date: ")) != std::string::npos;) {
    text.erase(at, text.find('\n', at) + 1 - at);
  }
  return text;
}

/** Sends a text, and collects what comes until the end. */
class client {
public:
  client(const reactor &r RELOCO_LIFETIMEBOUND, const stream &s RELOCO_LIFETIMEBOUND) : s_(s), write_(r), read_(r) {}
  void send(std::string text, bool close = false) const {
    *text_ = std::move(text);
    *close_ = close;
    io::async_write(*write_, s_, sv(*text_).as_bytes(), [this](result<std::size_t>) noexcept {
      if (*close_) {
        s_.close();
      }
    });
  }
  void receive() const {
    io::async_read_some(*read_, s_, *buf_, [this](result<std::size_t> n) noexcept {
      if (!n || *n == 0) {
        *ended = true;
        s_.close(); // as clients do, or the server would wait for a while after it refused something
        return;
      }
      *got += str(buf_->as_span().first(*n));
      receive();
    });
  }
  const test_cell<std::string> got{};
  const test_cell<bool> ended{false};

private:
  const stream &s_;
  test_cell<io::stream_write_operation<stream>> write_;
  test_cell<io::stream_read_some_operation<stream>> read_;
  test_cell<std::string> text_{};
  test_cell<bool> close_{false};
  test_cell<reloco::array<std::byte, 64>> buf_{};
};

/** Answers with method, target and body, by handlers. */
struct echo_server {
  const test_cell<connection> &c;
  bool read_bodies{true};
  bool respond{true};
  const test_cell<std::vector<std::string>> seen{};
  const test_cell<reloco::vector<std::byte>> body{};
  const test_cell<std::string> answer{};
  const test_cell<result<bool>> last{true};
  reloco::cell<bool> ended{false};

  void next() const noexcept {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      c->start_next([this](result<bool> more) noexcept {
        *last = more;
        if (!more || !*more) {
          ended.set(true);
          return;
        }
        seen->push_back(std::string(c->request().target.begin(), c->request().target.end()));
        if (!respond) {
          next();
        } else if (read_bodies) {
          body->clear();
          c->start_read_all(*body, [this](result<void> r) noexcept {
            if (r) {
              reply();
            } else {
              next(); // which answers for it
            }
          });
        } else {
          reply();
        }
      });
    }
  }
  void reply() const noexcept {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      const http::request_head &q = c->request(); // still there after the body
      *answer =
          std::string(q.method.begin(), q.method.end()) + " " + seen->back() + " " + str(span<const std::byte>(*body));
      const reloco::array<http::header, 1> headers{{{"X-Test", "yes"}}};
      c->start_respond(200, headers.as_span(), sv(*answer).as_bytes(), [this](result<void> r) noexcept {
        EXPECT_TRUE(r);
        next();
      });
    }
  }
};

class IoHttpServerTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(r.open());
    ASSERT_TRUE(pair.open(50));
  }
  /** What the client gets for @p text. */
  std::string talk(std::string text, bool close = false) const {
    EXPECT_TRUE(c->open(r, there));
    peer->receive();
    peer->send(std::move(text), close);
    server->next();
    EXPECT_TRUE(r.run());
    if (server->ended.get()) {
      there.close();
      EXPECT_TRUE(r.run());
    }
    return undated(*peer->got);
  }

  reactor r;
  io::memory_stream_pair<reactor> pair{r};
  stream here{pair.first()};
  stream there{pair.second()};
  const test_cell<client> peer{r, here};
  io::http_server_options options = [] {
    io::http_server_options o;
    o.idle = duration::from_millis(150); // or the reactor would not run out of work
    return o;
  }();
  reactor::cancel_signal closing{r};
  const test_cell<connection> c{options, closing};
  const test_cell<echo_server> server{c};
};

TEST_F(IoHttpServerTest, KeepsAlive) {
  EXPECT_EQ(talk("GET /1 HTTP/1.1\r\nHost: a\r\n\r\n"
                 "PUT /2 HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nhello"
                 "PUT /3 HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n4\r\nsome\r\n2\r\n!!\r\n0\r\n\r\n"
                 "HEAD /4 HTTP/1.1\r\nHost: a\r\n\r\n"
                 "GET /5 HTTP/1.0\r\nConnection: keep-alive\r\n\r\n"
                 "GET /6 HTTP/1.0\r\n\r\n"
                 "GET /never HTTP/1.0\r\n\r\n"),
            "HTTP/1.1 200 OK\r\nX-Test: yes\r\nContent-Length: 7\r\n\r\nGET /1 "
            "HTTP/1.1 200 OK\r\nX-Test: yes\r\nContent-Length: 12\r\n\r\nPUT /2 hello"
            "HTTP/1.1 200 OK\r\nX-Test: yes\r\nContent-Length: 13\r\n\r\nPUT /3 some!!"
            "HTTP/1.1 200 OK\r\nX-Test: yes\r\nContent-Length: 8\r\n\r\n"
            "HTTP/1.1 200 OK\r\nX-Test: yes\r\nContent-Length: 7\r\nConnection: keep-alive\r\n\r\nGET /5 "
            "HTTP/1.1 200 OK\r\nX-Test: yes\r\nContent-Length: 7\r\nConnection: close\r\n\r\nGET /6 ");
  EXPECT_TRUE(server->ended.get());
  EXPECT_TRUE(*server->last);
  EXPECT_EQ(server->seen->size(), 6U);
}

TEST_F(IoHttpServerTest, SkipsWhatTheHandlerLeaves) {
  server->read_bodies = false;
  const std::string got = talk("PUT /1 HTTP/1.1\r\nHost: a\r\nContent-Length: 500\r\n\r\n" + std::string(500, 'x') +
                               "GET /2 HTTP/1.1\r\nHost: a\r\n\r\n");
  EXPECT_EQ(*server->seen, (std::vector<std::string>{"/1", "/2"}));
  EXPECT_NE(got.find("GET /2"), std::string::npos);
}

TEST_F(IoHttpServerTest, AnswersForTheHandler) {
  server->respond = false;
  EXPECT_EQ(talk("GET /1 HTTP/1.1\r\nHost: a\r\n\r\nGET /2 HTTP/1.1\r\nHost: a\r\nConnection: close\r\n\r\n"),
            "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n"
            "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
}

TEST_F(IoHttpServerTest, Continues) {
  const std::string got = talk("PUT /1 HTTP/1.1\r\nHost: a\r\nExpect: 100-continue\r\nContent-Length: 2\r\n\r\nok");
  EXPECT_EQ(got.rfind("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\n", 0), 0U) << got;
}

TEST_F(IoHttpServerTest, DoesNotWaitForWhatItDidNotAskFor) {
  server->read_bodies = false;
  const std::string got = talk("PUT /1 HTTP/1.1\r\nHost: a\r\nExpect: 100-continue\r\nContent-Length: 9\r\n\r\n");
  EXPECT_EQ(got.find("100 Continue"), std::string::npos);
  EXPECT_NE(got.find("200 OK"), std::string::npos);
}

TEST_F(IoHttpServerTest, BodiesHaveALimit) {
  const std::string got = talk("PUT /1 HTTP/1.1\r\nHost: a\r\nContent-Length: 1048577\r\n\r\nxyz");
  EXPECT_EQ(got.rfind("HTTP/1.1 413 ", 0), 0U) << got;
  EXPECT_NE(got.find("Connection: close"), std::string::npos);
}

TEST_F(IoHttpServerTest, ChunkedBodiesHaveOneToo) {
  std::string text = "PUT /1 HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n";
  for (int i = 0; i < 33; ++i) {
    text += "8000\r\n" + std::string(0x8000, 'x') + "\r\n";
  }
  EXPECT_EQ(talk(text).rfind("HTTP/1.1 413 ", 0), 0U);
}

struct bad_request {
  std::string_view text;
  std::string_view status;
  error e;
};
class IoHttpServerBadTest : public IoHttpServerTest, public ::testing::WithParamInterface<bad_request> {};

TEST_P(IoHttpServerBadTest, Refuses) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const std::string got = talk(std::string(GetParam().text));
    EXPECT_EQ(got, "HTTP/1.1 " + std::string(GetParam().status) + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    EXPECT_TRUE(server->ended.get());
    EXPECT_EQ(server->last->error(), GetParam().e);
    EXPECT_TRUE(server->seen->empty());
  }
}
INSTANTIATE_TEST_SUITE_P(
    All, IoHttpServerBadTest,
    ::testing::Values(bad_request{"nonsense\r\n\r\n", "400 Bad Request", error::bad_message},
                      bad_request{"GET / HTTP/1.1\r\n\r\n", "400 Bad Request", error::bad_message}, // no Host
                      bad_request{"GET / HTTP/2.0\r\nHost: a\r\n\r\n", "505 HTTP Version Not Supported",
                                  error::protocol_not_supported},
                      bad_request{"PUT / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: gzip\r\n\r\n", "501 Not Implemented",
                                  error::unsupported_operation},
                      bad_request{"PUT / HTTP/1.1\r\nHost: a\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n",
                                  "400 Bad Request", error::bad_message},
                      bad_request{"GET / HTTP/1.1\r\nHost: a\r\n1:\r\n2:\r\n3:\r\n4:\r\n5:\r\n6:\r\n7:\r\n8:\r\n\r\n",
                                  "431 Request Header Fields Too Large", error::capacity_exceeded}));

TEST_F(IoHttpServerTest, LongHead) {
  const std::string got = talk("GET /" + std::string(9000, 'x') + " HTTP/1.1\r\nHost: a\r\n\r\n");
  EXPECT_EQ(got.rfind("HTTP/1.1 431 ", 0), 0U) << got;
}

TEST_F(IoHttpServerTest, ClientsThatLeave) {
  EXPECT_EQ(talk("GET / HTTP/1.1\r\nHo", true), "");
  EXPECT_TRUE(server->ended.get());
  EXPECT_EQ(server->last->error(), error::out_of_bounds);
  server->ended.set(false);
  server->next(); // and stays ended
  EXPECT_TRUE(r.run());
  EXPECT_TRUE(server->ended.get() && *server->last && !**server->last);
}

TEST_F(IoHttpServerTest, Closing) {
  EXPECT_TRUE(c->open(r, there));
  peer->receive();
  peer->send("GET /1 HTTP/1.1\r\nHost: a\r\n\r\n");
  server->next();
  EXPECT_TRUE(r.run_for(duration::from_millis(20)));
  EXPECT_FALSE(server->ended.get());
  closing.emit();
  EXPECT_TRUE(r.run_for(duration::from_millis(50)));
  EXPECT_TRUE(server->ended.get() && *server->last);
  EXPECT_TRUE(*peer->ended);
}

TEST_F(IoHttpServerTest, TimeLimits) {
  options.idle = duration::from_millis(30);
  options.progress = duration::from_millis(30);
  const test_cell<connection> quick(options);
  EXPECT_TRUE(quick->open(r, there));
  echo_server s{quick};
  peer->receive();
  peer->send("PUT /1 HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nhel"); // and nothing more
  s.next();
  EXPECT_TRUE(r.run());
  EXPECT_EQ(undated(*peer->got), "HTTP/1.1 408 Request Timeout\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
  EXPECT_TRUE(s.ended.get());

  reactor::cancel_signal unused(r);
  io::memory_stream_pair<reactor> other(r);
  ASSERT_TRUE(other.open(50));
  const stream a = other.first();
  const stream b = other.second();
  client idle(r, a);
  const test_cell<connection> waits(options);
  EXPECT_TRUE(waits->open(r, b));
  echo_server w{waits};
  idle.receive();
  w.next();
  EXPECT_TRUE(r.run());
  EXPECT_TRUE(w.ended.get() && *w.last);
  EXPECT_EQ(*idle.got, ""); // quietly
}

TEST_F(IoHttpServerTest, Streams) {
  EXPECT_TRUE(c->open(r, there));
  peer->receive();
  peer->send("GET /1 HTTP/1.1\r\nHost: a\r\n\r\nGET /2 HTTP/1.1\r\nHost: a\r\n\r\nGET /3 HTTP/1.0\r\n\r\n");
  const reloco::cell<int> step{0};
  struct runner {
    const test_cell<connection> &c;
    const reloco::cell<int> &step;
    void next() const {
      c->start_next([this](result<bool> more) noexcept {
        if (!more || !*more) {
          return;
        }
        const bool sized = c->request().target == "/2";
        c->start_response(200, {}, sized ? reloco::optional<std::uint64_t>(6) : reloco::nullopt,
                          [this](result<void> r) noexcept {
                            EXPECT_TRUE(r);
                            one();
                          });
      });
    }
    void one() const {
      c->start_write(string_view("abc").as_bytes(), [this](result<void> r) noexcept {
        EXPECT_TRUE(r);
        c->start_write({}, [this](result<void> r2) noexcept { // nothing, not the end
          EXPECT_TRUE(r2);
          c->start_write(string_view("def").as_bytes(), [this](result<void>) noexcept {
            c->start_finish([this](result<void> r3) noexcept {
              EXPECT_TRUE(r3);
              step.set(step.get() + 1);
              next();
            });
          });
        });
      });
    }
  } run{c, step};
  run.next();
  EXPECT_TRUE(r.run());
  EXPECT_EQ(step.get(), 3);
  EXPECT_EQ(undated(*peer->got),
            "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n3\r\ndef\r\n0\r\n\r\n"
            "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nabcdef"
            "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\nabcdef");
}

TEST_F(IoHttpServerTest, WrongResponses) {
  EXPECT_TRUE(c->open(r, there));
  peer->receive();
  peer->send("GET /1 HTTP/1.1\r\nHost: a\r\nConnection: close\r\n\r\n");
  const test_cell<std::vector<error>> errors{};
  const auto note = [&errors](result<void> e) noexcept { errors->push_back(e ? error{} : e.error()); };
  c->start_next([](result<bool>) noexcept {});
  EXPECT_TRUE(r.run());
  const reloco::array<http::header, 1> length{{{"Content-Length", "5"}}};
  const reloco::array<http::header, 1> split{{{"X", "a\r\nY: b"}}};
  const std::string large(5000, 'x');
  const reloco::array<http::header, 1> too_long{{{"X", sv(large)}}};
  for (const auto &headers : {length, split, too_long}) {
    c->start_respond(200, headers.as_span(), {}, note);
    EXPECT_TRUE(r.run());
  }
  c->start_respond(204, {}, string_view("x").as_bytes(), note);
  EXPECT_TRUE(r.run());
  c->start_write(string_view("x").as_bytes(), note);
  EXPECT_TRUE(r.run());
  c->start_response(200, {}, 2, note);
  EXPECT_TRUE(r.run());
  c->start_write(string_view("xyz").as_bytes(), note);
  EXPECT_TRUE(r.run());
  c->start_finish(note);
  EXPECT_TRUE(r.run());
  c->start_respond(200, {}, {}, note);
  EXPECT_TRUE(r.run());
  EXPECT_EQ(*errors, (std::vector<error>{error::invalid_argument, error::invalid_argument, error::capacity_exceeded,
                                         error::invalid_argument, error::invalid_state, error{},
                                         error::invalid_argument, error::invalid_state, error::invalid_state}));
  EXPECT_EQ(undated(*peer->got), "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n");
}

#if RELOCO_HAS_COROUTINES

/** Sends @p text to @p at on a connection of its own, and reads until the end. */
std::string ask(const net::socket_address &at, const std::string &text) {
  auto s = net::tcp_stream::connect(at);
  EXPECT_TRUE(s);
  EXPECT_TRUE(s->set_read_timeout(duration::from_secs(20)));
  EXPECT_TRUE(s->write_all(sv(text).as_bytes()));
  std::string got;
  reloco::array<std::byte, 4096> buf{};
  for (;;) {
    const auto n = s->read(buf);
    if (!n || *n == 0) {
      return undated(got);
    }
    got += str(buf.as_span().first(*n));
  }
}

template <typename Reactor> void serves_routes(int threads) {
  using peer = io::http_connection_of<Reactor>;
  using task = typename io::http_router<peer>::task_type;
  Reactor r;
  ASSERT_TRUE(r.open());
  auto l = io::tcp_listen(net::socket_address(net::ipv4_address::loopback(), 0));
  ASSERT_TRUE(l);
  const auto at = l->local_address();
  ASSERT_TRUE(at);
  io::http_router<peer> routes;
  ASSERT_TRUE(routes.add("GET", "/users/:id", [](peer &c, const http::path_params &p) -> task {
    co_await co_await c.respond(200, "text/plain", *p.find("id"));
  }));
  ASSERT_TRUE(routes.add("POST", "/echo", [](peer &c, const http::path_params &) -> task {
    reloco::vector<std::byte> body;
    if (auto got = co_await c.read_all(body); !got) {
      co_await result<void>(reloco::unexpected(got.error()));
    }
    co_await co_await c.respond(200, {}, body);
  }));
  ASSERT_TRUE(routes.add("GET", "/none", [](peer &, const http::path_params &) -> task {
    co_await result<void>(reloco::unexpected(error::not_found));
  }));
  ASSERT_TRUE(routes.add("GET", "/pieces", [](peer &c, const http::path_params &) -> task {
    (void)co_await c.begin_response(200);
    for (int i = 0; i < 3; ++i) {
      (void)co_await c.write(string_view("piece ").as_bytes());
    }
    co_await co_await c.finish();
  }));
  typename Reactor::cancel_signal shutdown(r);
  auto serving = io::spawn(r, io::serve_http(r, *l, io::http_server_options{}, routes, shutdown));
  ASSERT_TRUE(serving);
  std::atomic<bool> asked{false};
  std::chrono::steady_clock::time_point began;
  const std::string end = " HTTP/1.1\r\nHost: a\r\nConnection: close\r\n";
  auto ask_all = [&]() noexcept {
    with_threads([&](scoped_threads &clients) {
      for (int i = 0; i < 8; ++i) {
        clients.spawn([&, i]() noexcept {
          const std::string id = std::to_string(i);
          for (int k = 0; k < 10; ++k) {
            EXPECT_EQ(ask(*at, "GET /users/" + id + end + "\r\n"),
                      "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 1\r\nConnection: close\r\n\r\n" +
                          id);
            const std::string body(20'000, static_cast<char>('a' + i));
            EXPECT_EQ(ask(*at, "POST /echo" + end + "Content-Length: 20000\r\n\r\n" + body),
                      "HTTP/1.1 200 OK\r\nContent-Length: 20000\r\nConnection: close\r\n\r\n" + body);
          }
        });
      }
    });
    EXPECT_EQ(ask(*at, "GET /pieces" + end + "\r\n"),
              "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
              "6\r\npiece \r\n6\r\npiece \r\n6\r\npiece \r\n0\r\n\r\n");
    EXPECT_EQ(ask(*at, "GET /none" + end + "\r\n"),
              "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    EXPECT_EQ(ask(*at, "GET /nowhere" + end + "\r\n"),
              "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    EXPECT_EQ(ask(*at, "DELETE /echo" + end + "\r\n"),
              "HTTP/1.1 405 Method Not Allowed\r\nAllow: POST\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    EXPECT_EQ(ask(*at, "HEAD /users/7" + end + "\r\n"),
              "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 1\r\nConnection: close\r\n\r\n");
    // One that is idle does not hold up the shutdown.
    auto idle = net::tcp_stream::connect(*at);
    ASSERT_TRUE(idle);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    began = std::chrono::steady_clock::now();
    if constexpr (io::handlers_cross_threads<Reactor>) {
      shutdown.emit();
    }
  };
  const emit_when<Reactor> stop(r, asked, shutdown);
  if constexpr (!io::handlers_cross_threads<Reactor>) {
    stop.start();
  }
  with_threads([&](scoped_threads &asker) {
    asker.spawn([&]() noexcept {
      ask_all();
      asked.store(true);
    });
    run_on(r, threads);
  });
  EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::seconds(5));
}

TEST(IoHttpServe, Routes) { serves_routes<reactor>(1); }
TEST(IoHttpServe, RoutesOnManyThreads) { serves_routes<shared_reactor>(4); }

#endif // RELOCO_HAS_COROUTINES

} // namespace

#endif // RELOCO_IO_HAS_DEFAULT_PLATFORM && RELOCO_IO_HAS_SOCKETS
