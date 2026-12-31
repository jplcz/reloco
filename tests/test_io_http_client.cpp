// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/http_client.hpp, against servers on threads of their own. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/io/coroutine.hpp>
#include <reloco/io/http_client.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/proxy.hpp>
#include <reloco/lifetime.hpp>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM && RELOCO_IO_HAS_SOCKETS

#include "proxy_server.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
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

std::string str(string_view s) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    return {s.begin(), s.end()};
  }
}
string_view sv(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }

struct answer {
  std::string text;
  bool close{false};
};

/** Answers every request with what @p respond gives for it: head and body as one text. */
template <typename Respond> class server {
public:
  explicit server(Respond respond RELOCO_REQUIRE_STATIC) : state_(std::make_shared<const state>(std::move(respond))) {
    auto l = net::tcp_listener::bind(net::socket_address(net::ipv4_address::loopback(), 0));
    EXPECT_TRUE(l);
    const auto at = l->local_address();
    EXPECT_TRUE(at);
    port = at->port();
    accepts_ = std::thread([st = state_, on = std::move(*l)]() {
      with_threads([&on, &shared = of(st)](scoped_threads &talks) {
        for (;;) {
          auto c = on.accept();
          if (!c || shared.ending) {
            break;
          }
          ++shared.connections;
          talks.spawn([&shared, s = std::move(c->stream)]() noexcept { talk(shared, s); });
        }
      });
    });
  }
  ~server() {
    of(state_).ending = true;
    (void)net::tcp_stream::connect(net::socket_address(net::ipv4_address::loopback(), port));
    accepts_.join();
  }
  server(const server &) = delete;
  server &operator=(const server &) = delete;
  [[nodiscard]] std::string url(const std::string &path) const {
    return "http://127.0.0.1:" + std::to_string(port) + path;
  }

  [[nodiscard]] int connections() const { return of(state_).connections; }

  std::uint16_t port{0};

private:
  /** What the server's threads share with it. */
  struct state {
    explicit state(Respond r) : respond(std::move(r)) {}
    Respond respond;
    mutable std::atomic<int> connections{0};
    mutable std::atomic<bool> ending{false};
  };

  static const state &of(const std::shared_ptr<const state> &p RELOCO_LIFETIMEBOUND) {
    RELOCO_UNSAFE("made by the constructor, and never null") { return *p; }
  }

  static void talk(const state &st, const net::tcp_stream &s) {
    EXPECT_TRUE(s.set_read_timeout(duration::from_millis(100)));
    std::string in;
    reloco::array<std::byte, 4096> buf{};
    while (!st.ending) {
      std::size_t end = in.find("\r\n\r\n");
      if (end != std::string::npos) {
        end += 4;
        const std::size_t length = in.find("Content-Length: ");
        end += length < end ? std::stoul(in.substr(length).substr(16)) : 0;
      }
      if (end != std::string::npos && in.size() >= end) {
        const answer a = st.respond(in.substr(0, end));
        in.erase(0, end);
        if (!s.write_all(sv(a.text).as_bytes()) || a.close) {
          return;
        }
        continue;
      }
      const auto n = s.read(buf);
      if (n && *n == 0) {
        return;
      }
      if (!n && n.error() != error::try_again && n.error() != error::timed_out) {
        return;
      }
      in += n ? str(string_view::from_bytes(buf.as_span().first(*n))) : std::string();
    }
  }

  std::shared_ptr<const state> state_;
  std::thread accepts_{};
};

answer ok(const std::string &body, const std::string &headers = "") {
  return {"HTTP/1.1 200 OK\r\n" + headers + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body};
}
answer redirect(int status, const std::string &to) {
  return {"HTTP/1.1 " + std::to_string(status) + " Go\r\nLocation: " + to + "\r\nContent-Length: 4\r\n\r\ngone"};
}

class IoHttpClientTest : public ::testing::Test {
protected:
  using dialer_type = io::tcp_dialer<reactor>;
  void SetUp() override {
    ASSERT_TRUE(r.open());
    ASSERT_TRUE(pool.start(1));
    options.timeout = duration::from_secs(20);
  }
  result<io::http_response> fetch(const io::http_client<dialer_type> &client, const io::http_request &request) const {
    const test_cell<reloco::optional<result<io::http_response>>> out{};
    io::http_fetch<dialer_type> op(client);
    op.start(request, [&out](result<io::http_response> got) noexcept { out->emplace(std::move(got)); });
    EXPECT_TRUE(op.busy());
    EXPECT_TRUE(r.run());
    EXPECT_FALSE(op.busy());
    return test_moved(*out);
  }
  result<io::http_response> get(const io::http_client<dialer_type> &client, const std::string &url) const {
    io::http_request request;
    request.url = sv(url);
    return fetch(client, request);
  }
  /** The body, or the error's name. */
  static std::string text(const result<io::http_response> &got) {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      return got ? str(got->text()) : std::string(reloco::error_name(got.error()));
    }
  }

  reactor r;
  io::blocking_pool pool;
  dialer_type dialer{r, pool};
  io::http_client_options options{};
};

TEST_F(IoHttpClientTest, FetchesAndReuses) {
  const server s([](const std::string &q) { return ok(q, "X-Answer: 42\r\n"); });
  const io::http_client<dialer_type> client(r, dialer, options);
  const reloco::array<http::header, 1> headers{{{"Accept", "text/plain"}}};
  const std::string url = s.url("?a=b#part");
  io::http_request request;
  request.url = sv(url);
  request.headers = headers.as_span();
  const auto got = fetch(client, request);
  ASSERT_TRUE(got);
  EXPECT_EQ(got->status(), 200U);
  EXPECT_TRUE(got->ok());
  EXPECT_EQ(got->headers().find("x-answer"), string_view("42"));
  EXPECT_EQ(str(got->url()), url);
  EXPECT_EQ(text(got), "GET /?a=b HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(s.port) +
                           "\r\nUser-Agent: reloco\r\nAccept: text/plain\r\n\r\n");
  EXPECT_EQ(client.idle_connections(), 1U);
  EXPECT_TRUE(get(client, s.url("/2")));
  EXPECT_TRUE(get(client, s.url("/3")));
  EXPECT_EQ(s.connections(), 1);

  request.method = "POST";
  request.body = string_view("some data").as_bytes();
  EXPECT_NE(text(fetch(client, request)).find("Content-Length: 9\r\n\r\nsome data"), std::string::npos);
  EXPECT_EQ(s.connections(), 2); // not on one that may just be closing
  EXPECT_EQ(client.idle_connections(), 2U);
  request.repeatable = true;
  EXPECT_TRUE(fetch(client, request));
  EXPECT_EQ(s.connections(), 2);
  client.close_idle();
  EXPECT_EQ(client.idle_connections(), 0U);
}

TEST_F(IoHttpClientTest, ServersThatClose) {
  struct counts {
    std::shared_ptr<std::atomic<int>> n = std::make_shared<std::atomic<int>>(0);
    int next() const {
      RELOCO_UNSAFE("made with it, and never null") { return ++*n; }
    }
  };
  const server s([n = counts{}](const std::string &) {
    answer a = ok(std::to_string(n.next()));
    a.close = true; // without having said so
    return a;
  });
  const io::http_client<dialer_type> client(r, dialer, options);
  EXPECT_EQ(text(get(client, s.url("/"))), "1");
  EXPECT_EQ(text(get(client, s.url("/"))), "2"); // on a new connection, after the old one failed
  EXPECT_EQ(s.connections(), 2);

  const server silent([](const std::string &) { return answer{"", true}; });
  EXPECT_EQ(get(client, silent.url("/")).error(), error::connection_reset);
  EXPECT_EQ(silent.connections(), 1); // no second try on a new one
}

TEST_F(IoHttpClientTest, KindsOfResponses) {
  const server s([](const std::string &q) -> answer {
    if (q.find("/chunked") != std::string::npos) {
      return {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n"};
    }
    if (q.find("/until-closed") != std::string::npos) {
      return {"HTTP/1.1 200 OK\r\n\r\nall of it", true};
    }
    if (q.find("/announced") != std::string::npos) {
      return {"HTTP/1.1 103 Early Hints\r\nLink: x\r\n\r\nHTTP/1.1 204 No Content\r\n\r\n"};
    }
    if (q.find("/cut") != std::string::npos) {
      return {"HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc", true};
    }
    if (q.find("/nonsense") != std::string::npos) {
      return {"what?\r\n\r\n", true};
    }
    if (q.find("HEAD") == 0) {
      return {"HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n"};
    }
    return {"HTTP/1.1 404 Not Found\r\nContent-Length: 2\r\n\r\nno"};
  });
  options.connection.max_body = 9;
  const io::http_client<dialer_type> client(r, dialer, options);
  EXPECT_EQ(text(get(client, s.url("/chunked"))), "abcde");
  EXPECT_EQ(text(get(client, s.url("/until-closed"))), "all of it");
  const auto announced = get(client, s.url("/announced"));
  ASSERT_TRUE(announced);
  EXPECT_EQ(announced->status(), 204U);
  EXPECT_EQ(get(client, s.url("/cut")).error(), error::message_too_large); // 10 are more than 9
  EXPECT_EQ(get(client, s.url("/nonsense")).error(), error::bad_message);
  const auto missing = get(client, s.url("/x"));
  ASSERT_TRUE(missing);
  EXPECT_EQ(missing->status(), 404U);
  EXPECT_FALSE(missing->ok());
  io::http_request head;
  const std::string url = s.url("/y");
  head.method = "HEAD";
  head.url = sv(url);
  EXPECT_EQ(text(fetch(client, head)), "");
  options.connection.max_body = 10;
  const io::http_client<dialer_type> larger(r, dialer, options);
  EXPECT_EQ(get(larger, s.url("/cut")).error(), error::out_of_bounds);
}

TEST_F(IoHttpClientTest, Redirects) {
  const server other([](const std::string &q) { return ok(q); });
  const server s([there = other.url("/there")](const std::string &q) -> answer {
    const std::size_t from = q.find(' ');
    const std::size_t to = q.find(" HTTP");
    if (from == std::string::npos || to == std::string::npos) {
      return ok("");
    }
    const std::string path = q.substr(from + 1, to - from - 1);
    if (path == "/a/1") {
      return redirect(302, "../b?x");
    }
    if (path == "/307") {
      return redirect(307, "/end");
    }
    if (path == "/other") {
      return redirect(301, there);
    }
    if (path == "/loop") {
      return redirect(302, "/loop");
    }
    if (path == "/bad") {
      return redirect(302, "mailto:x");
    }
    return ok(q);
  });
  const io::http_client<dialer_type> client(r, dialer, options);
  const auto first = get(client, s.url("/a/1"));
  EXPECT_EQ(text(first).rfind("GET /b?x HTTP", 0), 0U) << text(first);
  EXPECT_EQ(str(first->url()), s.url("/b?x"));
  EXPECT_EQ(s.connections(), 1);
  EXPECT_EQ(get(client, s.url("/loop")).error(), error::symlink_loop);
  EXPECT_EQ(get(client, s.url("/bad")).error(), error::invalid_argument);

  const reloco::array<http::header, 3> headers{
      {{"Authorization", "secret"}, {"Content-Type", "text/plain"}, {"X-Other", "1"}}};
  const test_cell<std::string> url{s.url("/307")};
  io::http_request post;
  post.method = "POST";
  post.url = sv(*url);
  post.headers = headers.as_span();
  post.body = string_view("data").as_bytes();
  const std::string kept = text(fetch(client, post));
  EXPECT_EQ(kept.rfind("POST /end HTTP", 0), 0U) << kept;
  EXPECT_NE(kept.find("Authorization: secret"), std::string::npos);
  EXPECT_NE(kept.find("\r\n\r\ndata"), std::string::npos);
  *url = s.url("/other");
  post.url = sv(*url);
  const std::string moved = text(fetch(client, post));
  EXPECT_EQ(moved.rfind("GET /there HTTP", 0), 0U) << moved;
  EXPECT_EQ(moved.find("Authorization"), std::string::npos);
  EXPECT_EQ(moved.find("Content-Type"), std::string::npos);
  EXPECT_EQ(moved.find("data"), std::string::npos);
  EXPECT_NE(moved.find("X-Other: 1"), std::string::npos);

  options.max_redirects = 0;
  const io::http_client<dialer_type> stays(r, dialer, options);
  const auto itself = get(stays, s.url("/loop"));
  ASSERT_TRUE(itself);
  EXPECT_EQ(itself->status(), 302U);
  EXPECT_EQ(text(itself), "gone");
}

TEST_F(IoHttpClientTest, WhatCannotBeFetched) {
  const io::http_client<dialer_type> client(r, dialer, options);
  EXPECT_EQ(get(client, "not a url").error(), error::invalid_argument);
  EXPECT_EQ(get(client, "https://127.0.0.1/").error(), error::protocol_not_supported);
  EXPECT_EQ(get(client, "ftp://127.0.0.1/").error(), error::protocol_not_supported);
  std::uint16_t closed = 0;
  {
    closed = server([](const std::string &) { return answer{}; }).port;
  }
  EXPECT_EQ(get(client, "http://127.0.0.1:" + std::to_string(closed) + "/").error(), error::connection_refused);

  const server s([](const std::string &q) { return ok(q); });
  const std::string url = s.url("/");
  io::http_request request;
  request.url = sv(url);
  const reloco::array<http::header, 1> own_length{{{"Content-Length", "5"}}};
  const reloco::array<http::header, 1> split{{{"X", "a\r\nY: b"}}};
  for (const auto &headers : {own_length, split}) {
    request.headers = headers.as_span();
    EXPECT_EQ(fetch(client, request).error(), error::invalid_argument);
  }
}

TEST_F(IoHttpClientTest, TimeLimitAndCancel) {
  const server s([](const std::string &) { return answer{"HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhel"}; });
  options.timeout = duration::from_millis(80);
  const io::http_client<dialer_type> client(r, dialer, options);
  EXPECT_EQ(get(client, s.url("/")).error(), error::timed_out);

  options.timeout = reloco::nullopt;
  const io::http_client<dialer_type> patient(r, dialer, options);
  const test_cell<error> e{};
  io::http_request request;
  const std::string url = s.url("/");
  reactor::cancel_signal stop(r);
  io::http_fetch<dialer_type> op(patient);
  request.url = sv(url);
  const auto note = [&e](result<io::http_response> got) noexcept { *e = got ? error{} : got.error(); };
  op.start(request, note, stop);
  EXPECT_TRUE(r.run_for(duration::from_millis(50)));
  EXPECT_TRUE(op.busy());
  stop.emit();
  EXPECT_TRUE(r.run());
  EXPECT_EQ(*e, error::operation_canceled);
  *e = error{};
  op.start(request, note, stop); // emitted before
  EXPECT_TRUE(r.run());
  EXPECT_EQ(*e, error::operation_canceled);
  {
    io::http_fetch<dialer_type> dropped(patient);
    dropped.start(request, [](result<io::http_response>) noexcept { ADD_FAILURE(); });
    EXPECT_TRUE(r.run_for(duration::from_millis(30)));
  }
  EXPECT_TRUE(r.run());
}

TEST_F(IoHttpClientTest, KeepsOnlySoMany) {
  const server a([](const std::string &q) { return ok(q); });
  const server b([](const std::string &q) { return ok(q); });
  options.max_idle = 1;
  options.idle = duration::from_millis(60);
  const io::http_client<dialer_type> client(r, dialer, options);
  EXPECT_TRUE(get(client, a.url("/")));
  EXPECT_TRUE(get(client, b.url("/")));
  EXPECT_EQ(client.idle_connections(), 1U);
  EXPECT_TRUE(get(client, b.url("/")));
  EXPECT_EQ(b.connections(), 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(80));
  EXPECT_TRUE(get(client, b.url("/")));
  EXPECT_EQ(b.connections(), 2);
}

// ---- through a proxy

/** The body that @p dialer gets, or the error's name. */
template <typename Dialer> std::string through(const reactor &r, const Dialer &dialer, const std::string &url) {
  const io::http_client<Dialer> client(r, dialer);
  io::http_request request;
  request.url = sv(url);
  const test_cell<std::string> out{};
  io::http_fetch<Dialer> op(client);
  op.start(request, [&out](result<io::http_response> got) noexcept {
    *out = got ? str(got->text()) : std::string(string_view(reloco::error_name(got.error())).to_std());
  });
  EXPECT_TRUE(r.run());
  return *out;
}

TEST_F(IoHttpClientTest, ThroughProxies) {
  const server s([](const std::string &q) { return ok(q.substr(0, 8)); });
  const proxy_server open;
  const proxy_server guarded(true);
  net::socks5_proxy socks{"127.0.0.1", open.port};
  EXPECT_EQ(through(r, io::proxy_dialer(dialer, socks), s.url("/abc")), "GET /abc");
  net::http_proxy web{"127.0.0.1", open.port};
  EXPECT_EQ(through(r, io::proxy_dialer(dialer, web), s.url("/abd")), "GET /abd");
  EXPECT_EQ(open.tunnels(), 2);

  socks.port = guarded.port;
  web.port = guarded.port;
  EXPECT_EQ(through(r, io::proxy_dialer(dialer, socks), s.url("/")), "permission_denied");
  EXPECT_EQ(through(r, io::proxy_dialer(dialer, web), s.url("/")), "permission_denied");
  socks.user = "ann";
  socks.password = "PW";
  EXPECT_EQ(through(r, io::proxy_dialer(dialer, socks), s.url("/")), "permission_denied");
  EXPECT_EQ(guarded.tunnels(), 0);
  socks.password = "pw";
  web.authorization = "Basic YW5uOnB3";
  EXPECT_EQ(through(r, io::proxy_dialer(dialer, socks), s.url("/abe")), "GET /abe");
  EXPECT_EQ(through(r, io::proxy_dialer(dialer, web), s.url("/abf")), "GET /abf");

  // One behind the other.
  const io::proxy_dialer first(dialer, web);
  EXPECT_EQ(through(r, io::proxy_dialer(first, net::socks5_proxy{"localhost", open.port}), s.url("/abg")), "GET /abg");
  EXPECT_EQ(guarded.tunnels(), 3);
  EXPECT_EQ(open.tunnels(), 3);
}

TEST_F(IoHttpClientTest, ProxyFailures) {
  const proxy_server p;
  std::uint16_t nobody = 0;
  {
    const auto l = net::tcp_listener::bind(net::socket_address(net::ipv4_address::loopback(), 0));
    ASSERT_TRUE(l);
    const auto at = l->local_address();
    ASSERT_TRUE(at);
    nobody = at->port();
  }
  const std::string url = "http://127.0.0.1:" + std::to_string(nobody) + "/";
  const net::socks5_proxy socks{"127.0.0.1", p.port};
  const net::http_proxy web{"127.0.0.1", p.port};
  EXPECT_EQ(through(r, io::proxy_dialer(dialer, socks), url), "connection_refused");
  EXPECT_EQ(through(r, io::proxy_dialer(dialer, web), url), "connection_refused");
  EXPECT_EQ(through(r, io::proxy_dialer(dialer, web), "https://127.0.0.1/"), "protocol_not_supported");
  EXPECT_EQ(p.tunnels(), 0);
  // No proxy there at all, and one that is an ordinary server.
  EXPECT_EQ(through(r, io::proxy_dialer(dialer, net::socks5_proxy{"127.0.0.1", nobody}), url), "connection_refused");
  const server s([](const std::string &) { return answer{"HTTP/1.1 404 No\r\n\r\n", true}; });
  EXPECT_EQ(through(r, io::proxy_dialer(dialer, net::http_proxy{"127.0.0.1", s.port}), url), "connection_refused");

  // One that says nothing: the time limit of the fetch ends it, and so does dropping it.
  const auto silent = net::tcp_listener::bind(net::socket_address(net::ipv4_address::loopback(), 0));
  ASSERT_TRUE(silent);
  const auto at = silent->local_address();
  ASSERT_TRUE(at);
  const io::proxy_dialer mute(dialer, net::socks5_proxy{"127.0.0.1", at->port()});
  options.timeout = duration::from_millis(50);
  const io::http_client client(r, mute, options);
  io::http_request request;
  request.url = sv(url);
  const test_cell<error> why{};
  io::http_fetch op(client);
  op.start(request, [&why](result<io::http_response> got) noexcept { *why = got ? error{} : got.error(); });
  EXPECT_TRUE(r.run());
  EXPECT_EQ(*why, error::timed_out);
  {
    io::http_fetch dropped(client);
    dropped.start(request, [&why](result<io::http_response>) noexcept { *why = error{}; });
    EXPECT_TRUE(r.run_one());
  }
  EXPECT_TRUE(r.run());
  EXPECT_EQ(*why, error::timed_out);
}

#if RELOCO_HAS_COROUTINES

TEST_F(IoHttpClientTest, OneConnectionInPieces) {
  const server s([](const std::string &q) { return ok(q); });
  const auto to = net::socket_address(net::ipv4_address::loopback(), s.port);
  const auto run = [](const reactor &on, net::socket_address at) -> reloco::local_task<void> {
    auto socket = co_await io::async_tcp_connect(on, at);
    EXPECT_TRUE(socket);
    const io::tcp_transport<reactor> stream(std::move(*socket));
    io::http_client_connection<io::tcp_transport<reactor>> c{io::http_connection_options{}};
    EXPECT_TRUE(c.open(on, stream));
    for (int i = 0; i < 2; ++i) {
      EXPECT_TRUE(co_await c.begin_request("PUT", "a", "/x", {}, 6));
      EXPECT_TRUE(co_await c.write(string_view("abc").as_bytes()));
      EXPECT_TRUE(co_await c.write(string_view("def").as_bytes()));
      EXPECT_TRUE(co_await c.finish());
      EXPECT_FALSE(c.reusable());
      EXPECT_TRUE(co_await c.receive());
      EXPECT_EQ(c.response().status, 200U);
      std::string body;
      for (;;) {
        const auto part = co_await c.read_body();
        EXPECT_TRUE(part);
        if (!part || part->empty()) {
          break;
        }
        body += str(string_view::from_bytes(*part));
      }
      EXPECT_EQ(body, "PUT /x HTTP/1.1\r\nHost: a\r\nContent-Length: 6\r\n\r\nabcdef");
      EXPECT_TRUE(c.reusable());
    }
  };
  ASSERT_TRUE(io::spawn(r, run(r, to)));
  ASSERT_TRUE(r.run());
}

void many_at_once(const io::http_client_options &options, const char *path) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const server s(
        [](const std::string &q) { return q.find(" /moved ") != std::string::npos ? redirect(302, "/") : ok(q); });
    shared_reactor r;
    ASSERT_TRUE(r.open());
    io::blocking_pool pool;
    ASSERT_TRUE(pool.start(2));
    const io::tcp_dialer<shared_reactor> dialer(r, pool);
    const io::http_client<io::tcp_dialer<shared_reactor>> client(r, dialer, options);
    std::atomic<int> fetched{0};
    const std::string url = s.url(path);
    const auto run = [](const io::http_client<io::tcp_dialer<shared_reactor>> &c, const std::string &u,
                        std::atomic<int> &n) -> reloco::task<void> {
      for (int i = 0; i < 25; ++i) {
        io::http_request request;
        request.url = sv(u);
        const auto got = co_await c.fetch(request);
        EXPECT_TRUE(got) << reloco::error_name(got ? error{} : got.error());
        n += got && got->ok() ? 1 : 0;
      }
    };
    for (int i = 0; i < 12; ++i) {
      ASSERT_TRUE(io::spawn(r, run(client, url, fetched)));
    }
    with_threads([&](scoped_threads &threads) {
      for (int i = 0; i < 4; ++i) {
        threads.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
      }
    });
    EXPECT_EQ(fetched, 300);
    if (options.max_idle != 1) {
      EXPECT_LT(s.connections(), 100);
    }
    EXPECT_LE(client.idle_connections(), options.max_idle);
  }
}

TEST(IoHttpClientThreads, ManyAtOnce) { many_at_once({}, "/"); }
// Nearly every fetch closes a connection that another thread has just given back to follow a redirect.
TEST(IoHttpClientThreads, ManyRedirectsKeepingOne) {
  io::http_client_options options;
  options.max_idle = 1;
  many_at_once(options, "/moved");
}

#endif // RELOCO_HAS_COROUTINES

} // namespace

#endif // RELOCO_IO_HAS_DEFAULT_PLATFORM && RELOCO_IO_HAS_SOCKETS
