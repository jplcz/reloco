// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// net/stun.hpp and io/stun.hpp. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include <reloco/io/coroutine.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/stun.hpp>
#include <reloco/net/stun.hpp>

#include <cstdint>
#include <functional>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace net = reloco::net;
namespace stun = reloco::net::stun;
using reloco::duration;
using reloco::error;
using reloco::span;
using bytes = std::vector<std::byte>;

bytes from_hex(const std::string &hex) {
  bytes out;
  std::string digits;
  for (const char c : hex) {
    if (c == ' ') {
      continue;
    }
    digits += c;
    if (digits.size() == 2) {
      out.push_back(static_cast<std::byte>(std::stoi(digits, nullptr, 16)));
      digits.clear();
    }
  }
  return out;
}
span<const std::byte> all(const bytes &b RELOCO_LIFETIMEBOUND) { return span<const std::byte>(b); }
bytes of(const std::string &s) {
  bytes out;
  for (const char c : s) {
    out.push_back(static_cast<std::byte>(c));
  }
  return out;
}
net::socket_address at(reloco::string_view text) { return net::socket_address::parse(text).value(); }

// RFC 5769.
const std::string id_hex = "b7e7a701bc34d686fa87dfae";
const bytes request = from_hex("000100582112a442" + id_hex +
                               "802200105354554e207465737420636c69656e74 002400046e0001ff 80290008932ff9b151263b36"
                               "00060009"
                               "6576746a3a68367659202020 000800149aeaa70cbfd8cb56781ef2b5b2d3f249c1b571a2"
                               "80280004e57a3bcf");
const bytes response4 = from_hex("0101003c2112a442" + id_hex +
                                 "8022000b7465737420766563746f7220 002000080001a147e112a643"
                                 "000800142b91f599fd9e90c38c7489f92af9ba53f06be7d7 80280004c07d4c96");
const bytes response6 = from_hex("010100482112a442" + id_hex +
                                 "8022000b7465737420766563746f7220 002000140002a1470113a9faa5d3f179bc25f4b5bed2b9d9"
                                 "00080014a382954e4be67bf11784c97c8292c275bfe3ed41 80280004c8fb0b4c");
const bytes password = of("VOkJxbRl1RmTxUk/WvJxBt");

stun::transaction_id id() {
  stun::transaction_id out{};
  out.as_span().copy_from(all(from_hex(id_hex)));
  return out;
}

TEST(Stun, Rfc5769) {
  const auto q = stun::message::parse(all(request));
  ASSERT_TRUE(q);
  EXPECT_EQ(q->type(), stun::message_type::binding_request);
  EXPECT_TRUE(q->id().equals(id().as_span()));
  EXPECT_TRUE(q->is_signed_by(all(password)));
  EXPECT_FALSE(q->is_signed_by(all(password).first(21)));
  const auto user = q->find(stun::attribute::username);
  ASSERT_TRUE(user);
  EXPECT_TRUE(user->equals(all(of("evtj:h6vY"))));
  EXPECT_FALSE(q->find(stun::attribute::error_code));

  for (const auto &r : {std::cref(response4), std::cref(response6)}) {
    const auto a = stun::message::parse(all(r.get()));
    ASSERT_TRUE(a);
    EXPECT_TRUE(a->is_signed_by(all(password)));
  }
  EXPECT_EQ(stun::read_response(all(response4), id()).value(), at("192.0.2.1:32853"));
  EXPECT_EQ(stun::read_response(all(response6), id()).value(), at("[2001:db8:1234:5678:11:2233:4455:6677]:32853"));
}

TEST(Stun, Writes) {
  bytes room(200);
  for (reloco::string_view text : {"198.51.100.7:4711", "[2001:db8::1]:1"}) {
    const auto q = stun::write_request(span<std::byte>(room), id());
    ASSERT_TRUE(q);
    EXPECT_EQ(q->size(), 28U);
    const auto parsed = stun::message::parse(*q);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->type(), stun::message_type::binding_request);
    bytes answer(52);
    const auto a = stun::write_response(span<std::byte>(answer), *parsed, at(text));
    ASSERT_TRUE(a);
    EXPECT_EQ(stun::read_response(*a, id()).value(), at(text));
    stun::transaction_id other = id();
    other[11] ^= std::byte{1};
    EXPECT_EQ(stun::read_response(*a, other).error(), error::bad_message);
    EXPECT_EQ(stun::read_response(*q, id()).error(), error::bad_message);
  }

  // What is after the signature may be from anybody.
  stun::writer w(span<std::byte>(room), stun::message_type::binding_response, id().as_span());
  w.add(stun::attribute::software, all(of("x")));
  w.sign(all(password));
  w.add(stun::attribute::mapped_address, at("192.0.2.9:9"));
  w.add_fingerprint();
  const auto m = w.finish();
  ASSERT_TRUE(m);
  const auto parsed = stun::message::parse(*m);
  ASSERT_TRUE(parsed);
  EXPECT_TRUE(parsed->is_signed_by(all(password)));
  EXPECT_EQ(parsed->address(stun::attribute::mapped_address).error(), error::not_found);

  for (std::size_t n = 0; n < 52; ++n) {
    bytes small(n);
    stun::writer s(span<std::byte>(small), stun::message_type::binding_response, id().as_span());
    s.add(stun::attribute::xor_mapped_address, at("[2001:db8::1]:1"));
    s.add_fingerprint();
    EXPECT_EQ(s.finish().has_value(), false) << n;
  }
}

TEST(Stun, ServersThatRefuse) {
  const auto refused = [](unsigned code) {
    bytes room(100);
    stun::writer w(span<std::byte>(room), stun::message_type::binding_error, id().as_span());
    const bytes value{std::byte{0}, std::byte{0}, static_cast<std::byte>(code / 100),
                      static_cast<std::byte>(code % 100)};
    w.add(stun::attribute::error_code, all(value));
    return stun::read_response(w.finish().value(), id()).error();
  };
  EXPECT_EQ(refused(401), error::permission_denied);
  EXPECT_EQ(refused(500), error::busy);
  EXPECT_EQ(refused(420), error::unsupported_operation);
}

TEST(Stun, Damaged) {
  for (std::size_t i = 0; i < response4.size(); ++i) {
    for (unsigned bit = 0; bit < 8; ++bit) {
      bytes m = response4;
      m.at(i) ^= static_cast<std::byte>(1U << bit);
      // The fingerprint tells, unless that is what cannot be found any more: a message need not have one.
      const auto a = stun::read_response(all(m), id());
      EXPECT_TRUE(!a || *a == at("192.0.2.1:32853")) << i;
    }
    EXPECT_FALSE(stun::message::parse(all(response4).first(i)));
  }
  bytes old = from_hex("0101000c2112a442" + id_hex + "000100080001115cc0000201"); // RFC 3489
  EXPECT_EQ(stun::read_response(all(old), id()).value(), at("192.0.2.1:4444"));
  old.at(25) = std::byte{3};
  EXPECT_EQ(stun::read_response(all(old), id()).error(), error::bad_message);
}

#if RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM

namespace io = reloco::io;
using reactor = io::reactor;

class IoStun : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  static net::udp_socket socket() {
    auto s = io::udp_bind(net::socket_address(net::ipv4_address::loopback(), 0));
    EXPECT_TRUE(s);
    return std::move(*s);
  }
  /** Leaves one question alone, and answers the next. */
  void serve(const net::udp_socket &s) const {
    bytes q(100);
    bytes a(100);
    int seen = 0;
    for (int i = 0; i < 5000 && seen < 2; ++i) {
      if (const auto d = s.receive_from(span<std::byte>(q)); d) {
        const auto m = stun::message::parse(all(q).first(d->size));
        ASSERT_TRUE(m);
        if (++seen == 2) {
          ASSERT_TRUE(s.send_to(stun::write_response(span<std::byte>(a), *m, d->sender).value(), d->sender));
        }
      }
      ASSERT_TRUE(r.run_for(duration::from_millis(1)));
    }
    EXPECT_EQ(seen, 2);
  }
  reactor r;
};

TEST_F(IoStun, AsksAgain) {
  const auto theirs = socket();
  const auto ours = socket();
  const test_cell<net::socket_address> seen{net::ipv4_address::any(), std::uint16_t{0}};
  io::stun_query<reactor> query(r, {duration::from_millis(20), 6});
  query.start(ours, theirs.local_address().value(), 42, [&seen](const reloco::result<net::socket_address> &a) noexcept {
    if (a) {
      *seen = *a;
    }
  });
  serve(theirs);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*seen, ours.local_address().value());
}

TEST_F(IoStun, NobodyThere) {
  const auto theirs = socket();
  const auto ours = socket();
  const test_cell<error> how{};
  const auto begun = r.now();
  io::stun_query<reactor> query(r, {duration::from_millis(5), 3});
  query.start(ours, theirs.local_address().value(), 42,
              [&how](const reloco::result<net::socket_address> &a) noexcept { *how = a ? error{} : a.error(); });
  ASSERT_TRUE(r.run());
  EXPECT_EQ(*how, error::timed_out);
  EXPECT_GE(r.now(), begun + duration::from_millis(5 + 10 + 20));
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> look(const reactor &r, const net::udp_socket &ours, net::socket_address server, bool &good) {
  const auto a = co_await io::stun_ask(r, ours, server, 5, reloco::nullopt, {duration::from_millis(20), 6});
  good = a && *a == ours.local_address().value();
}
TEST_F(IoStun, Coroutine) {
  const auto theirs = socket();
  const auto ours = socket();
  bool good = false;
  ASSERT_TRUE(io::spawn(r, look(r, ours, theirs.local_address().value(), good)));
  serve(theirs);
  ASSERT_TRUE(r.run());
  EXPECT_TRUE(good);
}
#endif

#endif

} // namespace
