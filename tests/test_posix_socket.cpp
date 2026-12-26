// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/posix/filesystem.hpp>
#include <reloco/posix/pipe.hpp>
#include <reloco/posix/shared_memory.hpp>
#include <reloco/posix/socket.hpp>

#include <cstddef>
#include <string>
#include <utility>

#if RELOCO_HAS_POSIX_OS

namespace {

using namespace reloco::posix;
using reloco::error;

// The value of a result that must have one.
template <typename T> T must(reloco::result<T> r) {
  EXPECT_TRUE(r);
  return std::move(*r);
}

template <std::size_t N> reloco::span<const std::byte> bytes_of(const char (&text RELOCO_LIFETIMEBOUND)[N]) {
  return reloco::span<const char>(text).first(N - 1).as_bytes();
}

std::string text_of(reloco::span<const std::byte> bytes) {
  std::string text;
  for (const std::byte b : bytes) {
    text.push_back(static_cast<char>(b));
  }
  return text;
}

TEST(PosixAddress, ParsesAndFormats) {
  const auto v4 = ipv4_address::parse("192.0.2.1");
  ASSERT_TRUE(v4);
  EXPECT_EQ(*v4, ipv4_address(192, 0, 2, 1));
  EXPECT_EQ(must(v4->try_to_string()), "192.0.2.1");
  const auto v6 = ipv6_address::parse("2001:db8:0::1");
  ASSERT_TRUE(v6);
  EXPECT_EQ(must(v6->try_to_string()), "2001:db8::1");

  const auto a = socket_address::parse("127.0.0.1:80");
  ASSERT_TRUE(a);
  EXPECT_EQ(*a, socket_address(ipv4_address::loopback(), 80));
  const auto b = socket_address::parse("[::1]:65535");
  ASSERT_TRUE(b);
  EXPECT_EQ(*b, socket_address(ipv6_address::loopback(), 65535));
  EXPECT_NE(*a, *b);
  EXPECT_FALSE(b->ipv4());

  for (const char *bad :
       {"", ":", "127.0.0.1", "127.0.0.1:", "127.0.0.1:65536", "::1:80", "[::1]", "[]:1", "[::1:80", "1.2.3:4",
        "[127.0.0.1]:1", "1111:2222:3333:4444:5555:6666:7777:8888:9999:aaaa:bbbb:cccc:1"}) {
    EXPECT_FALSE(socket_address::parse(bad)) << bad;
  }
  EXPECT_FALSE(ipv4_address::parse(reloco::string_view("1.2.3.4\0x", 9)));
}

void talk_over_tcp(const socket_address &address) {
  auto listener = tcp_listener::bind(address);
  ASSERT_TRUE(listener);
  const auto at = listener->local_address();
  ASSERT_TRUE(at);
  EXPECT_NE(at->port(), 0);
  auto client = tcp_stream::connect(*at);
  ASSERT_TRUE(client);
  auto accepted = listener->accept();
  ASSERT_TRUE(accepted);
  EXPECT_EQ(accepted->peer, must(client->local_address()));
  EXPECT_EQ(must(client->peer_address()), *at);
  EXPECT_NE(::fcntl(accepted->stream.borrow().as_raw(), F_GETFD) & FD_CLOEXEC, 0);
  EXPECT_NE(::fcntl(client->borrow().as_raw(), F_GETFD) & FD_CLOEXEC, 0);

  EXPECT_TRUE(client->set_nodelay(true));
  ASSERT_TRUE(client->write_all(bytes_of("hello")));
  ASSERT_TRUE(client->shutdown(shutdown_mode::write));
  reloco::array<std::byte, 5> got{};
  ASSERT_TRUE(accepted->stream.read_exact(got.as_span()));
  EXPECT_EQ(text_of(got.as_span()), "hello");
  EXPECT_EQ(must(accepted->stream.read(got.as_span())), 0U);
  EXPECT_EQ(accepted->stream.read_exact(got.as_span()).error(), error::out_of_range);
}

TEST(PosixTcp, ConnectsOverIpv4) { talk_over_tcp(socket_address(ipv4_address::loopback(), 0)); }

TEST(PosixTcp, ConnectsOverIpv6) {
  if (!tcp_listener::bind(socket_address(ipv6_address::loopback(), 0))) {
    GTEST_SKIP() << "no IPv6 here";
  }
  talk_over_tcp(socket_address(ipv6_address::loopback(), 0));
}

TEST(PosixTcp, ReportsFailures) {
  auto listener = tcp_listener::bind(socket_address(ipv4_address::loopback(), 0));
  ASSERT_TRUE(listener);
  const auto at = listener->local_address();
  ASSERT_TRUE(at);
  EXPECT_EQ(tcp_listener::bind(*at).error(), error::address_in_use);
  ASSERT_TRUE(listener->set_nonblocking(true));
  EXPECT_EQ(listener->accept().error(), error::try_again);
  {
    const auto closed = std::move(*listener).into_fd();
  }
  EXPECT_EQ(tcp_stream::connect(*at).error(), error::connection_refused);
}

TEST(PosixUdp, TellsWhoSent) {
  auto a = udp_socket::bind(socket_address(ipv4_address::loopback(), 0));
  auto b = udp_socket::bind(socket_address(ipv4_address::loopback(), 0));
  ASSERT_TRUE(a);
  ASSERT_TRUE(b);
  ASSERT_TRUE(a->send_to(bytes_of("datagram"), must(b->local_address())));
  reloco::array<std::byte, 4> got{};
  const auto received = b->receive_from(got.as_span());
  ASSERT_TRUE(received);
  EXPECT_EQ(received->size, 4U); // the rest is lost
  EXPECT_EQ(received->sender, must(a->local_address()));
  EXPECT_EQ(text_of(got.as_span()), "data");

  EXPECT_EQ(b->set_read_timeout(reloco::duration()).error(), error::invalid_argument);
  ASSERT_TRUE(b->set_read_timeout(reloco::duration::from_nanos(1))); // rounded up, not to "forever"
  EXPECT_EQ(b->receive_from(got.as_span()).error(), error::try_again);
  EXPECT_TRUE(b->set_read_timeout(reloco::duration::max()));
  EXPECT_TRUE(b->set_read_timeout(reloco::nullopt));
}

TEST(PosixUnix, ConnectsByPath) {
  const std::string path = ::testing::TempDir() + "reloco_" + std::to_string(::getpid()) + ".sock";
  auto listener = unix_listener::bind(path);
  ASSERT_TRUE(listener);
  EXPECT_EQ(unix_listener::bind(path).error(), error::address_in_use);
  auto client = unix_stream::connect(path);
  ASSERT_TRUE(client);
  auto server = listener->accept();
  ASSERT_TRUE(server);
  ASSERT_TRUE(server->write_all(bytes_of("ok")));
  reloco::array<std::byte, 2> got{};
  ASSERT_TRUE(client->read_exact(got.as_span()));
  EXPECT_EQ(text_of(got.as_span()), "ok");
  auto file = reloco::string::try_create(path);
  ASSERT_TRUE(file);
  EXPECT_TRUE(remove_file(*file));
  EXPECT_EQ(unix_stream::connect(path).error(), error::not_found);
  const std::string too_long(200, 'x');
  EXPECT_EQ(unix_stream::connect(too_long).error(), error::name_too_long);
}

TEST(PosixUnix, PassesDescriptors) {
  auto pair = unix_stream::make_pair();
  auto pipe = make_pipe();
  ASSERT_TRUE(pair);
  ASSERT_TRUE(pipe);
  {
    const reloco::array<reloco::c_fd, 2> fds{{pipe->reader.borrow(), pipe->writer.borrow()}};
    ASSERT_TRUE(pair->first.write_all_with_fds(bytes_of("two"), fds.as_span()));
    EXPECT_EQ(pair->first.write_all_with_fds({}, fds.as_span()).error(), error::invalid_argument);
  }
  ASSERT_TRUE(pipe->reader.close());
  ASSERT_TRUE(pipe->writer.close());

  reloco::array<std::byte, 8> got{};
  auto message = pair->second.read_with_fds(got.as_span());
  ASSERT_TRUE(message);
  EXPECT_EQ(message->size, 3U);
  EXPECT_FALSE(message->fds_lost);
  ASSERT_EQ(message->fds.size(), 2U);
  EXPECT_NE(::fcntl(message->fds[0].borrow().as_raw(), F_GETFD) & FD_CLOEXEC, 0);
  ASSERT_TRUE(message->fds[1].borrow().write_all("via copy"));
  EXPECT_EQ(must(message->fds[0].borrow().read(got.as_span())), 8U);
  EXPECT_EQ(text_of(got.as_span()), "via copy");

  ASSERT_TRUE(pair->first.write_all(bytes_of("plain")));
  const auto plain = pair->second.read_with_fds(got.as_span());
  ASSERT_TRUE(plain);
  EXPECT_EQ(plain->size, 5U);
  EXPECT_TRUE(plain->fds.empty());
}

TEST(PosixUnix, PassesAsManyDescriptorsAsItSays) {
  auto pair = unix_stream::make_pair();
  ASSERT_TRUE(pair);
  reloco::vector<reloco::c_fd> fds;
  for (std::size_t i = 0; i < unix_stream::max_fds; ++i) {
    ASSERT_TRUE(fds.try_push_back(pair->first.borrow()));
  }
  ASSERT_TRUE(pair->first.write_all_with_fds(bytes_of("x"), fds));
  reloco::array<std::byte, 1> got{};
  const auto message = pair->second.read_with_fds(got.as_span());
  ASSERT_TRUE(message);
  EXPECT_EQ(message->fds.size(), unix_stream::max_fds);
  EXPECT_FALSE(message->fds_lost);
  ASSERT_TRUE(fds.try_push_back(pair->first.borrow()));
  EXPECT_EQ(pair->first.write_all_with_fds(bytes_of("x"), fds).error(), error::capacity_exceeded);
}

#if RELOCO_HAS_SEALED_MEMORY
TEST(PosixUnix, SharesSealedMemory) {
  auto pair = unix_stream::make_pair();
  ASSERT_TRUE(pair);
  {
    auto file = create_memory_file(must(reloco::string::try_create("shared")), 6);
    ASSERT_TRUE(file);
    ASSERT_TRUE(file->borrow().write_all("sealed"));
    const auto sealed = sealed_memory::seal(std::move(*file));
    ASSERT_TRUE(sealed);
    const reloco::array<reloco::c_fd, 1> fds{{sealed->borrow()}};
    ASSERT_TRUE(pair->first.write_all_with_fds(bytes_of("m"), fds.as_span()));
  }
  reloco::array<std::byte, 1> got{};
  auto message = pair->second.read_with_fds(got.as_span());
  ASSERT_TRUE(message);
  ASSERT_EQ(message->fds.size(), 1U);
  auto fd = message->fds.pop();
  ASSERT_TRUE(fd);
  const auto received = sealed_memory::from_fd(std::move(*fd));
  ASSERT_TRUE(received);
  const auto map = received->map();
  ASSERT_TRUE(map);
  EXPECT_EQ(text_of(map->as_span()), "sealed");
}
#endif

TEST(PosixResolve, FindsAddressesAndConnects) {
  const auto numeric = resolve(must(reloco::string::try_create("127.0.0.1")), 80);
  ASSERT_TRUE(numeric);
  ASSERT_EQ(numeric->size(), 1U);
  EXPECT_EQ((*numeric)[0], socket_address(ipv4_address::loopback(), 80));
  EXPECT_EQ(resolve(must(reloco::string::try_create("")), 1).error(), error::invalid_argument);

  auto listener = tcp_listener::bind(socket_address(ipv4_address::loopback(), 0));
  ASSERT_TRUE(listener);
  const auto at = must(listener->local_address());
  const auto host = must(reloco::string::try_create("localhost")); // may give ::1 first, where nobody listens
  EXPECT_TRUE(tcp_stream::connect(host, at.port()));
}

TEST(PosixUnix, WritingToAClosedPeerIsAnError) {
  auto pair = unix_stream::make_pair();
  ASSERT_TRUE(pair);
  {
    const auto closed = std::move(pair->second).into_fd();
  }
  EXPECT_EQ(pair->first.write(bytes_of("x")).error(), error::broken_pipe); // and no SIGPIPE
}

TEST(PosixSocketTest, ConnectsWithoutWaiting) {
  auto listener = tcp_listener::bind(socket_address(ipv4_address::loopback(), 0));
  ASSERT_TRUE(listener);
  const auto at = listener->local_address();
  ASSERT_TRUE(at);
  auto stream = tcp_stream::start_connect(*at);
  ASSERT_TRUE(stream);
  ASSERT_TRUE(listener->accept());
  EXPECT_TRUE(stream->take_error());
  reloco::array<std::byte, 1> buf{};
  auto n = stream->read(buf); // closed by the listener's side, or not seen yet: it does not block either way
  EXPECT_TRUE(n ? *n == 0 : n.error() == error::try_again);
}

} // namespace

#endif // RELOCO_HAS_POSIX_OS
