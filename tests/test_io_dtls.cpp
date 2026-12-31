// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/dtls.hpp with each library that RELOCO_TEST_TLS_* names, and every pair of them; and CoAP over it. Built as C++17
// and as C++20.

#include "run_ready.hpp"
#include "test_cell.hpp"

#include "reactor_threads.hpp"
#include "tls_test_certificates.hpp"

#include <gtest/gtest.h>

#include <reloco/io/coap.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/dtls.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/random.hpp>
#if defined(RELOCO_TEST_TLS_OPENSSL)
#include <reloco/io/dtls_openssl.hpp>
#endif
#if defined(RELOCO_TEST_TLS_MBEDTLS)
#include <reloco/io/dtls_mbedtls.hpp>
#endif

#include <atomic>
#include <list>
#include <string>
#include <utility>
#include <vector>

#if RELOCO_IO_HAS_DEFAULT_PLATFORM && RELOCO_IO_HAS_SOCKETS &&                                                         \
    (defined(RELOCO_TEST_TLS_OPENSSL) || defined(RELOCO_TEST_TLS_MBEDTLS))

namespace io_dtls_tests {

namespace coap = reloco::coap;
namespace io = reloco::io;
namespace net = reloco::net;
using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using reactor = io::reactor;
using shared_reactor = io::basic_reactor<io::default_platform, io::multi_threaded>;

const std::string key = "0123456789abcdef";
const std::string other_key = "fedcba9876543210";
span<const std::byte> bytes(const std::string &s RELOCO_LIFETIMEBOUND) {
  return string_view(s.data(), s.size()).as_bytes();
}
std::string text(span<const std::byte> s) {
  std::string t;
  for (const std::byte b : s) {
    t += static_cast<char>(b);
  }
  return t;
}
std::string text(const io::tls_text &t) { return text(t.view().as_bytes()); }

#if defined(RELOCO_TEST_TLS_OPENSSL)
struct with_openssl {
  using tls = io::openssl_dtls;
  /** Sends again after 20 ms, not a second. */
  static void hurry(tls &t) {
    RELOCO_UNSAFE("the functions are called with a session of the context") {
      ::SSL_CTX_set_info_callback(t.native(), [](const ::SSL *ssl, int where, int) noexcept {
        if (where == SSL_CB_HANDSHAKE_START) {
          ::DTLS_set_timer_cb(const_cast<::SSL *>(ssl), [](::SSL *, unsigned was) noexcept -> unsigned {
            return was == 0 ? 20000 : was < 160000 ? 2 * was : was;
          });
        }
      });
    }
  }
};
#endif
#if defined(RELOCO_TEST_TLS_MBEDTLS)
struct with_mbedtls {
  using tls = io::mbedtls_dtls;
  static void hurry(tls &t) {
    RELOCO_UNSAFE("no session has been made") { ::mbedtls_ssl_conf_handshake_timeout(t.native(), 20, 60000); }
  }
};
#endif

template <typename Client, typename Server> struct pair_of {
  using client = Client;
  using server = Server;
};

template <typename T> T take(result<T> r) {
  EXPECT_TRUE(r) << static_cast<int>(r ? error{} : r.error());
  if (!r) {
    std::abort(); // nothing works without it
  }
  return std::move(*r);
}
net::udp_socket udp() { return take(io::udp_bind({net::ipv4_address::loopback(), 0})); }
net::socket_address address(const net::udp_socket &s) { return take(s.local_address()); }

/** How often, and how, something ended. */
struct outcome {
  int ends{0};
  error end{};
  std::string got{};
};
struct message {
  std::string text{};
  net::socket_address from{net::ipv4_address::any(), 0};
};

/** Keeps receiving. */
template <typename Socket> class inbox {
public:
  inbox(const reactor &r RELOCO_LIFETIMEBOUND, const Socket &s RELOCO_LIFETIMEBOUND) : s_(s), op_(r) { next(); }
  inbox(const inbox &) = delete;
  inbox &operator=(const inbox &) = delete;
  [[nodiscard]] std::size_t size() const { return got_->size(); }
  [[nodiscard]] message last() const { return got_->empty() ? message{} : got_->at(got_->size() - 1); }
  [[nodiscard]] const std::vector<message> &all() const RELOCO_LIFETIMEBOUND { return *got_; }
  void stop() const noexcept { op_->cancel(); }

private:
  void next() const noexcept {
    io::async_receive_from(
        *op_, s_, {room_->data(), room_->size()}, [this](result<net::udp_socket::datagram> d) noexcept {
          if (!d) {
            EXPECT_EQ(d.error(), error::operation_canceled);
            return;
          }
          got_->push_back({text(span<const std::byte>(room_->data(), room_->size()).first(d->size)), d->sender});
          next();
        });
  }
  const Socket &s_;
  test_cell<std::vector<std::byte>> room_{std::vector<std::byte>(2000)};
  test_cell<std::vector<message>> got_{};
  test_cell<typename Socket::receive_operation> op_;
};

template <typename Pair> class IoDtls : public ::testing::Test {
protected:
  using client_tls = typename Pair::client::tls;
  using server_tls = typename Pair::server::tls;
  using client_socket = io::dtls_socket<reactor, client_tls>;
  using server_socket = io::dtls_socket<reactor, server_tls>;

  void SetUp() override { ASSERT_TRUE(r.open()); }

  /** Sends, and waits for the end of that; an `inbox` keeps the other side at work. */
  template <typename Socket> error send(const Socket &s, const net::socket_address &to, const std::string &what) const {
    const test_cell<outcome> o{};
    typename Socket::send_operation op(r);
    io::async_send_to(op, s, bytes(what), to, [&o](result<std::size_t> n) noexcept {
      ++o->ends;
      o->end = n ? error{} : n.error();
    });
    until([&o]() { return o->ends != 0; });
    EXPECT_EQ(o->ends, 1);
    return o->end;
  }
  /** Sends from @p s to @p to, and gives what comes into @p in. */
  template <typename Socket, typename Inbox>
  message pass(const Socket &s, const net::socket_address &to, const std::string &what, const Inbox &in) const {
    const std::size_t before = in.size();
    EXPECT_EQ(send(s, to, what), error{});
    until([&]() { return in.size() != before; });
    return in.last();
  }
  template <typename Done> void until(Done done) const {
    const auto end = r.now() + duration::from_secs(20);
    while (!done() && r.now() < end) {
      EXPECT_TRUE(run_ready(r, duration::from_millis(1)));
    }
    EXPECT_TRUE(done());
  }
  static client_tls client_with_key(const std::string &name = "device-7", const std::string &k = key) {
    auto t = take(client_tls::client_with_key(string_view(name.data(), name.size()), bytes(k)));
    Pair::client::hurry(t);
    return t;
  }
  static server_tls server_with_keys() {
    auto t = take(server_tls::server_with_keys());
    EXPECT_TRUE(t.add_key("device-7", bytes(key)));
    EXPECT_TRUE(t.add_key("device-8", bytes(other_key)));
    EXPECT_FALSE(t.add_key("device-8", bytes(key)));
    EXPECT_FALSE(t.add_key("", bytes(key)));
    Pair::server::hurry(t);
    return t;
  }

  reactor r;
};

struct names {
  template <typename Pair> static std::string GetName(int) {
    return std::string(name<typename Pair::client>()) + "To" + name<typename Pair::server>();
  }
  template <typename T> static std::string name() {
#if defined(RELOCO_TEST_TLS_OPENSSL)
    if (std::is_same_v<T, with_openssl>) {
      return "OpenSsl";
    }
#endif
    return "MbedTls";
  }
};
#if defined(RELOCO_TEST_TLS_OPENSSL) && defined(RELOCO_TEST_TLS_MBEDTLS)
using pairs = ::testing::Types<pair_of<with_openssl, with_openssl>, pair_of<with_openssl, with_mbedtls>,
                               pair_of<with_mbedtls, with_openssl>, pair_of<with_mbedtls, with_mbedtls>>;
#elif defined(RELOCO_TEST_TLS_OPENSSL)
using pairs = ::testing::Types<pair_of<with_openssl, with_openssl>>;
#else
using pairs = ::testing::Types<pair_of<with_mbedtls, with_mbedtls>>;
#endif
TYPED_TEST_SUITE(IoDtls, pairs, names);

TEST(IoDtlsQueue, OpensAgainEmpty) {
  io::detail::dtls_queue q;
  const net::socket_address a(net::ipv4_address::loopback(), 1);
  ASSERT_TRUE(q.open(4, 16, reloco::default_allocator()));
  for (int i = 0; i < 4; ++i) {
    q.push(a, 3);
  }
  EXPECT_TRUE(q.full());
  q.pop();
  q.pop();
  ASSERT_TRUE(q.open(1, 8, reloco::default_allocator())); // fewer than those that were in it, and behind its place
  EXPECT_TRUE(q.empty());
  EXPECT_FALSE(q.full());
  EXPECT_EQ(q.room().size(), 8U);
  q.push(a, 5);
  EXPECT_TRUE(q.full());
  EXPECT_EQ(q.front().size(), 5U);
}

TYPED_TEST(IoDtls, BothWays) {
  const auto theirs = udp();
  const auto ours = udp();
  const auto server_tls = TestFixture::server_with_keys();
  const auto client_tls = TestFixture::client_with_key();
  const typename TestFixture::server_socket server(this->r, theirs);
  const typename TestFixture::client_socket client(this->r, ours);
  ASSERT_TRUE(server.open());
  ASSERT_TRUE(client.open());
  server.serve(server_tls);
  const inbox in(this->r, server);
  EXPECT_EQ(this->send(client, address(theirs), "early"), error::not_connected);
  ASSERT_TRUE(client.connect(address(theirs), take(client_tls.client_session())));

  const message first = this->pass(client, address(theirs), "hello", in);
  EXPECT_EQ(first.text, "hello");
  EXPECT_EQ(first.from, address(ours));
  EXPECT_EQ(text(server.identity(address(ours))), "device-7");
  EXPECT_EQ(server.size(), 1U);
  const inbox back(this->r, client);
  const message second = this->pass(server, address(ours), "and back", back);
  EXPECT_EQ(second.text, "and back");
  EXPECT_EQ(second.from, address(theirs));

  const std::string large(client.max_payload(), 'x');
  EXPECT_EQ(this->pass(client, address(theirs), large, in).text, large);
  EXPECT_EQ(this->pass(server, address(ours), large, back).text, large);
  EXPECT_EQ(this->send(client, address(theirs), large + "x"), error::message_too_large);
  EXPECT_EQ(this->send(client, address(theirs), ""), error::invalid_argument);

  server.disconnect(address(ours));
  EXPECT_EQ(server.size(), 0U);
  this->until([&]() { return this->send(client, address(theirs), "anybody?") == error::connection_reset; });
  EXPECT_EQ(back.size(), 2U);

  // Nothing keeps the reactor running when nobody waits.
  in.stop();
  back.stop();
  ASSERT_TRUE(this->r.run());
}

TYPED_TEST(IoDtls, Certificates) {
  using client_tls = typename TestFixture::client_tls;
  using server_tls = typename TestFixture::server_tls;
  const auto theirs = udp();
  auto certified = take(server_tls::server(server_pem, server_key));
  EXPECT_FALSE(certified.client_session("localhost"));
  const typename TestFixture::server_socket server(this->r, theirs);
  ASSERT_TRUE(server.open());
  server.serve(certified);
  const inbox in(this->r, server);
  const auto trusting = take(client_tls::client(ca_pem));
  const auto wary = take(client_tls::client(other_ca_pem));
  const auto handshake = [&](const client_tls &tls, string_view host) {
    const auto ours = udp();
    const typename TestFixture::client_socket client(this->r, ours);
    EXPECT_TRUE(client.open());
    EXPECT_TRUE(client.connect(address(theirs), take(tls.client_session(host))));
    const error e = this->send(client, address(theirs), "x");
    EXPECT_EQ(e == error{}, text(client.failure()).empty()) << text(client.failure());
    return e;
  };
  EXPECT_EQ(handshake(trusting, "localhost"), error{});
  EXPECT_EQ(handshake(trusting, "example.org"), error::security_violation);
  EXPECT_EQ(handshake(wary, "localhost"), error::security_violation);
  EXPECT_FALSE(trusting.client_session());
  EXPECT_FALSE(trusting.server_session());
}

TYPED_TEST(IoDtls, ClientCertificates) {
  using client_tls = typename TestFixture::client_tls;
  using server_tls = typename TestFixture::server_tls;
  const auto theirs = udp();
  const auto ours = udp();
  auto strict = take(server_tls::server(server_pem, server_key));
  ASSERT_TRUE(strict.require_client_certificate(ca_pem));
  const auto unknown = take(client_tls::client(ca_pem));
  auto known = take(client_tls::client(ca_pem));
  ASSERT_TRUE(known.set_certificate(server_pem, server_key));
  const typename TestFixture::server_socket server(this->r, theirs);
  ASSERT_TRUE(server.open());
  server.serve(strict);
  const inbox in(this->r, server);
  const typename TestFixture::client_socket client(this->r, ours);
  ASSERT_TRUE(client.open());
  ASSERT_TRUE(client.connect(address(theirs), take(unknown.client_session("localhost"))));
  EXPECT_EQ(this->send(client, address(theirs), "x"), error::protocol_error);
  ASSERT_TRUE(client.connect(address(theirs), take(known.client_session("localhost"))));
  EXPECT_EQ(this->pass(client, address(theirs), "it is me", in).text, "it is me");
  EXPECT_EQ(text(server.identity(address(ours))), "");
}

TYPED_TEST(IoDtls, WrongKeys) {
  const auto theirs = udp();
  const auto ours = udp();
  const auto server_tls = TestFixture::server_with_keys();
  const auto stranger = TestFixture::client_with_key("device-9", key);
  const auto mistaken = TestFixture::client_with_key("device-7", other_key);
  const auto right = TestFixture::client_with_key();
  const typename TestFixture::server_socket server(this->r, theirs);
  ASSERT_TRUE(server.open());
  server.serve(server_tls);
  const inbox in(this->r, server);
  {
    const typename TestFixture::client_socket client(this->r, ours);
    ASSERT_TRUE(client.open());
    ASSERT_TRUE(client.connect(address(theirs), take(stranger.client_session())));
    EXPECT_EQ(this->send(client, address(theirs), "x"), error::protocol_error);
  }
  io::dtls_options hasty;
  hasty.handshake = duration::from_millis(1000);
  const typename TestFixture::client_socket client(this->r, ours);
  ASSERT_TRUE(client.open(hasty));
  ASSERT_TRUE(client.connect(address(theirs), take(mistaken.client_session())));
  const error e = this->send(client, address(theirs), "x"); // some libraries only drop what they cannot read
  EXPECT_TRUE(e == error::timed_out || e == error::protocol_error) << static_cast<int>(e);
  EXPECT_EQ(text(server.identity(address(ours))), "");
  // The server may still be busy with that one: a new beginning from the same address has to work at once.
  // Only what is on its way already may spoil that, once.
  ASSERT_TRUE(client.connect(address(theirs), take(right.client_session())));
  if (this->send(client, address(theirs), "me again") != error{}) {
    ASSERT_TRUE(client.connect(address(theirs), take(right.client_session())));
    EXPECT_EQ(this->send(client, address(theirs), "me again"), error{});
  }
  this->until([&]() { return in.size() != 0; });
  EXPECT_EQ(in.last().text, "me again");
  EXPECT_EQ(in.size(), 1U);
  EXPECT_EQ(server.size(), 1U);
}

// What the server would send again to who gave up is no answer to who comes next from the same address.
TYPED_TEST(IoDtls, GivesUpAndBeginsAnew) {
  const auto theirs = udp();
  const auto ours = udp();
  const auto server_tls = TestFixture::server_with_keys();
  const auto mistaken = TestFixture::client_with_key("device-7", other_key);
  const auto right = TestFixture::client_with_key();
  const typename TestFixture::server_socket server(this->r, theirs);
  ASSERT_TRUE(server.open());
  server.serve(server_tls);
  const inbox in(this->r, server);
  int good = 0;
  for (int i = 0; i < 10; ++i) {
    io::dtls_options options;
    options.handshake = duration::from_millis(static_cast<std::uint64_t>(8 + i)); // it would send again after 20
    {
      const typename TestFixture::client_socket client(this->r, ours);
      ASSERT_TRUE(client.open(options));
      ASSERT_TRUE(client.connect(address(theirs), take(mistaken.client_session())));
      EXPECT_NE(this->send(client, address(theirs), "x"), error{});
    }
    options.handshake = duration::from_millis(1000);
    const typename TestFixture::client_socket client(this->r, ours);
    ASSERT_TRUE(client.open(options));
    ASSERT_TRUE(client.connect(address(theirs), take(right.client_session())));
    good += this->send(client, address(theirs), "me again") == error{} ? 1 : 0;
    server.disconnect(address(ours));
  }
  EXPECT_GE(good, 6); // on a slow machine, an old message may be on its way already
}

// The server had an answer to an earlier beginning on its way, which gets here before the one to this.
TYPED_TEST(IoDtls, OldAnswers) {
  const auto theirs = udp();
  const auto ours = udp();
  const auto server_tls = TestFixture::server_with_keys();
  const auto right = TestFixture::client_with_key();
  const typename TestFixture::server_socket server(this->r, theirs);
  ASSERT_TRUE(server.open());
  server.serve(server_tls);
  const inbox in(this->r, server);
  // A ServerHello as the second message (the first asks for the cookie), with the random part of another connection.
  std::string hello("\x16\xFE\xFD\0\0\0\0\0\0\0\x01\0\x32"
                    "\x02\0\0\x26\0\x01\0\0\0\0\0\x26\xFE\xFD",
                    27);
  hello.append(32, 'r');
  hello.append("\0\xC0\x37\0", 4);
  // And its end, which is encrypted.
  std::string finished("\x16\xFE\xFD\0\x01\0\0\0\0\0\0\0\x20", 13);
  finished.append(32, 'f');
  // And the alert that ended it (bad_record_mac), which is not.
  const std::string alert("\x15\xFE\xFD\0\0\0\0\0\0\0\x04\0\x02\x02\x14", 15);
  for (const std::string &old : {hello, finished, alert}) {
    const test_cell<int> sent{0};
    io::send_to_operation<reactor> op(this->r);
    io::async_send_to(op, theirs, bytes(old), address(ours), [&sent](result<std::size_t> n) noexcept {
      EXPECT_TRUE(n);
      ++*sent;
    });
    this->until([&sent]() { return *sent != 0; });
  }
  const typename TestFixture::client_socket client(this->r, ours);
  ASSERT_TRUE(client.open());
  ASSERT_TRUE(client.connect(address(theirs), take(right.client_session())));
  EXPECT_EQ(this->pass(client, address(theirs), "it is me", in).text, "it is me");
}

TYPED_TEST(IoDtls, BeginsAnew) {
  const auto theirs = udp();
  const auto ours = udp();
  const auto server_tls = TestFixture::server_with_keys();
  const auto client_tls = TestFixture::client_with_key();
  const typename TestFixture::server_socket server(this->r, theirs);
  ASSERT_TRUE(server.open());
  server.serve(server_tls);
  const inbox in(this->r, server);
  for (int i = 0; i < 3; ++i) { // a device that is switched off without a word, and has the same address after that
    const typename TestFixture::client_socket client(this->r, ours);
    ASSERT_TRUE(client.open());
    ASSERT_TRUE(client.connect(address(theirs), take(client_tls.client_session())));
    const inbox back(this->r, client);
    EXPECT_EQ(this->pass(client, address(theirs), "hello", in).text, "hello");
    EXPECT_EQ(this->pass(server, address(ours), "hello yourself", back).text, "hello yourself");
    EXPECT_EQ(server.size(), 1U);
  }
}

TYPED_TEST(IoDtls, NobodyThere) {
  const auto theirs = udp();
  const auto ours = udp();
  const auto client_tls = TestFixture::client_with_key();
  const reactor::cancel_signal stop(this->r);
  io::dtls_options hasty;
  hasty.handshake = duration::from_millis(100);
  const typename TestFixture::client_socket client(this->r, ours);
  EXPECT_FALSE(client.connect(address(theirs), take(client_tls.client_session())));
  ASSERT_TRUE(client.open(hasty));
  ASSERT_TRUE(client.connect(address(theirs), take(client_tls.client_session())));
  const test_cell<outcome> o{};
  typename TestFixture::client_socket::handshake_operation op(this->r);
  io::async_handshake(op, client, address(theirs), [&o](result<void> e) noexcept {
    ++o->ends;
    o->end = e ? error{} : e.error();
  });
  ASSERT_TRUE(this->r.run());
  EXPECT_EQ(o->ends, 1);
  EXPECT_EQ(o->end, error::timed_out);
  int hellos = 0;
  std::vector<std::byte> room(2000);
  while (theirs.receive_from({room.data(), room.size()})) {
    ++hellos;
  }
  EXPECT_GE(hellos, 2);

  // One that is cancelled.
  ASSERT_TRUE(client.connect(address(theirs), take(client_tls.client_session())));
  io::async_handshake(
      op, client, address(theirs), [&o](result<void> e) noexcept { o->end = e ? error{} : e.error(); }, stop);
  ASSERT_TRUE(run_ready(this->r, duration::from_millis(2)));
  (void)stop.emit();
  ASSERT_TRUE(this->r.run());
  EXPECT_EQ(o->end, error::operation_canceled);
}

TYPED_TEST(IoDtls, MakesClientsShowTheirAddress) {
  const auto theirs = udp();
  const auto server_tls = TestFixture::server_with_keys();
  const auto client_tls = TestFixture::client_with_key();
  const typename TestFixture::server_socket server(this->r, theirs);
  io::dtls_options small;
  small.peers = 3;
  ASSERT_TRUE(server.open(small));
  server.serve(server_tls);

  // The first message of a client, from many addresses that do not answer.
  std::vector<std::byte> hello(2000);
  std::size_t size = 0;
  {
    const auto listener = udp();
    const auto ours = udp();
    const typename TestFixture::client_socket client(this->r, ours);
    ASSERT_TRUE(client.open());
    ASSERT_TRUE(client.connect(address(listener), take(client_tls.client_session())));
    this->until([&]() {
      const auto d = listener.receive_from({hello.data(), hello.size()});
      size = d ? d->size : size;
      return size != 0;
    });
  }
  const span<const std::byte> whole = span<const std::byte>(hello.data(), hello.size()).first(size);
  const inbox in(this->r, server);
  std::vector<net::udp_socket> liars;
  for (int i = 0; i < 20; ++i) {
    liars.push_back(udp());
    const net::udp_socket &liar = liars.at(liars.size() - 1);
    ASSERT_TRUE(liar.send_to(whole, address(theirs)));
    ASSERT_TRUE(liar.send_to(whole.first(i < 10 ? whole.size() / 2 : 14U), address(theirs)));
    ASSERT_TRUE(run_ready(this->r, duration::from_millis(1)));
    EXPECT_LE(server.size(), 3U);
  }
  ASSERT_TRUE(this->r.run_for(duration::from_millis(60)));
  std::vector<std::byte> room(2000);
  for (const auto &s : liars) {
    std::size_t answered = 0;
    while (const auto d = s.receive_from({room.data(), room.size()})) {
      answered += d->size;
    }
    EXPECT_GT(answered, 0U);
    EXPECT_LE(answered, size) << "it sends no more than it gets";
  }
  EXPECT_EQ(in.size(), 0U);

  // They keep nobody out; those who have shown who they are do, for as long as they are not idle.
  std::vector<net::udp_socket> sockets;
  for (int i = 0; i < 4; ++i) {
    sockets.push_back(udp());
  }
  std::list<typename TestFixture::client_socket> clients;
  int number = 0;
  for (const auto &s : sockets) {
    ++number;
    io::dtls_options hasty;
    hasty.handshake = duration::from_millis(number < 4 ? 10000 : 100);
    const auto &c = clients.emplace_back(this->r, s);
    ASSERT_TRUE(c.open(hasty));
    ASSERT_TRUE(c.connect(address(theirs), take(client_tls.client_session())));
    if (number < 4) {
      EXPECT_EQ(this->pass(c, address(theirs), "hello", in).text, "hello");
    } else {
      EXPECT_EQ(this->send(c, address(theirs), "hello"), error::timed_out);
    }
  }
  EXPECT_EQ(server.size(), 3U);
}

/** Between a client and a server: loses, repeats and swaps datagrams. */
class bad_network {
public:
  bad_network(const net::socket_address &server, unsigned seed) : server_(server), random_(seed) {}
  [[nodiscard]] net::socket_address front() const { return address(outer_); }
  void step(unsigned loss) {
    std::vector<std::byte> room(2000);
    while (const auto d = outer_.receive_from({room.data(), room.size()})) {
      client_ = d->sender;
      take(true, reloco::span<std::byte>(room).first(d->size), loss);
    }
    while (const auto d = inner_.receive_from({room.data(), room.size()})) {
      take(false, reloco::span<std::byte>(room).first(d->size), loss);
    }
  }

private:
  [[nodiscard]] bool chance(unsigned percent) { return reloco::uniform_below(random_, 100) < percent; }
  void take(bool up, span<const std::byte> what, unsigned loss) {
    std::vector<std::byte> now(what.begin(), what.end());
    if (chance(loss)) {
      return;
    }
    if (late_.empty() && chance(loss)) { // comes after the next one
      late_ = std::move(now);
      late_up_ = up;
      return;
    }
    send(up, now);
    if (chance(loss)) {
      send(up, now);
    }
    if (!late_.empty()) {
      send(late_up_, late_);
      late_.clear();
    }
  }
  void send(bool up, const std::vector<std::byte> &what) const {
    (void)(up ? inner_ : outer_).send_to({what.data(), what.size()}, up ? server_ : client_);
  }
  net::udp_socket outer_{udp()};
  net::udp_socket inner_{udp()};
  net::socket_address server_;
  net::socket_address client_{net::ipv4_address::any(), 0};
  std::vector<std::byte> late_{};
  bool late_up_{false};
  reloco::splitmix64 random_;
};

TYPED_TEST(IoDtls, BadNetwork) {
  for (unsigned seed = 0; seed < 12; ++seed) {
    SCOPED_TRACE(seed);
    const auto theirs = udp();
    const auto ours = udp();
    const auto server_tls = TestFixture::server_with_keys();
    const auto client_tls = TestFixture::client_with_key();
    const typename TestFixture::server_socket server(this->r, theirs);
    const typename TestFixture::client_socket client(this->r, ours);
    ASSERT_TRUE(server.open());
    ASSERT_TRUE(client.open());
    server.serve(server_tls);
    bad_network network(address(theirs), seed);
    ASSERT_TRUE(client.connect(network.front(), take(client_tls.client_session())));

    const inbox in(this->r, server);
    constexpr int count = 30;
    for (int i = 0; i < count; ++i) {
      const std::string what = std::to_string(i);
      const test_cell<outcome> sent{};
      typename TestFixture::client_socket::send_operation op(this->r);
      io::async_send_to(op, client, bytes(what), network.front(), [&sent](result<std::size_t> n) noexcept {
        ++sent->ends;
        sent->end = n ? error{} : n.error();
      });
      this->until([&]() {
        network.step(20);
        return sent->ends != 0;
      });
      ASSERT_EQ(sent->end, error{}) << text(client.failure());
    }
    for (int i = 0; i < 20; ++i) {
      network.step(0);
      ASSERT_TRUE(run_ready(this->r, duration::from_millis(1)));
    }
    std::vector<int> times(count);
    for (const message &m : in.all()) {
      ++times.at(static_cast<std::size_t>(std::stoi(m.text)));
    }
    for (const int t : times) {
      EXPECT_LE(t, 1) << "none comes twice";
    }
    EXPECT_GE(in.size(), static_cast<std::size_t>(count) / 2);
  }
}

using packet = reloco::array<std::byte, 256>;

span<const std::byte> get(const test_cell<packet> &room, string_view path, std::uint16_t id) {
  coap::message_writer w(room->as_span());
  w.begin(coap::type::confirmable, coap::code::get, id, coap::token::of(0x1000U + id));
  w.uri_path(path);
  const auto n = w.finish();
  EXPECT_TRUE(n);
  return room->as_span().first(n ? n->size() : 0);
}

TYPED_TEST(IoDtls, Coap) {
  const auto theirs = udp();
  const auto ours = udp();
  const auto server_tls = TestFixture::server_with_keys();
  const auto client_tls = TestFixture::client_with_key();
  const typename TestFixture::server_socket secured(this->r, theirs);
  const typename TestFixture::client_socket client(this->r, ours);
  ASSERT_TRUE(secured.open());
  ASSERT_TRUE(client.open());
  secured.serve(server_tls);
  ASSERT_TRUE(client.connect(address(theirs), take(client_tls.client_session())));

  const reactor::cancel_signal stop(this->r);
  const test_cell<outcome> end{};
  io::coap_server<reactor, 4, 1152, typename TestFixture::server_socket> server(this->r);
  server.start(
      secured,
      [&secured](io::coap_call &c) noexcept {
        const auto who = secured.identity(c.from());
        c.respond(coap::code::content, who.view().as_bytes());
      },
      [&end](result<void> e) noexcept {
        ++end->ends;
        end->end = e ? error{} : e.error();
      },
      stop);
  const test_cell<packet> request{};
  const test_cell<packet> in{};
  const auto nobody = udp();
  const test_cell<outcome> o{};
  io::coap_exchange<reactor, typename TestFixture::client_socket> exchange(this->r);
  for (std::uint16_t id = 1; id < 4; ++id) {
    *o = {};
    exchange.start(client, address(theirs), get(request, "who", id), in->as_span(),
                   [&o](result<coap::message> m) noexcept {
                     ++o->ends;
                     o->end = m ? error{} : m.error();
                     o->got = m ? text(m->payload()) : std::string();
                   });
    this->until([&]() { return o->ends != 0; });
    EXPECT_EQ(o->end, error{});
    EXPECT_EQ(o->got, "device-7");
  }
  *o = {};
  exchange.start(client, address(nobody), get(request, "who", 9), in->as_span(),
                 [&o](result<coap::message> m) noexcept {
                   ++o->ends;
                   o->end = m ? error{} : m.error();
                 });
  this->until([&]() { return o->ends != 0; });
  EXPECT_EQ(o->end, error::not_connected);
  (void)stop.emit();
  ASSERT_TRUE(this->r.run());
  EXPECT_EQ(end->ends, 1);
  EXPECT_EQ(end->end, error{});
}

#if RELOCO_HAS_COROUTINES
template <typename Socket> reloco::task<void> echo(const reactor &r, const Socket &s, int count) {
  std::vector<std::byte> room(2000);
  for (int i = 0; i < count; ++i) {
    const auto d = co_await io::async_receive_from(r, s, {room.data(), room.size()});
    EXPECT_TRUE(d);
    if (!d) {
      co_return;
    }
    EXPECT_TRUE(co_await io::async_send_to(r, s, span<const std::byte>(room).first(d->size), d->sender));
  }
}
template <typename Socket>
reloco::task<void> ask(const reactor &r, const Socket &s, net::socket_address to, int count) {
  EXPECT_TRUE(co_await io::async_handshake(r, s, to));
  std::vector<std::byte> room(2000);
  for (int i = 0; i < count; ++i) {
    const std::string what = "number " + std::to_string(i);
    EXPECT_TRUE(co_await io::async_send_to(r, s, bytes(what), to));
    const auto d = co_await io::async_receive_from(r, s, {room.data(), room.size()});
    EXPECT_TRUE(d);
    if (d) {
      EXPECT_EQ(text(span<const std::byte>(room).first(d->size)), what);
    }
  }
}
TYPED_TEST(IoDtls, Coroutines) {
  const auto theirs = udp();
  const auto ours = udp();
  const auto server_tls = TestFixture::server_with_keys();
  const auto client_tls = TestFixture::client_with_key();
  const typename TestFixture::server_socket server(this->r, theirs);
  const typename TestFixture::client_socket client(this->r, ours);
  ASSERT_TRUE(server.open());
  ASSERT_TRUE(client.open());
  server.serve(server_tls);
  ASSERT_TRUE(client.connect(address(theirs), take(client_tls.client_session())));
  ASSERT_TRUE(io::spawn(this->r, echo(this->r, server, 10)));
  ASSERT_TRUE(io::spawn(this->r, ask(this->r, client, address(theirs), 10)));
  ASSERT_TRUE(this->r.run());
}
#endif

// ---- several threads ----------------------------------------------------------------------------------------------

template <typename Socket> class asker;
template <typename Socket> class echoer;

} // namespace io_dtls_tests

namespace reloco {
template <typename Socket>
struct RELOCO_UNSAFE(
    "its handlers run one after the other, as each is started by the one before, or counted by an atomic")
    is_sync<io_dtls_tests::asker<Socket>> : std::true_type {};
template <typename Socket>
struct RELOCO_UNSAFE("its handlers run one after the other, as each is started by the one before")
    is_sync<io_dtls_tests::echoer<Socket>> : std::true_type {};
} // namespace reloco

namespace io_dtls_tests {

/** Sends numbers, one after the other, and waits for each to come back. */
template <typename Socket> class asker {
public:
  asker(const shared_reactor &r RELOCO_LIFETIMEBOUND, const Socket &s RELOCO_LIFETIMEBOUND,
        const net::socket_address &to, std::atomic<int> &left RELOCO_LIFETIMEBOUND,
        std::atomic<bool> &done RELOCO_LIFETIMEBOUND)
      : s_(s), to_(to), left_(left), done_(done), send_(r), receive_(r) {}
  void start() const noexcept {
    *what_ = std::to_string(*sent_);
    io::async_receive_from(
        *receive_, s_, {room_->data(), room_->size()}, [this](result<net::udp_socket::datagram> d) noexcept {
          EXPECT_TRUE(d);
          if (d) {
            EXPECT_EQ(text(span<const std::byte>(room_->data(), room_->size()).first(d->size)), *what_);
          }
          half();
        });
    io::async_send_to(*send_, s_, bytes(*what_), to_, [this](result<std::size_t> n) noexcept {
      EXPECT_TRUE(n);
      half();
    });
  }

private:
  void half() const noexcept {
    if (halves_->fetch_add(1) % 2 == 1) {
      if (++*sent_ < 50) {
        start();
      } else if (left_.fetch_sub(1) == 1) {
        done_.store(true);
      }
    }
  }
  const Socket &s_;
  net::socket_address to_;
  std::atomic<int> &left_;
  std::atomic<bool> &done_;
  test_cell<std::vector<std::byte>> room_{std::vector<std::byte>(2000)};
  test_cell<std::string> what_{};
  test_cell<int> sent_{0};
  test_cell<std::atomic<int>> halves_{};
  test_cell<typename Socket::send_operation> send_;
  test_cell<typename Socket::receive_operation> receive_;
};

/** Sends back what comes, until it is told to stop. */
template <typename Socket> class echoer {
public:
  echoer(const shared_reactor &r RELOCO_LIFETIMEBOUND, const Socket &s RELOCO_LIFETIMEBOUND,
         const shared_reactor::cancel_signal &stop RELOCO_LIFETIMEBOUND) noexcept
      : s_(s), stop_(stop), in_(r), out_(r) {}
  void next() const noexcept {
    io::async_receive_from(
        *in_, s_, {room_->data(), room_->size()},
        [this](result<net::udp_socket::datagram> d) noexcept {
          if (!d) {
            EXPECT_EQ(d.error(), error::operation_canceled);
            return;
          }
          io::async_send_to(*out_, s_, span<const std::byte>(room_->data(), room_->size()).first(d->size), d->sender,
                            [this](result<std::size_t> n) noexcept {
                              EXPECT_TRUE(n);
                              next();
                            });
        },
        stop_);
  }

private:
  const Socket &s_;
  const shared_reactor::cancel_signal &stop_;
  test_cell<std::vector<std::byte>> room_{std::vector<std::byte>(2000)};
  test_cell<typename Socket::receive_operation> in_;
  test_cell<typename Socket::send_operation> out_;
};

template <typename Tls> void many_clients() {
  if constexpr (Tls::tls::session_type::thread_safe) {
    using socket = io::dtls_socket<shared_reactor, typename Tls::tls>;
    shared_reactor r;
    ASSERT_TRUE(r.open());
    auto server_tls = take(Tls::tls::server_with_keys());
    ASSERT_TRUE(server_tls.add_key("device-7", bytes(key)));
    const auto client_tls = take(Tls::tls::client_with_key("device-7", bytes(key)));
    const auto theirs = udp();
    const socket server(r, theirs);
    io::dtls_options many;
    many.peers = 16;
    ASSERT_TRUE(server.open(many));
    server.serve(server_tls);

    std::atomic<int> left(8);
    std::atomic<bool> done(false);
    const typename shared_reactor::cancel_signal stop(r);
    const emit_when<shared_reactor> stopper(r, done, stop);
    io::coap_server<shared_reactor, 4, 1152, socket> unused(r); // that it can be made at all
    const echoer<socket> back(r, server, stop);
    std::vector<net::udp_socket> sockets;
    for (int i = 0; i < 8; ++i) {
      sockets.push_back(udp());
    }
    std::list<socket> clients;
    for (const auto &s : sockets) {
      const auto &c = clients.emplace_back(r, s);
      ASSERT_TRUE(c.open());
      ASSERT_TRUE(c.connect(address(theirs), take(client_tls.client_session())));
    }
    std::list<asker<socket>> askers;
    back.next();
    for (const auto &c : clients) {
      askers.emplace_back(r, c, address(theirs), left, done).start();
    }
    stopper.start();
    run_on(r, 4);
    EXPECT_EQ(left.load(), 0);
    EXPECT_EQ(server.size(), 8U);
  } else {
    GTEST_SKIP() << "the library was built without threads";
  }
}
TYPED_TEST(IoDtls, Threads) { many_clients<typename TypeParam::server>(); }

} // namespace io_dtls_tests

#endif
