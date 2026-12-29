// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/net/proxy.hpp>

#include <algorithm>
#include <initializer_list>
#include <string>
#include <vector>

namespace {

namespace net = reloco::net;
using reloco::error;
using reloco::span;
using reloco::string_view;

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}

/** What went on: all that was sent, with a '|' for each wait, and how it ended. The proxy says @p answers, of which
 * each wait takes at most @p step bytes. */
template <typename Handshake>
std::string talk(Handshake &ask, const std::string &answers, std::size_t step, std::size_t &used) {
  std::string out;
  std::size_t received = 0;
  used = 0;
  bool waiting = false;
  for (int rounds = 0; rounds < 100000; ++rounds) {
    const auto next = ask.next(received);
    if (!next) {
      return out + "!" + reloco::error_name(next.error());
    }
    received = 0;
    if (next->what == net::proxy_action::ready) {
      return out + ".";
    }
    if (next->what == net::proxy_action::send) {
      out += str(string_view::from_bytes(next->bytes));
      waiting = false;
      continue;
    }
    out += std::string(waiting ? 0 : 1, '|');
    waiting = true;
    received = std::min({step, next->bytes.size(), answers.size() - used});
    const std::string part = answers.substr(used, received);
    next->bytes.first(received).copy_from(string_view(part).as_bytes());
    used += received;
  }
  return "endless";
}

struct outcome {
  std::string text;
  std::size_t used{0};
};
template <typename Proxy>
outcome ask(const Proxy &proxy, string_view host, std::uint16_t port, const std::string &answers,
            std::size_t step = 1000, std::size_t memory = 600) {
  std::vector<std::byte> room(memory);
  typename Proxy::handshake h(span<std::byte>(room.data(), room.size()), proxy, host, port);
  outcome out;
  out.text = talk(h, answers, step, out.used);
  return out;
}
std::string bytes(std::initializer_list<unsigned> all) {
  std::string out;
  for (const unsigned b : all) {
    out += static_cast<char>(b);
  }
  return out;
}

TEST(Proxy, Socks5) {
  const net::socks5_proxy open{};
  const std::string greeting = bytes({5, 1, 0}) + "|";
  const std::string ipv4_reply = bytes({5, 0, 0, 1, 1, 2, 3, 4, 5, 6});
  for (const std::size_t step : {std::size_t{1}, std::size_t{3}, std::size_t{100}}) {
    // By name; what follows the answer is left alone.
    const outcome o = ask(open, "a.example", 443, bytes({5, 0}) + ipv4_reply + "SSH-2.0", step);
    EXPECT_EQ(o.text, greeting + bytes({5, 1, 0, 3, 9}) + "a.example" + bytes({1, 0xBB}) + "|.");
    EXPECT_EQ(o.used, 12U);
    EXPECT_EQ(ask(open, "10.0.0.7", 80, bytes({5, 0, 5, 0, 0, 3, 2}) + "ab" + bytes({0, 1}), step).text,
              greeting + bytes({5, 1, 0, 1, 10, 0, 0, 7, 0, 80}) + "|.");
    EXPECT_EQ(ask(open, "[::1]", 80, bytes({5, 0, 5, 0, 0, 4}) + std::string(18, 'x'), step).text,
              greeting + bytes({5, 1, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 80}) + "|.");
  }
  net::socks5_proxy login{};
  login.user = "ann";
  login.password = "pw";
  EXPECT_EQ(ask(login, "h", 1, bytes({5, 2, 1, 0}) + ipv4_reply).text,
            bytes({5, 2, 0, 2}) + "|" + bytes({1, 3}) + "ann" + bytes({2}) + "pw|" + bytes({5, 1, 0, 3, 1}) + "h" +
                bytes({0, 1}) + "|.");
  EXPECT_EQ(ask(login, "h", 1, bytes({5, 0}) + ipv4_reply).text,
            bytes({5, 2, 0, 2}) + "|" + bytes({5, 1, 0, 3, 1}) + "h" + bytes({0, 1}) + "|.");
}

TEST(Proxy, Socks5Refusals) {
  const auto end = [](const net::socks5_proxy &p, const std::string &answers, std::size_t memory = 600,
                      const std::string &host = "h") {
    const std::string t = ask(p, string_view(host), 1, answers, 1000, memory).text;
    return t.substr(t.find('!'));
  };
  const net::socks5_proxy open{};
  net::socks5_proxy login{};
  login.user = "ann";
  EXPECT_EQ(end(open, ""), "!connection_reset");
  EXPECT_EQ(end(open, bytes({5})), "!connection_reset");
  EXPECT_EQ(end(open, "HTTP/1.1 400"), "!protocol_error");
  EXPECT_EQ(end(open, bytes({5, 2})), "!protocol_error"); // which was not offered
  EXPECT_EQ(end(open, bytes({5, 0xFF})), "!permission_denied");
  EXPECT_EQ(end(login, bytes({5, 2, 1, 1})), "!permission_denied");
  EXPECT_EQ(end(login, bytes({5, 2, 5, 0})), "!protocol_error");
  const auto reply = [](unsigned code) { return bytes({5, 0, 5, code, 0, 1, 0}); };
  EXPECT_EQ(end(open, reply(1)), "!io_error");
  EXPECT_EQ(end(open, reply(2)), "!permission_denied");
  EXPECT_EQ(end(open, reply(3)), "!network_unreachable");
  EXPECT_EQ(end(open, reply(4)), "!host_unreachable");
  EXPECT_EQ(end(open, reply(5)), "!connection_refused");
  EXPECT_EQ(end(open, bytes({5, 0, 5, 0, 0, 2, 0})), "!protocol_error");
  EXPECT_EQ(end(open, "", 600, std::string(256, 'a')), "!invalid_argument");
  EXPECT_EQ(end(open, "", 600, ""), "!invalid_argument");
  EXPECT_EQ(end(open, "", 2), "!capacity_exceeded");
  EXPECT_EQ(end(open, bytes({5, 0}), 7), "!capacity_exceeded");
}

TEST(Proxy, HttpTunnel) {
  net::http_proxy proxy{};
  const std::string head = "HTTP/1.1 200 Connection established\r\nVia: \r\n x\r\r\n\r\n";
  for (const std::size_t step : {std::size_t{1}, std::size_t{2}, std::size_t{100}}) {
    const outcome o = ask(proxy, "a.example", 443, head + "SSH-2.0", step);
    EXPECT_EQ(o.text, "CONNECT a.example:443 HTTP/1.1\r\nHost: a.example:443\r\n\r\n|.");
    EXPECT_EQ(o.used, head.size());
  }
  proxy.authorization = "Basic YTpi";
  EXPECT_EQ(ask(proxy, "::1", 8, "HTTP/1.0 204 \r\n\r\n").text,
            "CONNECT [::1]:8 HTTP/1.1\r\nHost: [::1]:8\r\nProxy-Authorization: Basic YTpi\r\n\r\n|.");
  const auto end = [](const std::string &answers, const std::string &host = "h", std::size_t memory = 600) {
    const std::string t = ask(net::http_proxy{}, string_view(host), 1, answers, 1000, memory).text;
    return t.substr(t.find('!'));
  };
  EXPECT_EQ(end("HTTP/1.1 407 No\r\n\r\n"), "!permission_denied");
  EXPECT_EQ(end("HTTP/1.1 502 No\r\n\r\n"), "!connection_refused");
  EXPECT_EQ(end("HTTP/1.1 504 No\r\n\r\n"), "!timed_out");
  EXPECT_EQ(end("HTTP/1.1 200 OK\r\n"), "!connection_reset");
  EXPECT_EQ(end("HTTP/2 200\r\n\r\n"), "!protocol_error");
  EXPECT_EQ(end("SSH-2.0"), "!protocol_error");
  EXPECT_EQ(end("HTTP/1.1 200 " + std::string(20000, 'a')), "!message_too_large");
  EXPECT_EQ(end("", "a b"), "!invalid_argument");
  EXPECT_EQ(end("", "a\r\nX: y"), "!invalid_argument");
  EXPECT_EQ(end("", ""), "!invalid_argument");
  EXPECT_EQ(end("", "h", 30), "!capacity_exceeded");
}

} // namespace
