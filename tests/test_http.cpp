// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// http.hpp: heads, bodies and the writer.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/http.hpp>
#include <reloco/lifetime.hpp>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace http = reloco::http;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using kind = http::body_framing::kind;

string_view sv(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
std::string str(string_view s) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    return std::string(s.begin(), s.end());
  }
}
std::string str(span<const std::byte> b) { return str(string_view::from_bytes(b)); }
template <typename T> error error_of(const result<T> &r) { return r ? error{} : r.error(); }

/** The value of @p r, which has one. */
template <typename T> T get(const result<T> &r) {
  EXPECT_TRUE(r);
  return *r;
}

struct request {
  std::string text;
  reloco::array<http::header, 4> storage{};
  result<http::request_head> head;
  test_pinned pinned{};
  explicit request(std::string t)
      : text(std::move(t)), head(http::parse_request(sv(text).as_bytes(), storage.as_span())) {}
};
struct response {
  std::string text;
  reloco::array<http::header, 4> storage{};
  result<http::response_head> head;
  test_pinned pinned{};
  explicit response(std::string t)
      : text(std::move(t)), head(http::parse_response(sv(text).as_bytes(), storage.as_span())) {}
};
error request_error(const std::string &text) { return error_of(request(text).head); }
error response_error(const std::string &text) { return error_of(response(text).head); }

TEST(HttpTest, FindsHeads) {
  const std::string text = "\r\n\r\nGET / HTTP/1.1\r\nHost: a\r\n\r\nbody\r\n\r\n";
  const auto all = sv(text).as_bytes();
  const std::size_t end = text.find("body");
  for (std::size_t n = 0; n <= text.size(); ++n) {
    for (std::size_t searched = 0; searched <= n && searched < end; ++searched) {
      const auto at = http::find_head(all.first(n), searched);
      ASSERT_EQ(at.has_value(), n >= end) << n << " " << searched;
      if (at.has_value()) {
        EXPECT_EQ(at->begin, 4U);
        EXPECT_EQ(at->begin + at->size, end);
      }
    }
  }
  EXPECT_FALSE(http::find_head(string_view("GET / HTTP/1.1\n\n").as_bytes()).has_value());
  EXPECT_FALSE(http::find_head(string_view("\r\n\r\n\r\n").as_bytes()).has_value());
}

TEST(HttpTest, Requests) {
  const request r(
      "POST /a?b=c%20d HTTP/1.1\r\nHost:example.com\r\nX-Empty:\r\naccept: \t x, y \t\r\nAccept: z\r\n\r\n");
  ASSERT_TRUE(r.head);
  EXPECT_EQ(str(r.head->method), "POST");
  EXPECT_EQ(str(r.head->target), "/a?b=c%20d");
  EXPECT_EQ(r.head->version, http::version::http_1_1);
  const http::header_list &h = r.head->headers;
  EXPECT_EQ(h.size(), 4U);
  EXPECT_EQ(str(*h.find("HOST")), "example.com");
  EXPECT_EQ(str(*h.find("accept")), "x, y");
  EXPECT_EQ(str(*h.find("x-empty")), "");
  EXPECT_FALSE(h.find("x").has_value());
  EXPECT_EQ(h.count("Accept"), 2U);
  EXPECT_TRUE(h.has_token("accept", "Y") && h.has_token("accept", "z") && !h.has_token("accept", "x, y"));
  EXPECT_TRUE(request("GET / HTTP/1.0\r\n\r\n").head);

  const std::string host = "Host: a\r\n";
  EXPECT_EQ(request_error("GET / HTTP/1.1\r\n" + host + "a: 1\r\nb: 2\r\nc: 3\r\nd: 4\r\n\r\n"),
            error::capacity_exceeded);
  EXPECT_EQ(request_error("GET / HTTP/2.0\r\n" + host + "\r\n"), error::protocol_not_supported);
  for (const std::string &bad : {std::string("GET / HTTP/1.1\r\n\r\n"),
                                 "GET / HTTP/1.1\r\n" + host + host + "\r\n",
                                 "GET / HTTP/1.1\r\n" + host,
                                 "GET / HTTP/1.1\r\n" + host + "\r\nmore",
                                 "GET  / HTTP/1.1\r\n" + host + "\r\n",
                                 "GET / HTTP/1.1 \r\n" + host + "\r\n",
                                 "GET / http/1.1\r\n" + host + "\r\n",
                                 "GET /\r\n" + host + "\r\n",
                                 " GET / HTTP/1.1\r\n" + host + "\r\n",
                                 "G@T / HTTP/1.1\r\n" + host + "\r\n",
                                 "GET /\x80 HTTP/1.1\r\n" + host + "\r\n",
                                 "GET / HTTP/1.1\n" + host + "\r\n",
                                 "GET / HTTP/1.1\r\n" + host + "a : 1\r\n\r\n",
                                 "GET / HTTP/1.1\r\n" + host + " a: 1\r\n\r\n",
                                 "GET / HTTP/1.1\r\n" + host + "a: 1\r\n 2\r\n\r\n",
                                 "GET / HTTP/1.1\r\n" + host + ": 1\r\n\r\n",
                                 "GET / HTTP/1.1\r\n" + host + "a\r\n\r\n",
                                 "GET / HTTP/1.1\r\n" + host + "a: 1\n\r\n",
                                 "GET / HTTP/1.1\r\n" + host + "a: 1\r2\r\n\r\n",
                                 "GET / HTTP/1.1\r\n" + host + "a: 1" + std::string(1, '\0') + "\r\n\r\n"}) {
    EXPECT_EQ(request_error(bad), error::bad_message) << bad;
  }
}

TEST(HttpTest, Responses) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const response r("HTTP/1.1 404 Not Found\r\nServer: x\r\n\r\n");
    ASSERT_TRUE(r.head);
    EXPECT_EQ(r.head->status, 404U);
    EXPECT_EQ(str(r.head->reason), "Not Found");
    EXPECT_EQ(get(response("HTTP/1.0 200\r\n\r\n").head).status, 200U);
    EXPECT_EQ(str(get(response("HTTP/1.0 200 \r\n\r\n").head).reason), "");
    for (const char *bad : {"HTTP/1.1 20 OK\r\n\r\n", "HTTP/1.1 2000 OK\r\n\r\n", "HTTP/1.1 099 OK\r\n\r\n",
                            "HTTP/1.1  200 OK\r\n\r\n", "HTTP/1.1\r\n\r\n", "\r\n\r\n", "HTTP/1.1 2x0 OK\r\n\r\n"}) {
      EXPECT_EQ(response_error(bad), error::bad_message) << bad;
    }
  }
}

TEST(HttpTest, Framing) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto of = [](const std::string &headers, const char *version = "1.1") {
      const request r("POST / HTTP/" + std::string(version) + "\r\nHost: a\r\n" + headers + "\r\n");
      EXPECT_TRUE(r.head);
      return http::framing_of(*r.head);
    };
    EXPECT_TRUE(get(of("")).how == kind::sized && get(of("")).size == 0);
    EXPECT_EQ(get(of("content-length: 18446744073709551615\r\n")).size, ~std::uint64_t{0});
    EXPECT_EQ(get(of("Transfer-Encoding: Chunked\r\n")).how, kind::chunked);
    EXPECT_EQ(error_of(of("Transfer-Encoding: gzip, chunked\r\n")), error::unsupported_operation);
    EXPECT_EQ(error_of(of("Transfer-Encoding: gzip\r\n")), error::unsupported_operation);
    for (const char *bad :
         {"Content-Length: 18446744073709551616\r\n", "Content-Length: \r\n", "Content-Length: +1\r\n",
          "Content-Length: 1, 1\r\n", "Content-Length: 1\r\nContent-Length: 1\r\n", "Content-Length: 0x1\r\n",
          "Transfer-Encoding: chunked\r\nContent-Length: 1\r\n", "Transfer-Encoding:\r\n"}) {
      EXPECT_EQ(error_of(of(bad)), error::bad_message) << bad;
    }
    EXPECT_EQ(error_of(of("Transfer-Encoding: chunked\r\n", "1.0")), error::bad_message);

    const auto answer = [](const std::string &status, const std::string &headers, const char *method) {
      const response r("HTTP/1.1 " + status + " x\r\n" + headers + "\r\n");
      return get(http::framing_of(*r.head, method));
    };
    EXPECT_EQ(answer("200", "", "GET").how, kind::until_closed);
    EXPECT_EQ(answer("200", "Content-Length: 5\r\n", "GET").size, 5U);
    EXPECT_EQ(answer("200", "Content-Length: 5\r\n", "HEAD").size, 0U);
    EXPECT_EQ(answer("304", "Content-Length: 5\r\n", "GET").size, 0U);
    EXPECT_EQ(answer("204", "", "GET").how, kind::sized);
    EXPECT_EQ(answer("200", "", "CONNECT").how, kind::sized);
    EXPECT_EQ(answer("404", "", "CONNECT").how, kind::until_closed);

    const auto alive = [](const char *version, const std::string &headers) {
      const request r("GET / HTTP/" + std::string(version) + "\r\nHost: a\r\n" + headers + "\r\n");
      return http::keeps_alive(r.head->version, r.head->headers);
    };
    EXPECT_TRUE(alive("1.1", "") && alive("1.0", "Connection: Keep-Alive\r\n"));
    EXPECT_FALSE(alive("1.0", "") || alive("1.1", "Connection: x, close\r\n"));
    EXPECT_TRUE(http::expects_continue(get(request("PUT / HTTP/1.1\r\nHost: a\r\nExpect: 100-Continue\r\n\r\n").head)));
  }
}

struct decoded {
  std::string body;
  std::size_t used{0};
  bool ended{false};
  error e{};
};
/** Gives the decoder @p piece bytes at a time. */
decoded decode(http::body_framing how, const std::string &in, std::size_t piece, bool closed = false) {
  http::body_decoder d(how);
  decoded out;
  while (!out.ended) {
    const auto rest = sv(in).as_bytes().subspan(out.used);
    const auto now = rest.first(std::min(piece, rest.size()));
    const auto part = d.next(now, closed && rest.empty());
    if (!part) {
      out.e = part.error();
      break;
    }
    EXPECT_LE(part->consumed, now.size());
    EXPECT_TRUE(!part->data.empty() || part->ended || part->consumed == now.size());
    out.body += str(part->data);
    out.used += part->consumed;
    out.ended = part->ended;
    EXPECT_EQ(d.ended() && !out.ended, d.ended() && !part->data.empty());
    if (rest.empty() && !out.ended) {
      break;
    }
  }
  return out;
}

TEST(HttpTest, Bodies) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const std::string chunks = "5\r\nhello\r\n00A ;x=\"y\"\r\n, chunked \r\n1\r\n!\r\n0\r\nTrailer: 1\r\nB: 2\r\n\r\n";
    for (std::size_t piece = 1; piece < 80; ++piece) {
      const decoded d = decode({kind::chunked, 0}, chunks + "next", piece);
      EXPECT_EQ(d.e, error{});
      EXPECT_EQ(d.body, "hello, chunked !") << piece;
      EXPECT_TRUE(d.ended);
      EXPECT_EQ(d.used, chunks.size());
      const decoded s = decode({kind::sized, 6}, "abcdefgh", piece);
      EXPECT_TRUE(s.ended && s.body == "abcdef" && s.used == 6);
      const decoded c = decode({kind::until_closed, 0}, "abcdefgh", piece, true);
      EXPECT_TRUE(c.ended && c.body == "abcdefgh");
    }
    EXPECT_TRUE(decode({}, "x", 1).ended);
    EXPECT_FALSE(decode({kind::sized, 9}, "abc", 2).ended);
    EXPECT_EQ(decode({kind::sized, 9}, "abc", 2, true).e, error::out_of_bounds);
    EXPECT_EQ(decode({kind::chunked, 0}, chunks.substr(0, chunks.size() - 1), 7, true).e, error::out_of_bounds);
    for (const char *bad : {"\r\n", "g\r\n", "-1\r\n", " 1\r\na\r\n", "1\na", "1\r\nab\r\n", "1\r\na\n", "1 2\r\n",
                            "10000000000000000\r\n", "0\r\n\n", "0\r\na\nb\r\n", "0x1\r\n", "1;\n"}) {
      EXPECT_EQ(decode({kind::chunked, 0}, bad, 100).e, error::bad_message) << bad;
    }
    const std::string much(http::body_decoder::max_ignored + 2, '0'); // the first digit is not ignored
    EXPECT_EQ(decode({kind::chunked, 0}, much, 1000).e, error::message_too_large);
    EXPECT_EQ(decode({kind::chunked, 0}, "1;" + much, 1000).e, error::message_too_large);
    EXPECT_EQ(decode({kind::chunked, 0}, "0\r\na:" + much, 1000).e, error::message_too_large);
  }
}

TEST(HttpTest, Writes) {
  reloco::array<std::byte, 256> out{};
  http::head_writer w(out.as_span());
  w.response(200).header("Content-Length", std::uint64_t{0}).header("X", "a b");
  EXPECT_EQ(str(get(w.finish())), "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nX: a b\r\n\r\n");
  http::head_writer q(out.as_span());
  q.request("GET", "/x", http::version::http_1_0).header("N", ~std::uint64_t{0});
  EXPECT_EQ(str(get(q.finish())), "GET /x HTTP/1.0\r\nN: 18446744073709551615\r\n\r\n");
  EXPECT_EQ(error_of(q.finish()), error::invalid_state);

  auto failure = [&out](auto fn, std::size_t room = 256) {
    http::head_writer bad(out.as_span().first(room));
    fn(bad);
    return error_of(bad.finish());
  };
  EXPECT_EQ(failure([](auto &b) { b.response(200).header("X", "a\r\nY: b"); }), error::invalid_argument);
  EXPECT_EQ(failure([](auto &b) { b.response(200).header("X:", "a"); }), error::invalid_argument);
  EXPECT_EQ(failure([](auto &b) { b.request("GET", "/ HTTP/1.1\r\n"); }), error::invalid_argument);
  EXPECT_EQ(failure([](auto &b) { b.request("GET", ""); }), error::invalid_argument);
  EXPECT_EQ(failure([](auto &b) { b.response(99); }), error::invalid_argument);
  EXPECT_EQ(failure([](auto &) {}), error::invalid_state);
  EXPECT_EQ(failure([](auto &b) { b.header("X", "a"); }), error::invalid_state);
  EXPECT_EQ(failure([](auto &b) { b.response(200).response(200); }), error::invalid_state);
  EXPECT_EQ(failure([](auto &b) { b.response(200); }, 18), error::capacity_exceeded);
  EXPECT_EQ(failure([](auto &b) { b.response(200); }, 19), error{});

  EXPECT_EQ(str(http::chunk_header(0x1aF).text()), "1af\r\n");
  EXPECT_EQ(str(http::chunk_header(0).text()), "0\r\n");
  EXPECT_EQ(str(http::chunk_header(~std::uint64_t{0}).text()), "ffffffffffffffff\r\n");
}

} // namespace
