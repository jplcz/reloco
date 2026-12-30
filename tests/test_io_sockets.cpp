// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// sockets.hpp, on the platform's default reactor. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/io/buffered.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/sockets.hpp>

#if RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if RELOCO_IO_HAS_POSIX
#include <poll.h>
#endif

namespace {

using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
namespace io = reloco::io;
namespace net = reloco::net;
using net::socket_address;
using reactor = io::reactor;
using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;

template <typename T> error error_of(const result<T> &v) noexcept { return v ? error{} : v.error(); }

socket_address loopback(std::uint16_t port = 0) { return socket_address(net::ipv4_address::loopback(), port); }

template <typename Socket> socket_address where(const Socket &s) {
  auto a = s.local_address();
  EXPECT_TRUE(a);
  return *a;
}
socket_address peer_of(const net::tcp_stream &s) {
  auto a = s.peer_address();
  EXPECT_TRUE(a);
  return *a;
}
net::tcp_listener listener(int backlog = 128) {
  auto l = io::tcp_listen(loopback(), backlog);
  EXPECT_TRUE(l);
  return std::move(*l);
}
/** An address of this machine where nothing listens. */
socket_address refusing() { return where(listener()); }

template <typename... A> reloco::vector<socket_address> list(const A &...a) {
  reloco::vector<socket_address> v;
  EXPECT_TRUE((v.try_push_back(a).has_value() && ...));
  return v;
}

class IoSocketsTest : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  reactor r;
};

TEST_F(IoSocketsTest, AcceptAndConnect) {
  const auto l = listener();
  const test_cell<reloco::optional<net::tcp_connection>> in{};
  const test_cell<reloco::optional<net::tcp_stream>> out{};
  io::tcp_accept_operation<reactor> accept(r);
  io::tcp_connect_operation<reactor> connect(r);
  io::async_accept(accept, l, [&in](result<net::tcp_connection> c) noexcept {
    ASSERT_TRUE(c);
    in->emplace(std::move(*c));
  });
  io::async_tcp_connect(connect, where(l), [&out](result<net::tcp_stream> s) noexcept {
    ASSERT_TRUE(s);
    out->emplace(std::move(*s));
  });
  ASSERT_TRUE(r.run());
  ASSERT_TRUE(in->has_value() && out->has_value());
  EXPECT_EQ((*in)->peer, where(**out));

  // Both are ready for more operations on the same reactor, whatever used their descriptors before.
  reloco::array<std::byte, 4> buf{};
  EXPECT_EQ(error_of((*in)->stream.read(buf)), error::try_again);
  io::write_operation<reactor> write(r);
  const test_cell<std::size_t> got{0};
  io::read_operation<reactor> read(r);
  io::async_read(read, (*in)->stream, buf, [&got](result<std::size_t> n) noexcept { *got = n ? *n : 99; });
  io::async_write(write, **out, string_view("ping").as_bytes(), [](result<std::size_t> n) noexcept { EXPECT_TRUE(n); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*got, 4U);
}

TEST_F(IoSocketsTest, ConnectIsRefusedOrCancelled) {
  const test_cell<error> e{};
  io::tcp_connect_operation<reactor> connect(r);
  auto on_end = [&e](result<net::tcp_stream> s) noexcept { *e = error_of(s); };
  io::async_tcp_connect(connect, refusing(), on_end);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::connection_refused);
  const auto l = listener();
  reactor::cancel_signal stop(r);
  io::tcp_accept_operation<reactor> accept(r);
  io::async_accept(accept, l, [&e](result<net::tcp_connection> c) noexcept { *e = error_of(c); }, stop);
  stop.emit();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::operation_canceled);
}

TEST_F(IoSocketsTest, Datagrams) {
  const auto a = io::udp_bind(loopback());
  const auto b = io::udp_bind(loopback());
  ASSERT_TRUE(a && b);
  const test_cell<reloco::optional<socket_address>> from{};
  const test_cell<std::size_t> size{0};
  reloco::array<std::byte, 16> buf{};
  io::receive_from_operation<reactor> receive(r);
  io::send_to_operation<reactor> send(r);
  io::async_receive_from(receive, *b, buf, [&](result<net::udp_socket::datagram> d) noexcept {
    ASSERT_TRUE(d);
    *size = d->size;
    *from = d->sender;
  });
  ASSERT_TRUE(r.poll());
  io::async_send_to(send, *a, string_view("hello").as_bytes(), where(*b),
                    [](result<std::size_t> n) noexcept { EXPECT_TRUE(n); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*size, 5U);
  EXPECT_EQ(*from, where(*a));
}

TEST_F(IoSocketsTest, ManyDatagrams) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto a = io::udp_bind(loopback());
    const auto b = io::udp_bind(loopback());
    ASSERT_TRUE(a && b);
    const test_cell<result<std::size_t>> got{std::size_t{0}};
    const test_cell<reloco::array<reloco::array<std::byte, 4>, 20>> room{};
    const test_cell<std::vector<net::incoming_datagram>> in(room->size());
    io::receive_many_operation<reactor> receive(r);
    std::vector<net::outgoing_datagram> out;
    for (std::size_t i = 0; i < room->size(); ++i) {
      (*in)[i].buffer = (*room)[i].as_span();
      out.push_back({string_view("abc").as_bytes().first(i % 4), where(*b)});
    }
    io::async_receive_many(receive, *b, {in->data(), in->size()}, [&](result<std::size_t> n) noexcept { *got = n; });
    ASSERT_TRUE(r.poll());
    EXPECT_EQ(**got, 0U);
    const auto sent = a->send_many({out.data(), 18});
    ASSERT_TRUE(sent);
    ASSERT_EQ(*sent, 18U);
    std::size_t n = 0;
    for (;;) {
      ASSERT_TRUE(r.run());
      ASSERT_TRUE(*got);
      ASSERT_GE(**got, 1U);
      for (std::size_t i = n; i - n < **got; ++i) {
        EXPECT_EQ((*in)[i].size, i % 4);
        EXPECT_EQ((*in)[i].sender, where(*a));
      }
      n += **got;
      if (n >= 18) {
        break;
      }
      io::async_receive_many(receive, *b, {in->data() + n, in->size() - n},
                             [&](result<std::size_t> m) noexcept { *got = m; });
    }
    EXPECT_EQ(n, 18U);
  }
}

TEST_F(IoSocketsTest, ConnectsToAHost) {
  io::blocking_pool pool;
  ASSERT_TRUE(pool.start(1));
  const auto l = listener();
  const test_cell<io::host_connector<reactor>> c(r, pool);
  reactor::cancel_signal stop(r);
  const test_cell<bool> connected{false};
  const test_cell<error> e{};
  const auto on_end = [&](result<net::tcp_stream> s) noexcept {
    *connected = s.has_value();
    *e = s ? error{} : s.error();
  };
  const auto go = [&](reloco::string_view host, std::uint16_t port) {
    auto name = reloco::string::try_create(host);
    ASSERT_TRUE(name);
    c->start(std::move(*name), port, on_end, stop);
    EXPECT_TRUE(c->busy());
  };
  go("localhost", where(l).port());
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(*connected);
  EXPECT_FALSE(c->busy());
  go("127.0.0.1", refusing().port());
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::connection_refused);
  go("", 1);
  ASSERT_TRUE(r.run());
  EXPECT_FALSE(*connected);
  go("127.0.0.1", where(l).port());
  c->cancel();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::operation_canceled);
  stop.emit(); // before it starts
  go("127.0.0.1", where(l).port());
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::operation_canceled);
}

TEST_F(IoSocketsTest, Resolves) {
  io::blocking_pool pool;
  ASSERT_TRUE(pool.start(1));
  const test_cell<io::resolve_operation<reactor>> op(r, pool);
  auto host = reloco::string::try_create("127.0.0.1");
  const test_cell bad(reloco::string::try_create(""));
  ASSERT_TRUE(host && *bad);
  const test_cell<std::vector<socket_address>> got{};
  const test_cell<error> e{};
  op->start(std::move(*host), 80, [&](result<reloco::vector<socket_address>> v) noexcept {
    ASSERT_TRUE(v);
    got->assign(v->begin(), v->end());
    op->start(test_moved(*bad), 80, [&e](result<reloco::vector<socket_address>> w) noexcept { *e = error_of(w); });
  });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*got, (std::vector<socket_address>{loopback(80)}));
  EXPECT_EQ(*e, error::invalid_argument);
}

TEST_F(IoSocketsTest, ConnectorGoesOnToAnAddressThatWorks) {
  const auto l = listener();
  const test_cell<std::vector<error>> ends{};
  const test_cell<reloco::optional<socket_address>> peer{};
  io::tcp_connector<reactor> connector(r);
  connector.start(list(refusing(), refusing(), where(l)), [&](result<net::tcp_stream> s) noexcept {
    ASSERT_TRUE(s);
    *peer = peer_of(*s);
  });
  EXPECT_TRUE(connector.busy());
  ASSERT_TRUE(r.run());
  EXPECT_FALSE(connector.busy());
  EXPECT_EQ(*peer, where(l));

  auto on_end = [&ends](result<net::tcp_stream> s) noexcept { ends->push_back(error_of(s)); };
  connector.start(list(refusing(), refusing()), on_end);
  ASSERT_TRUE(r.run());
  connector.start(list(), on_end);
  ASSERT_TRUE(r.run());
  connector.start(list(where(l)), on_end);
  connector.cancel();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*ends, (std::vector<error>{error::connection_refused, error::invalid_argument, error::operation_canceled}));
}

#if RELOCO_IO_HAS_POSIX
/** A server whose queue is full, so that connecting to it gets no answer. */
class silent_server {
public:
  silent_server() : listener_(listener(0)) {
    for (int i = 0; i < 8; ++i) {
      auto s = net::tcp_stream::start_connect(where(listener_));
      if (!s) {
        return;
      }
      pollfd p{s->borrow().as_raw(), POLLOUT, 0};
      waiting_.push_back(std::move(*s));
      RELOCO_UNSAFE("test code: one pollfd") {
        if (::poll(&p, 1, 100) == 0) {
          silent_ = true;
          return;
        }
      }
    }
  }
  [[nodiscard]] bool silent() const { return silent_; }
  [[nodiscard]] socket_address address() const { return where(listener_); }

private:
  net::tcp_listener listener_;
  std::vector<net::tcp_stream> waiting_;
  bool silent_{false};
};

TEST_F(IoSocketsTest, ConnectorDoesNotWaitForASilentAddress) {
  const silent_server mute;
  if (!mute.silent()) {
    GTEST_SKIP() << "this system answers although the queue is full";
  }
  const auto l = listener();
  const test_cell<error> e{};
  const test_cell<reloco::optional<socket_address>> peer{};
  reactor::cancel_signal stop(r);
  io::tcp_connector<reactor> connector(r);
  const auto began = std::chrono::steady_clock::now();
  connector.start(list(mute.address(), where(l)), [&](result<net::tcp_stream> s) noexcept {
    ASSERT_TRUE(s);
    *peer = peer_of(*s);
  });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*peer, where(l));
  EXPECT_GE(std::chrono::steady_clock::now() - began, std::chrono::milliseconds(240));

  connector.start(list(mute.address()), [&e](result<net::tcp_stream> s) noexcept { *e = error_of(s); }, stop);
  ASSERT_TRUE(r.poll());
  stop.emit();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, error::operation_canceled);

  { // destroyed while it connects
    io::tcp_connector<reactor> dropped(r);
    dropped.start(list(mute.address()), [](result<net::tcp_stream>) noexcept { ADD_FAILURE(); });
    ASSERT_TRUE(r.poll());
  }
  ASSERT_TRUE(r.run());
}

TEST_F(IoSocketsTest, ConnectorTellsTheErrorOfTheLastAddress) {
  reloco::optional<silent_server> mute;
  if (!mute.emplace().silent()) {
    GTEST_SKIP() << "this system answers although the queue is full";
  }
  const socket_address nobody(net::ipv4_address(255, 255, 255, 255), 80); // no TCP to all
  const error unreachable = error_of(net::tcp_stream::connect(nobody));
  ASSERT_NE(unreachable, error{});
  ASSERT_NE(unreachable, error::connection_refused);
  const test_cell<error> e{};
  io::tcp_connector<reactor> connector(r);
  connector.start(list(mute->address(), nobody), [&e](result<net::tcp_stream> s) noexcept { *e = error_of(s); });
  // The second address has failed by now; the first refuses when it is asked again.
  ASSERT_TRUE(r.run_for(reloco::duration::from_millis(400)));
  ASSERT_TRUE(connector.busy());
  mute.reset();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*e, unreachable);
}

#endif // RELOCO_IO_HAS_POSIX: Windows refuses instead when the queue is full

// The handler destroys its connector, while other threads run the reactor.
TEST(IoSocketsThreadsTest, ConnectorsOnManyThreads) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    shared_reactor r;
    ASSERT_TRUE(r.open());
    const auto l = listener();
    constexpr int count = 60;
    std::atomic<int> connected{0};
    std::atomic<int> failed{0};
    for (int i = 0; i < count; ++i) {
      const test_doomed slot(std::make_unique<io::tcp_connector<shared_reactor>>(r));
      auto to = i % 3 == 0 ? list(refusing(), refusing()) : list(refusing(), where(l), where(l));
      slot->start(std::move(to), [slot, &connected, &failed](result<net::tcp_stream> s) noexcept {
        ++(s ? connected : failed);
        slot.destroy();
      });
      if (i % 7 == 0) {
        slot->cancel();
      }
    }
    with_threads([&](scoped_threads &threads) {
      for (int i = 0; i < 4; ++i) {
        threads.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
      }
    });
    EXPECT_EQ(connected + failed, count);
    EXPECT_GE(connected.load(), 30);
  }
}

#if RELOCO_HAS_COROUTINES

reloco::task<void> serve_one(const reactor &r, const net::tcp_listener &l) {
  auto peer = co_await io::async_accept(r, l);
  EXPECT_TRUE(peer);
  auto in = io::read_buffer::try_create(64);
  EXPECT_TRUE(in);
  auto line = co_await io::async_read_line(r, peer->stream, *in);
  EXPECT_TRUE(line && line->has_value());
  EXPECT_TRUE(co_await io::async_write(r, peer->stream, (**line).as_bytes()));
}

reloco::task<void> ask(const reactor &r, const io::blocking_pool &pool, reloco::string host, std::uint16_t port,
                       std::string &answer) {
  auto addresses = co_await io::resolve(r, pool, std::move(host), port);
  EXPECT_TRUE(addresses);
  auto server = co_await io::connect_any(r, std::move(*addresses));
  EXPECT_TRUE(server);
  EXPECT_TRUE(co_await io::async_write(r, *server, string_view("question\n").as_bytes()));
  reloco::array<std::byte, 32> buf{};
  auto n = co_await io::async_read(r, *server, buf);
  EXPECT_TRUE(n);
  const auto text = string_view::from_bytes(span<const std::byte>(buf).first(*n));
  RELOCO_UNSAFE("both iterators are of text") { answer.assign(text.begin(), text.end()); }
}

TEST_F(IoSocketsTest, Coroutines) {
  io::blocking_pool pool;
  ASSERT_TRUE(pool.start(1));
  const auto l = listener();
  auto host = reloco::string::try_create("127.0.0.1");
  ASSERT_TRUE(host);
  std::string answer;
  ASSERT_TRUE(io::spawn(r, serve_one(r, l)));
  ASSERT_TRUE(io::spawn(r, ask(r, pool, std::move(*host), where(l).port(), answer)));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(answer, "question");
}

#endif // RELOCO_HAS_COROUTINES

} // namespace

#endif // RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM
