// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// A proxy on threads of its own, for the tests: SOCKS5 and HTTP CONNECT on one port, to servers on this computer.

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/net/socket.hpp>

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <utility>

namespace net = reloco::net;

class proxy_server {
public:
  /** With a @p password, only "ann" may use it: "Basic YW5uOnB3" is "ann:pw". */
  explicit proxy_server(bool password = false) : state_(std::make_shared<const state>()) {
    auto l = net::tcp_listener::bind(net::socket_address(net::ipv4_address::loopback(), 0));
    EXPECT_TRUE(l);
    const auto at = l->local_address();
    EXPECT_TRUE(at);
    port = at->port();
    accepts_ = std::thread([st = state_, password, on = std::move(*l)]() {
      with_threads([&on, password, &shared = of(st)](scoped_threads &talks) {
        for (;;) {
          auto c = on.accept();
          if (!c || shared.ending) {
            break;
          }
          ++shared.connections;
          talks.spawn([&shared, password, s = std::move(c->stream)]() noexcept { talk(shared, s, password); });
        }
      });
    });
  }
  ~proxy_server() {
    of(state_).ending = true;
    (void)net::tcp_stream::connect(net::socket_address(net::ipv4_address::loopback(), port));
    accepts_.join();
  }
  proxy_server(const proxy_server &) = delete;
  proxy_server &operator=(const proxy_server &) = delete;

  [[nodiscard]] int connections() const { return of(state_).connections; }
  /** How many it connected to where they wanted. */
  [[nodiscard]] int tunnels() const { return of(state_).tunnels; }

  std::uint16_t port{0};

private:
  struct state {
    mutable std::atomic<int> connections{0};
    mutable std::atomic<int> tunnels{0};
    mutable std::atomic<bool> ending{false};
  };
  static const state &of(const std::shared_ptr<const state> &p RELOCO_LIFETIMEBOUND) {
    RELOCO_UNSAFE("made by the constructor, and never null") { return *p; }
  }

  /** Reads some more; false at the end. */
  static bool more(const state &st, const net::tcp_stream &s, std::string &in) {
    reloco::array<std::byte, 2048> buf{};
    while (!st.ending) {
      const auto n = s.read(buf);
      if (n) {
        for (const std::byte b : buf.as_span().first(*n)) {
          in += std::to_integer<char>(b);
        }
        return *n != 0;
      }
      if (n.error() != reloco::error::try_again && n.error() != reloco::error::timed_out) {
        return false;
      }
    }
    return false;
  }
  static bool say(const net::tcp_stream &s, const std::string &text) {
    return s.write_all(reloco::string_view(text).as_bytes()).has_value();
  }
  static unsigned at(const std::string &s, std::size_t i) { return static_cast<unsigned char>(s.at(i)); }

  static void talk(const state &st, const net::tcp_stream &s, bool password) {
    EXPECT_TRUE(s.set_read_timeout(reloco::duration::from_millis(100)));
    std::string in;
    unsigned target = 0;
    std::string yes;
    std::string no;
    while (in.size() < 3) {
      if (!more(st, s, in)) {
        return;
      }
    }
    if (at(in, 0) == 5) {
      const std::string method(1, password ? '\x02' : '\0');
      if (in.find(method, 2) == std::string::npos) {
        (void)say(s, "\x05\xFF");
        return;
      }
      in.clear();
      (void)say(s, "\x05" + method);
      const std::string right = "\x01\x03"
                                "ann"
                                "\x02"
                                "pw";
      if (password) {
        while (in.size() < right.size()) {
          if (!more(st, s, in)) {
            return;
          }
        }
        const bool good = in == right;
        in.clear();
        (void)say(s, std::string("\x01") + (good ? std::string(1, '\0') : std::string("\x01")));
        if (!good) {
          return;
        }
      }
      std::size_t size = 5;
      while (in.size() < size) {
        if (!more(st, s, in)) {
          return;
        }
        size = in.size() < 5 ? 5 : at(in, 3) == 1 ? 10 : 7 + at(in, 4);
      }
      target = at(in, size - 2) << 8U | at(in, size - 1);
      const std::string rest = std::string("\0\x01", 2) + std::string(6, '\0');
      yes = std::string("\x05\0", 2) + rest;
      no = "\x05\x05" + rest;
    } else {
      while (in.find("\r\n\r\n") == std::string::npos) {
        if (!more(st, s, in)) {
          return;
        }
      }
      if (password && in.find("\r\nProxy-Authorization: Basic YW5uOnB3\r\n") == std::string::npos) {
        (void)say(s, "HTTP/1.1 407 Who are you\r\nProxy-Authenticate: Basic realm=\"x\"\r\n\r\n");
        return;
      }
      const std::string line = in.substr(0, in.find(" HTTP/1.1"));
      target = static_cast<unsigned>(std::stoul(line.substr(line.rfind(':')).substr(1)));
      yes = "HTTP/1.1 200 Go on\r\nVia: test\r\n\r\n";
      no = "HTTP/1.1 502 It is not there\r\n\r\n";
    }
    const auto there = net::tcp_stream::connect(
        net::socket_address(net::ipv4_address::loopback(), static_cast<std::uint16_t>(target)));
    if (!there) {
      (void)say(s, no);
      return;
    }
    EXPECT_TRUE(there->set_read_timeout(reloco::duration::from_millis(100)));
    ++st.tunnels;
    (void)say(s, yes);
    with_threads([&](scoped_threads &threads) {
      threads.spawn([&st, &s, &to = *there]() noexcept { pass(st, s, to); });
      threads.spawn([&st, &s, &from = *there]() noexcept { pass(st, from, s); });
    });
  }
  static void pass(const state &st, const net::tcp_stream &from, const net::tcp_stream &to) {
    std::string part;
    while (more(st, from, part) && say(to, part)) {
      part.clear();
    }
    (void)to.shutdown(net::shutdown_mode::write);
  }

  std::shared_ptr<const state> state_;
  std::thread accepts_{};
};
