// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// net/dns.hpp and io/dns.hpp, with a DNS server made here. Built as C++17 and as C++20.

#include "given_allocator.hpp"
#include "run_ready.hpp"
#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/io/coroutine.hpp>
#include <reloco/io/dns.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/net/dns.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
namespace dns = reloco::net::dns;
namespace net = reloco::net;
using net::socket_address;
using namespace std::string_literals;

using bytes = std::vector<std::byte>;

string_view view(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
span<const std::byte> view(const bytes &b RELOCO_LIFETIMEBOUND) { return {b.data(), b.size()}; }

void put(bytes &to, unsigned v, int size = 2) {
  for (int i = size - 1; i >= 0; --i) {
    to.push_back(static_cast<std::byte>(v >> (8 * i) & 0xFFU));
  }
}
void put_name(bytes &to, const std::string &name) {
  std::size_t at = 0;
  while (at < name.size()) {
    const std::size_t dot = std::min(name.find('.', at), name.size());
    put(to, static_cast<unsigned>(dot - at), 1);
    for (const char c : name.substr(at, dot - at)) {
      to.push_back(static_cast<std::byte>(c));
    }
    at = dot + 1;
  }
  put(to, 0, 1);
}
void append(bytes &to, const bytes &from) {
  for (const std::byte b : from) {
    to.push_back(b);
  }
}
bytes part(const bytes &b, std::size_t from, std::size_t to) {
  bytes out;
  for (std::size_t i = from; i < to; ++i) {
    out.push_back(b.at(i));
  }
  return out;
}
/** An answer whose owner's name is written as @p owner says. */
void put_record(bytes &to, const bytes &owner, unsigned type, const bytes &data, unsigned ttl = 60) {
  append(to, owner);
  put(to, type);
  put(to, 1);
  put(to, ttl, 4);
  put(to, static_cast<unsigned>(data.size()));
  append(to, data);
}
bytes name_bytes(const std::string &name) {
  bytes b;
  put_name(b, name);
  return b;
}
bytes pointer_to(unsigned at) {
  bytes b;
  put(b, 0xC000U | at);
  return b;
}
bytes v4(unsigned address) {
  bytes b;
  put(b, address, 4);
  return b;
}
bytes v6(unsigned last) {
  bytes b;
  put(b, 0x20010DB8U, 4);
  put(b, 0, 4);
  put(b, 0, 4);
  put(b, last, 4);
  return b;
}
/** The start of a response to @p query: its head with @p count answers and the flags in @p low, and the question. */
bytes response_to(const bytes &query, unsigned count, unsigned low = 0x80, bool truncated = false) {
  bytes b = part(query, 0, 2);
  put(b, truncated ? 0x83 : 0x81, 1);
  put(b, low, 1);
  put(b, 1);
  put(b, count);
  put(b, 0, 4);
  append(b, part(query, 12, query.size()));
  return b;
}
bytes query_for(const std::string &name, dns::record_type type, std::uint16_t id = 0x1234) {
  bytes b(dns::max_query);
  const auto n = dns::write_query({b.data(), b.size()}, id, view(name), type);
  EXPECT_TRUE(n) << name;
  b.resize(n ? *n : 0);
  return b;
}
unsigned type_of(const bytes &query) { return std::to_integer<unsigned>(query.at(query.size() - 3)); }
/** The name a query asks for. */
std::string name_in(const bytes &query) {
  std::string s;
  for (std::size_t at = 12; query.at(at) != std::byte{0};) {
    const auto n = std::to_integer<std::size_t>(query.at(at));
    for (std::size_t i = 1; i <= n; ++i) {
      s += static_cast<char>(query.at(at + i));
    }
    s += '.';
    at += n + 1;
  }
  return s.substr(0, s.size() - 1);
}

socket_address address(reloco::string_view text) {
  const auto a = socket_address::parse(text);
  EXPECT_TRUE(a) << text.to_std();
  return a ? *a : socket_address(net::ipv4_address::any(), 0);
}

struct answer {
  result<dns::response> said{reloco::unexpected(error::bad_message)};
  std::vector<socket_address> found{};
};
answer read(const bytes &message, const bytes &query, std::uint16_t port = 53) {
  answer a;
  const auto keep = [&a](const socket_address &x) noexcept -> result<void> {
    a.found.push_back(x);
    return {};
  };
  a.said = dns::read_response(view(message), view(query), port, keep);
  return a;
}

TEST(DnsTest, Queries) {
  const bytes q = query_for("ab.example", dns::record_type::aaaa);
  bytes expected;
  put(expected, 0x1234);
  put(expected, 0x0100);
  put(expected, 1);
  put(expected, 0);
  put(expected, 0, 4);
  put_name(expected, "ab.example");
  put(expected, 28);
  put(expected, 1);
  EXPECT_EQ(q, expected);
  EXPECT_EQ(query_for("ab.example.", dns::record_type::aaaa), expected);
  EXPECT_EQ(query_for(std::string(63, 'a') + "." + std::string(63, 'b') + "." + std::string(63, 'c') + "." +
                          std::string(61, 'd'),
                      dns::record_type::a)
                .size(),
            dns::max_query);
  bytes room(dns::max_query);
  const auto refused = [&room](const std::string &name) {
    const auto n = dns::write_query({room.data(), room.size()}, 1, view(name), dns::record_type::a);
    return n ? error{} : n.error();
  };
  for (const std::string &bad : {""s, "."s, "a..b"s, ".a"s, "a b"s, "a\nb"s, "\xC5\xBC.pl"s, std::string(64, 'a'),
                                 std::string(300, 'a'), "a\0b"s}) {
    EXPECT_EQ(refused(bad), error::invalid_argument) << bad;
  }
  const auto n = dns::write_query(reloco::span<std::byte>(room).first(20), 1, "example.org", dns::record_type::a);
  EXPECT_FALSE(n);
}

TEST(DnsTest, Padding) {
  for (std::size_t length = 1; length < 250; length += 7) {
    std::string name;
    while (name.size() < length) {
      name += name.size() % 60 == 59 ? '.' : 'a';
    }
    if (name.at(name.size() - 1) == '.') {
      name.at(name.size() - 1) = 'b';
      name.at(name.size() - 2) = '.';
    }
    const bytes q = query_for(name, dns::record_type::a);
    bytes room = q;
    room.resize(384, std::byte{0xEE});
    const auto n = dns::pad_query({room.data(), room.size()}, q.size());
    ASSERT_TRUE(n);
    EXPECT_EQ(*n % 128, 0U);
    EXPECT_LE(q.size() + 15, *n);
    EXPECT_LT(*n, q.size() + 15 + 128);
    EXPECT_EQ(part(room, 12, q.size()), part(q, 12, q.size()));
    bytes record;
    put(record, 41, 3); // the root, OPT
    put(record, 1232);
    put(record, 0, 4);
    put(record, static_cast<unsigned>(*n - q.size() - 11));
    put(record, 12);
    put(record, static_cast<unsigned>(*n - q.size() - 15));
    record.resize(*n - q.size());
    EXPECT_EQ(part(room, q.size(), *n), record);
    EXPECT_EQ(part(room, 6, 12), (bytes{{}, {}, {}, {}, {}, std::byte{1}}));
    EXPECT_FALSE(dns::pad_query(reloco::span<std::byte>(room).first(*n - 1), q.size()));
  }
}

TEST(DnsTest, Responses) {
  const bytes q = query_for("www.example.org", dns::record_type::a);
  bytes m = response_to(q, 2);
  put_record(m, pointer_to(12), 1, v4(0x7F000001), 300);
  put_record(m, name_bytes("WWW.Example.org"), 1, v4(0x7F000002), 30); // case does not matter
  answer a = read(m, q, 80);
  ASSERT_TRUE(a.said);
  EXPECT_EQ(a.said->status, dns::response_status::good);
  EXPECT_EQ(a.said->time_to_live, 30U);
  EXPECT_FALSE(a.said->truncated);
  EXPECT_EQ(a.found, (std::vector{address("127.0.0.1:80"), address("127.0.0.2:80")}));

  // Aliases, here in the wrong order, and answers that are nobody's business.
  m = response_to(q, 5);
  put_record(m, name_bytes("c.example.org"), 1, v4(0x0A000001));
  put_record(m, name_bytes("evil.example.org"), 1, v4(0x0A000099));
  put_record(m, name_bytes("b.example.org"), 5, name_bytes("c.example.org"), 7);
  put_record(m, pointer_to(12), 5, name_bytes("b.example.org"));
  put_record(m, name_bytes("c.example.org"), 16, bytes(3));
  a = read(m, q);
  ASSERT_TRUE(a.said);
  EXPECT_EQ(a.found, (std::vector{address("10.0.0.1:53")}));
  EXPECT_EQ(a.said->time_to_live, 7U);

  // An alias that leads around in a circle.
  m = response_to(q, 1);
  put_record(m, pointer_to(12), 5, pointer_to(12));
  a = read(m, q);
  ASSERT_TRUE(a.said);
  EXPECT_TRUE(a.found.empty());

  const bytes q6 = query_for("www.example.org", dns::record_type::aaaa);
  m = response_to(q6, 1);
  put_record(m, pointer_to(12), 28, v6(1));
  EXPECT_EQ(read(m, q6).found, (std::vector{address("[2001:db8::1]:53")}));

  a = read(response_to(q, 0, 0x83), q);
  ASSERT_TRUE(a.said);
  EXPECT_EQ(a.said->status, dns::response_status::no_such_name);
  a = read(response_to(q, 0, 0x82), q);
  ASSERT_TRUE(a.said);
  EXPECT_EQ(a.said->status, dns::response_status::server_failed);
  a = read(response_to(q, 0), q);
  ASSERT_TRUE(a.said);
  EXPECT_EQ(a.said->addresses, 0U);
  a = read(response_to(q, 3, 0x80, true), q); // cut off
  ASSERT_TRUE(a.said);
  EXPECT_TRUE(a.said->truncated);
}

TEST(DnsTest, MalformedResponses) {
  const bytes q = query_for("www.example.org", dns::record_type::a);
  const auto refused = [&q](const bytes &m) {
    const answer a = read(m, q);
    return !a.said && a.said.error() == error::bad_message;
  };
  EXPECT_TRUE(refused({}));
  EXPECT_TRUE(refused(q)); // not a response
  EXPECT_TRUE(refused(response_to(query_for("www.example.org", dns::record_type::a, 9), 0)));
  EXPECT_TRUE(refused(response_to(query_for("www.example.com", dns::record_type::a), 0)));
  EXPECT_TRUE(refused(response_to(query_for("www.example.org", dns::record_type::aaaa), 0)));
  EXPECT_TRUE(refused(response_to(q, 1)));
  bytes good = response_to(q, 2);
  put_record(good, pointer_to(12), 5, name_bytes("b.example.org"));
  put_record(good, name_bytes("b.example.org"), 1, v4(1));
  EXPECT_TRUE(read(good, q).said);
  for (std::size_t n = 0; n < good.size(); ++n) {
    EXPECT_TRUE(refused(part(good, 0, n))) << n;
  }
  bytes m = response_to(q, 1);
  put_record(m, pointer_to(static_cast<unsigned>(m.size())), 1, v4(1)); // points to itself
  EXPECT_TRUE(refused(m));
  m = response_to(q, 1);
  put_record(m, pointer_to(0x3FFF), 1, v4(1));
  EXPECT_TRUE(refused(m));
  m = response_to(q, 1);
  put_record(m, pointer_to(12), 1, bytes(5)); // an address of five bytes
  EXPECT_TRUE(refused(m));
}

std::vector<socket_address> servers_of(const dns::resolver_config &c) {
  std::vector<socket_address> all;
  for (const socket_address &a : c.servers) {
    all.push_back(a);
  }
  return all;
}

TEST(DnsTest, Settings) {
  auto c = dns::resolver_config::parse("# comment\n"
                                       "nameserver 192.0.2.1\n"
                                       "nameserver\t2001:db8::53 ; the other\n"
                                       "nameserver nonsense\n"
                                       "domain old.example\n"
                                       "search corp.example example.org\n"
                                       "options ndots:2 timeout:3 attempts:9 rotate edns0\n"
                                       "nameserver 192.0.2.3\r\n"
                                       "nameserver 192.0.2.4\n");
  ASSERT_TRUE(c);
  EXPECT_EQ(servers_of(*c),
            (std::vector{address("192.0.2.1:53"), address("[2001:db8::53]:53"), address("192.0.2.3:53")}));
  EXPECT_EQ(c->dots, 2U);
  EXPECT_EQ(c->timeout, reloco::duration::from_secs(3));
  EXPECT_EQ(c->attempts, 5U);

  const auto names = [&c](const std::string &name) {
    std::vector<std::string> all;
    for (std::size_t i = 0;; ++i) {
      std::string room(254, ' ');
      const string_view s = c->candidate(view(name), i, {room.data(), room.size()});
      if (s.empty()) {
        return all;
      }
      all.emplace_back(s.data(), s.size());
    }
  };
  EXPECT_EQ(names("a"), (std::vector{"a.corp.example"s, "a.example.org"s, "a"s}));
  EXPECT_EQ(names("a.b.c"), (std::vector{"a.b.c"s, "a.b.c.corp.example"s, "a.b.c.example.org"s}));
  EXPECT_EQ(names("a."), (std::vector{"a."s}));
  EXPECT_TRUE(names(std::string(300, 'a')).empty());

  ASSERT_TRUE(c->hosts.try_append("127.0.0.1 localhost\n"
                                  "10.0.0.1  Printer printer.lan # upstairs\n"
                                  "nonsense printer\n"
                                  "2001:db8::7 printer\n"));
  const auto look = [&c](string_view host, std::uint16_t port) {
    std::vector<socket_address> found;
    const auto keep = [&found](const socket_address &a) noexcept -> result<void> {
      found.push_back(a);
      return {};
    };
    const auto n = c->find_host(host, port, keep);
    EXPECT_TRUE(n);
    if (n) {
      EXPECT_EQ(*n, found.size());
    }
    return found;
  };
  EXPECT_EQ(look("PRINTER", 9100), (std::vector{address("10.0.0.1:9100"), address("[2001:db8::7]:9100")}));
  EXPECT_TRUE(look("upstairs", 1).empty());

  const auto empty = dns::resolver_config::parse("");
  ASSERT_TRUE(empty);
  EXPECT_EQ(servers_of(*empty), (std::vector{address("127.0.0.1:53")}));
}

} // namespace

#if RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM

namespace {

namespace io = reloco::io;
using reactor = io::reactor;

template <typename Socket> socket_address where(const Socket &s) {
  const auto a = s.local_address();
  EXPECT_TRUE(a);
  return a ? *a : socket_address(net::ipv4_address::any(), 0);
}
socket_address loopback(std::uint16_t port = 0) { return {net::ipv4_address::loopback(), port}; }

/** A server that answers when the test says so. */
struct server {
  net::udp_socket socket;

  struct request {
    bytes query{};
    socket_address from{net::ipv4_address::any(), 0};
  };
  static server make() {
    auto s = io::udp_bind(loopback());
    EXPECT_TRUE(s);
    return {std::move(*s)};
  }
  /** Runs @p r until a query is here. */
  request take(const reactor &r) const {
    request q;
    for (int i = 0; i < 2000; ++i) {
      q.query.assign(600, std::byte{0});
      const auto d = socket.receive_from({q.query.data(), q.query.size()});
      if (d) {
        q.query.resize(d->size);
        q.from = d->sender;
        return q;
      }
      EXPECT_TRUE(run_ready(r, reloco::duration::from_millis(1)));
    }
    ADD_FAILURE() << "no query came";
    q.query = query_for("none", dns::record_type::a);
    return q;
  }
  [[nodiscard]] bool quiet() const {
    bytes room(600);
    return !socket.receive_from({room.data(), room.size()});
  }
  void send(const request &q, const bytes &m) const { EXPECT_TRUE(socket.send_to(view(m), q.from)); }
  /** Answers with one address, whose last byte is @p last. */
  void good(const request &q, unsigned last) const {
    bytes m = response_to(q.query, 1);
    put_record(m, pointer_to(12), type_of(q.query), type_of(q.query) == 28 ? v6(last) : v4(0x0A000000U + last));
    send(q, m);
  }
  void refuse(const request &q, unsigned code) const { send(q, response_to(q.query, 0, 0x80U | code)); }
};

struct outcome {
  int calls{0};
  error e{};
  std::vector<socket_address> found{};
};

class IoDnsTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(r.open());
    config.timeout = reloco::duration::from_secs(5); // or a busy computer makes it ask again
  }
  void use(const socket_address &a) { ASSERT_TRUE(config.servers.try_push_back(a)); }
  static void start(io::dns_lookup<reactor> &op, reloco::string_view host,
                    const test_cell<outcome> &to RELOCO_LIFETIME_CAPTURE_BY(op)) {
    auto name = reloco::string::try_allocate(given_allocator<0>(), host);
    ASSERT_TRUE(name);
    *to = outcome();
    op.start(std::move(*name), 443, [&to](result<reloco::vector<socket_address>> v) noexcept {
      ++to->calls;
      if (v) {
        to->found.assign(v->begin(), v->end());
      } else {
        to->e = v.error();
      }
    });
    EXPECT_TRUE(op.busy());
  }
  reactor r;
  dns::resolver_config config;
};

TEST_F(IoDnsTest, WithoutAServer) {
  ASSERT_TRUE(config.hosts.try_append("10.1.2.3 printer\n"));
  const test_cell<outcome> got{};
  io::dns_lookup<reactor> op(r, config);
  auto lookup = [&](reloco::string_view host) {
    start(op, host, got);
    EXPECT_EQ(got->calls, 0); // never from inside start
    EXPECT_TRUE(r.run());
    EXPECT_EQ(got->calls, 1);
    EXPECT_FALSE(op.busy());
    return got->found;
  };
  EXPECT_EQ(lookup("192.0.2.7"), (std::vector{address("192.0.2.7:443")}));
  EXPECT_EQ(lookup("2001:db8::1"), (std::vector{address("[2001:db8::1]:443")}));
  EXPECT_EQ(lookup("printer"), (std::vector{address("10.1.2.3:443")}));
  const std::vector here{address("[::1]:443"), address("127.0.0.1:443")};
  EXPECT_EQ(lookup("localhost"), here);
  EXPECT_EQ(lookup("app.LocalHost."), here);
  EXPECT_TRUE(lookup("").empty());
  EXPECT_EQ(got->e, error::invalid_argument);
  EXPECT_TRUE(lookup("a..b").empty());
  EXPECT_EQ(got->e, error::invalid_argument);
  EXPECT_TRUE(lookup("example.org").empty()); // nobody to ask
  EXPECT_FALSE(got->e == error{});
}

TEST_F(IoDnsTest, AsksForBothTypes) {
  server s = server::make();
  use(where(s.socket));
  const test_cell<outcome> got{};
  io::dns_lookup<reactor> op(r, config);
  start(op, "example.org", got);
  const auto six = s.take(r);
  const auto four = s.take(r);
  EXPECT_EQ(type_of(six.query), 28U);
  EXPECT_EQ(type_of(four.query), 1U);
  EXPECT_EQ(name_in(six.query), "example.org");
  // Whoever does not know the question is not heard.
  s.send(four, bytes(20));
  bytes other = four.query;
  other.at(0) ^= std::byte{1};
  s.good({other, four.from}, 66);
  const server stranger = server::make();
  stranger.good(four, 67);
  s.good(four, 4);
  s.good(six, 6);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got->calls, 1);
  EXPECT_EQ(got->found, (std::vector{address("10.0.0.4:443"), address("[2001:db8::6]:443")}));
}

TEST_F(IoDnsTest, NextServer) {
  config.timeout = reloco::duration::from_millis(50);
  server silent = server::make();
  server broken = server::make();
  server good = server::make();
  use(where(silent.socket));
  use(where(broken.socket));
  use(where(good.socket));
  const test_cell<outcome> got{};
  io::dns_lookup<reactor> op(r, config);
  start(op, "example.org", got);
  (void)silent.take(r);
  (void)silent.take(r);
  broken.refuse(broken.take(r), 2);
  good.refuse(good.take(r), 0); // no IPv6
  good.good(good.take(r), 1);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got->found, (std::vector{address("10.0.0.1:443")}));
}

TEST_F(IoDnsTest, Failures) {
  config.timeout = reloco::duration::from_millis(50);
  server s = server::make();
  use(where(s.socket));
  const test_cell<outcome> got{};
  io::dns_lookup<reactor> op(r, config);
  // No answer, to any of two attempts.
  start(op, "example.org", got);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got->e, error::timed_out);
  for (int i = 0; i < 4; ++i) {
    (void)s.take(r);
  }
  EXPECT_TRUE(s.quiet());
  // There is no such name.
  start(op, "example.org", got);
  s.refuse(s.take(r), 3);
  s.refuse(s.take(r), 3);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got->e, error::not_found);
  // The server cannot say.
  start(op, "example.org", got);
  for (int i = 0; i < 2; ++i) {
    s.refuse(s.take(r), 2);
    (void)s.take(r);
  }
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got->e, error::try_again);
}

TEST_F(IoDnsTest, SearchesDomains) {
  server s = server::make();
  use(where(s.socket));
  ASSERT_TRUE(config.search.try_append("corp.example example.org"));
  const test_cell<outcome> got{};
  io::dns_lookup<reactor> op(r, config);
  start(op, "wiki", got);
  for (int i = 0; i < 2; ++i) {
    const auto q = s.take(r);
    EXPECT_EQ(name_in(q.query), "wiki.corp.example");
    s.refuse(q, 3);
  }
  for (int i = 0; i < 2; ++i) {
    const auto q = s.take(r);
    EXPECT_EQ(name_in(q.query), "wiki.example.org");
    s.good(q, 9);
  }
  ASSERT_TRUE(r.run());
  EXPECT_EQ(got->found.size(), 2U);
}

TEST_F(IoDnsTest, LongAnswersOverTcp) {
  // Another program may have the port for UDP. Those that are of no use stay open, so each is a new one.
  std::vector<decltype(io::tcp_listen(loopback()))> listeners;
  std::vector<server> servers;
  while (servers.empty() && listeners.size() < 50) {
    listeners.push_back(io::tcp_listen(loopback()));
    ASSERT_TRUE(listeners.at(listeners.size() - 1));
    if (auto u = io::udp_bind(where(*listeners.at(listeners.size() - 1)))) {
      servers.push_back(server{std::move(*u)});
    }
  }
  ASSERT_EQ(servers.size(), 1U);
  server &s = servers.at(0);
  auto &l = listeners.at(listeners.size() - 1);
  use(where(s.socket));
  const test_cell<outcome> got{};
  io::dns_lookup<reactor> op(r, config);
  auto ask = [&]() {
    start(op, "big.example", got);
    s.refuse(s.take(r), 0);
    const auto q = s.take(r);
    s.send(q, response_to(q.query, 100, 0x80, true));
    for (int i = 0; i < 2000; ++i) {
      auto c = l->accept();
      if (c) {
        return std::pair{std::move(c->stream), q.query};
      }
      EXPECT_TRUE(run_ready(r, reloco::duration::from_millis(1)));
    }
    ADD_FAILURE() << "no connection";
    std::abort();
  };
  {
    const auto [peer, query] = ask();
    EXPECT_TRUE(run_ready(r, reloco::duration::from_millis(5)));
    bytes in(600);
    const auto n = peer.read({in.data(), in.size()});
    ASSERT_TRUE(n);
    ASSERT_EQ(*n, query.size() + 2);
    EXPECT_EQ(part(in, 2, *n), query);
    bytes m = response_to(query, 100);
    for (unsigned i = 0; i < 100; ++i) {
      put_record(m, pointer_to(12), 1, v4(0x0A000000U + i));
    }
    bytes framed;
    put(framed, static_cast<unsigned>(m.size()));
    append(framed, m);
    const int before = blocks_given<0>;
    ASSERT_TRUE(peer.write_all(view(framed)));
    ASSERT_TRUE(r.run());
    EXPECT_EQ(got->found.size(), 100U);
    EXPECT_GE(blocks_given<0> - before, 2); // the answer and the addresses, as the name
  }
  {
    (void)ask(); // hangs up at once: nothing was found
    ASSERT_TRUE(r.run());
    EXPECT_EQ(got->calls, 1);
    EXPECT_TRUE(got->found.empty());
  }
}

TEST_F(IoDnsTest, Cancels) {
  const server s = server::make();
  use(where(s.socket));
  config.timeout = reloco::duration::from_secs(60);
  const test_cell<outcome> got{};
  {
    io::dns_lookup<reactor> op(r, config);
    start(op, "example.org", got);
    op.cancel();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(got->e, error::operation_canceled);
    start(op, "example.org", got);
    ASSERT_TRUE(run_ready(r, reloco::duration::from_millis(5)));
    EXPECT_EQ(got->calls, 0);
    op.cancel();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(got->e, error::operation_canceled);
    EXPECT_EQ(got->calls, 1);
    start(op, "example.org", got);
    ASSERT_TRUE(run_ready(r, reloco::duration::from_millis(5)));
  }
  ASSERT_TRUE(r.run()); // destroyed meanwhile
  EXPECT_EQ(got->calls, 0);
}

TEST_F(IoDnsTest, ConnectsToAHost) {
  server s = server::make();
  use(where(s.socket));
  const auto l = io::tcp_listen(loopback());
  ASSERT_TRUE(l);
  const test_cell<bool> connected{false};
  io::host_connector<reactor, dns::resolver_config> c(r, config);
  auto name = reloco::string::try_create("example.org");
  ASSERT_TRUE(name);
  c.start(std::move(*name), where(*l).port(),
          [&connected](result<net::tcp_stream> t) noexcept { *connected = t.has_value(); });
  s.refuse(s.take(r), 0);
  const auto q = s.take(r);
  bytes m = response_to(q.query, 1);
  put_record(m, pointer_to(12), 1, v4(0x7F000001));
  s.send(q, m);
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(*connected);
}

#if RELOCO_IO_HAS_POSIX
TEST_F(IoDnsTest, SystemSettings) {
  const auto c = io::system_resolver();
  ASSERT_TRUE(c);
  EXPECT_FALSE(c->servers.empty());
}
#endif

#if RELOCO_HAS_COROUTINES
reloco::task<void> look_up(const reactor &r, const dns::resolver_config &names, reloco::string host,
                           std::vector<socket_address> &out) {
  auto v = co_await io::resolve(r, names, std::move(host), 80);
  EXPECT_TRUE(v);
  if (v) {
    out.assign(v->begin(), v->end());
  }
}
reloco::task<void> connect(const reactor &r, const dns::resolver_config &names, reloco::string host, std::uint16_t port,
                           bool &out) {
  const auto s = co_await io::connect_host(r, names, std::move(host), port);
  out = s.has_value();
}
TEST_F(IoDnsTest, Coroutines) {
  std::vector<socket_address> found;
  bool connected = false;
  const auto l = io::tcp_listen(loopback());
  ASSERT_TRUE(l);
  auto a = reloco::string::try_create("192.0.2.1");
  auto b = reloco::string::try_create("127.0.0.1");
  ASSERT_TRUE(a && b);
  ASSERT_TRUE(io::spawn(r, look_up(r, config, std::move(*a), found)));
  ASSERT_TRUE(io::spawn(r, connect(r, config, std::move(*b), where(*l).port(), connected)));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(found, (std::vector{address("192.0.2.1:80")}));
  EXPECT_TRUE(connected);
}
#endif

} // namespace

#endif
