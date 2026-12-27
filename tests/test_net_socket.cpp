// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// net/socket.hpp: the blocking sockets, the same on every system.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/lifetime.hpp>
#include <reloco/net/socket.hpp>

#if RELOCO_HAS_SOCKETS

#include <reloco/array.hpp>

#include <chrono>
#include <thread>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
using reloco::string_view;
namespace net = reloco::net;

template <typename T> T must(reloco::result<T> r) {
  EXPECT_TRUE(r) << (r ? "" : reloco::error_name(r.error()));
  return std::move(*r);
}
string_view text_of(span<const std::byte> b RELOCO_LIFETIMEBOUND) { return string_view::from_bytes(b); }

void talk(const net::socket_address &at) {
  const auto l = must(net::tcp_listener::bind(at));
  const auto address = must(l.local_address());
  EXPECT_NE(address.port(), 0);
  const auto out = must(net::tcp_stream::connect(address));
  const auto in = must(l.accept());
  EXPECT_EQ(in.peer, must(out.local_address()));
  EXPECT_EQ(must(out.peer_address()), address);
  EXPECT_TRUE(out.set_nodelay(true));
  EXPECT_TRUE(out.write_all(string_view("hello").as_bytes()));
  EXPECT_TRUE(out.shutdown(net::shutdown_mode::write));
  reloco::array<std::byte, 8> buf{};
  EXPECT_TRUE(in.stream.read_exact(buf.as_span().first(5)));
  EXPECT_EQ(text_of(buf.as_span().first(5)), "hello");
  EXPECT_EQ(must(in.stream.read(buf)), 0U);
  EXPECT_TRUE(in.stream.write_all(string_view("bye").as_bytes())); // the other direction is still open
  EXPECT_EQ(must(out.read(buf)), 3U);
}

TEST(NetSocket, Tcp) {
  talk(net::socket_address(net::ipv4_address::loopback(), 0));
  if (net::tcp_listener::bind(net::socket_address(net::ipv6_address::loopback(), 0))) {
    talk(net::socket_address(net::ipv6_address::loopback(), 0));
  }
}

TEST(NetSocket, RefusedAndTaken) {
  net::socket_address gone(net::ipv4_address::loopback(), 0);
  {
    const auto l = must(net::tcp_listener::bind(gone));
    gone = must(l.local_address());
    const auto second = net::tcp_listener::bind(gone);
    ASSERT_FALSE(second);
    EXPECT_EQ(second.error(), error::address_in_use);
  }
  const auto s = net::tcp_stream::connect(gone);
  ASSERT_FALSE(s);
  EXPECT_EQ(s.error(), error::connection_refused);
}

TEST(NetSocket, NonblockingAndTimeouts) {
  const auto l = must(net::tcp_listener::bind(net::socket_address(net::ipv4_address::loopback(), 0)));
  const auto out = must(net::tcp_stream::connect(must(l.local_address())));
  const auto in = must(l.accept());
  reloco::array<std::byte, 8> buf{};
  EXPECT_TRUE(in.stream.set_nonblocking(true));
  EXPECT_EQ(in.stream.read(buf).error(), error::try_again);
  EXPECT_TRUE(in.stream.set_nonblocking(false));
  EXPECT_TRUE(in.stream.set_read_timeout(reloco::duration::from_millis(50)));
  const auto began = std::chrono::steady_clock::now();
  EXPECT_FALSE(in.stream.read(buf));
  EXPECT_GE(std::chrono::steady_clock::now() - began, std::chrono::milliseconds(30));
  EXPECT_TRUE(in.stream.set_read_timeout(reloco::nullopt));
  EXPECT_TRUE(l.set_nonblocking(true));
  const auto none = l.accept();
  ASSERT_FALSE(none);
  EXPECT_EQ(none.error(), error::try_again);
}

TEST(NetSocket, Datagrams) {
  const auto a = must(net::udp_socket::bind(net::socket_address(net::ipv4_address::loopback(), 0)));
  const auto b = must(net::udp_socket::bind(net::socket_address(net::ipv4_address::loopback(), 0)));
  const auto to = must(b.local_address());
  EXPECT_EQ(must(a.send_to(string_view("longer than that").as_bytes(), to)), 16U);
  EXPECT_EQ(must(a.send_to(span<const std::byte>(), to)), 0U);
  EXPECT_EQ(must(a.send_to(string_view("abc").as_bytes(), to)), 3U);
  reloco::array<std::byte, 6> buf{};
  const auto cut = must(b.receive_from(buf)); // the rest of a datagram that does not fit is lost
  EXPECT_EQ(cut.size, 6U);
  EXPECT_EQ(cut.sender, must(a.local_address()));
  EXPECT_EQ(text_of(buf), "longer");
  EXPECT_EQ(must(b.receive_from(buf)).size, 0U);
  EXPECT_EQ(must(b.receive_from(buf)).size, 3U);
}

TEST(NetSocket, ManyDatagrams) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    for (const net::socket_address &any : {net::socket_address(net::ipv4_address::loopback(), 0),
                                           net::socket_address(net::ipv6_address::loopback(), 0)}) {
      auto maybe = net::udp_socket::bind(any);
      if (!maybe && any.is_ipv6()) {
        continue; // no IPv6 here
      }
      const auto a = must(std::move(maybe));
      const auto b = must(net::udp_socket::bind(any));
      const auto to = must(b.local_address());
      const test_cell<reloco::array<reloco::array<std::byte, 1>, 40>> text{};
      std::vector<net::outgoing_datagram> out;
      for (std::size_t i = 0; i < text->size(); ++i) {
        (*text)[i][0] = static_cast<std::byte>(i);
        out.push_back({(*text)[i].as_span(), to});
      }
      EXPECT_EQ(must(a.send_many({out.data(), out.size()})), 40U);
      EXPECT_EQ(must(a.send_many({})), 0U);
      reloco::array<reloco::array<std::byte, 4>, 50> room{};
      std::vector<net::incoming_datagram> in(room.size());
      std::size_t next = 0;
      for (auto &one : room) {
        in[next++].buffer = one.as_span();
      }
      EXPECT_EQ(must(b.receive_many({})), 0U);
      EXPECT_EQ(must(b.receive_many({in.data(), 3})), 3U);
      std::size_t n = 3;
      while (n < 40) { // loopback delivers at once, but nothing promises it
        n += must(b.receive_many({in.data() + n, in.size() - n}));
      }
      EXPECT_EQ(n, 40U);
      for (std::size_t i = 0; i < n; ++i) {
        ASSERT_EQ(in[i].size, 1U);
        EXPECT_EQ(in[i].bytes()[0], static_cast<std::byte>(i));
        EXPECT_EQ(in[i].sender, must(a.local_address()));
      }
      EXPECT_TRUE(b.set_nonblocking(true));
      EXPECT_EQ(b.receive_many({in.data(), in.size()}).error(), error::try_again);
    }
  }
}

TEST(NetSocket, SendManyTellsTheFirstError) {
  const auto a = must(net::udp_socket::bind(net::socket_address(net::ipv4_address::loopback(), 0)));
  const auto to = must(a.local_address());
  const std::vector<std::byte> huge(70'000);
  const reloco::array<net::outgoing_datagram, 2> all{
      {{string_view("x").as_bytes(), to}, {{huge.data(), huge.size()}, to}}};
  EXPECT_EQ(must(a.send_many(all)), 1U);
  EXPECT_EQ(a.send_many(all.as_span().subspan(1)).error(), error::message_too_large);
}

TEST(NetSocket, Multicast) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const net::ipv4_address group(239, 255, 77, 7);
    const auto loopback = net::ipv4_address::loopback();
    const auto a = must(net::udp_socket::bind_shared(net::socket_address(net::ipv4_address::any(), 0)));
    const net::socket_address port(net::ipv4_address::any(), must(a.local_address()).port());
    const auto b = must(net::udp_socket::bind_shared(port)); // both listen at one port
    EXPECT_EQ(net::udp_socket::bind(port).error(), error::address_in_use);
    ASSERT_TRUE(a.join_group(group, loopback));
    ASSERT_TRUE(b.join_group(group, loopback));
    const auto sender = must(net::udp_socket::bind(net::socket_address(loopback, 0)));
    EXPECT_TRUE(sender.set_multicast_interface(loopback));
    EXPECT_TRUE(sender.set_multicast_loop(true));
    EXPECT_TRUE(sender.set_multicast_hops(0)); // not beyond this machine
    EXPECT_TRUE(sender.set_broadcast(true));
    const net::socket_address to(group, port.port());
    EXPECT_EQ(must(sender.send_to(string_view("all").as_bytes(), to)), 3U);
    reloco::array<std::byte, 8> buf{};
    for (const auto *s : {&a, &b}) {
      EXPECT_TRUE(s->set_read_timeout(reloco::duration::from_secs(5)));
      EXPECT_EQ(must(s->receive_from(buf)).size, 3U);
    }
    EXPECT_TRUE(a.leave_group(group, loopback));
    EXPECT_FALSE(a.leave_group(group, loopback)); // not a member any more
    EXPECT_FALSE(a.join_group(loopback));         // not a group
  }
}

TEST(NetSocket, MulticastIpv6) {
  const auto s = net::udp_socket::bind(net::socket_address(net::ipv6_address::loopback(), 0));
  if (!s) {
    GTEST_SKIP() << "no IPv6 here";
  }
  EXPECT_TRUE(s->set_multicast_loop(false));
  EXPECT_TRUE(s->set_multicast_hops(3));
  EXPECT_FALSE(s->join_group(net::ipv6_address::loopback())); // not a group
}

TEST(NetSocket, Resolves) {
  auto host = must(reloco::string::try_create("127.0.0.1"));
  const auto all = must(net::resolve(host, 80));
  ASSERT_EQ(all.size(), 1U);
  EXPECT_EQ(all[0], net::socket_address(net::ipv4_address::loopback(), 80));
}

} // namespace

#endif // RELOCO_HAS_SOCKETS
