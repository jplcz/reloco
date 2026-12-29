// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// net/mdns.hpp on a network in memory, where time is a number.

#include "run_ready.hpp"
#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/hex.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/mdns.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/net/mdns.hpp>

#include <string>
#include <vector>

namespace {

namespace mdns = reloco::net::mdns;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::span;
using reloco::string_view;
using reloco::net::ipv4_address;
using reloco::net::ipv6_address;
using reloco::net::socket_address;

std::string str(string_view s) {
  RELOCO_UNSAFE("the range of a live view") { return {s.begin(), s.end()}; }
}
span<const std::byte> view(const std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) { return span<const std::byte>(v); }
std::vector<std::byte> copy(span<const std::byte> s) {
  std::vector<std::byte> out;
  for (const std::byte b : s) {
    out.push_back(b);
  }
  return out;
}
instant at(std::uint64_t millis) { return instant() + duration::from_millis(1000000 + millis); }
socket_address v4(unsigned last, std::uint16_t port = 0) {
  return socket_address(ipv4_address(192, 0, 2, static_cast<std::uint8_t>(last)), port);
}
const socket_address
    link_local(ipv6_address(reloco::array<std::uint8_t, 16>{0xFE, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 7}), 0);

using buffer = reloco::array<std::byte, mdns::max_message>;

/** What one of them sent, to all or to one. */
struct packet {
  std::vector<std::byte> bytes;
  std::uint64_t when;
  unsigned from;
  unsigned to; // 0: all
};

template <typename Node> void send(Node &node, unsigned number, std::uint64_t now, std::vector<packet> &out) {
  buffer room{};
  for (std::size_t n = node.poll(at(now), room.as_span()); n != 0; n = node.poll(at(now), room.as_span())) {
    out.push_back({copy(room.as_span().first(n)), now, number, 0});
  }
}
template <typename Node>
void take(Node &node, unsigned number, std::uint64_t now, const std::vector<packet> &in, std::vector<packet> &out) {
  for (const packet &p : in) {
    if (p.to == 0 || p.to == number) {
      buffer room{};
      const std::size_t n = node.receive(view(p.bytes), v4(p.from, mdns::port), at(now), room.as_span());
      if (n != 0) {
        out.push_back({copy(room.as_span().first(n)), now, number, p.from});
      }
    }
  }
}

/** Runs @p nodes from @p now until @p end: each gets what any of them sends, itself too. What was sent to all. */
template <typename... Nodes> std::vector<packet> run(std::uint64_t &now, std::uint64_t end, Nodes &...nodes) {
  std::vector<packet> all;
  for (; now < end; now += 5) {
    std::vector<packet> sent;
    std::vector<packet> replies;
    std::vector<packet> none;
    unsigned n = 0;
    (send(nodes, ++n, now, sent), ...);
    n = 0;
    (take(nodes, ++n, now, sent, replies), ...);
    n = 0;
    (take(nodes, ++n, now, replies, none), ...);
    EXPECT_TRUE(none.empty());
    for (const packet &p : sent) {
      all.push_back(p);
    }
  }
  return all;
}

struct lamp {
  reloco::array<socket_address, 2> addresses{v4(7), link_local};
  reloco::array<string_view, 2> text{"path=/status", "Fast"};
};

} // namespace

TEST(Mdns, OffersAndFinds) {
  const lamp l;
  const reloco::array<mdns::service, 2> services{
      mdns::service{"Lamp in the kitchen", "_http._tcp", 80, l.text.as_span()},
      mdns::service{"Lamp", "_coap._udp", 5683}};
  mdns::responder offer({"lamp", l.addresses.as_span()}, services.as_span());
  reloco::array<mdns::found_service, 4> room{};
  mdns::browser find("_http._tcp", room.as_span());
  mdns::host_query ask("LAMP.local");
  std::uint64_t now = 0;
  ASSERT_TRUE(offer.start(at(now), 1));
  ASSERT_TRUE(find.start(at(now), 2));
  ASSERT_TRUE(ask.start(at(now), 3));
  EXPECT_FALSE(offer.is_ready());
  (void)run(now, 3000, offer, find, ask);
  EXPECT_TRUE(offer.is_ready());
  EXPECT_TRUE(find.take_change());
  EXPECT_FALSE(find.take_change());
  ASSERT_EQ(find.services().size(), 1U);
  const mdns::found_service &s = find.services()[0];
  EXPECT_TRUE(s.is_ready());
  EXPECT_EQ(str(s.instance()), "Lamp in the kitchen");
  EXPECT_EQ(str(s.host()), "lamp");
  ASSERT_EQ(s.addresses(), 2U);
  EXPECT_EQ(s.address(0), v4(7, 80));
  EXPECT_EQ(s.address(1).port(), 80);
  EXPECT_EQ(str(s.text("PATH").value_or("?")), "/status");
  EXPECT_EQ(str(s.text("fast").value_or("?")), "");
  EXPECT_FALSE(s.text("pat").has_value());
  ASSERT_EQ(ask.addresses().size(), 2U);
  EXPECT_EQ(ask.addresses()[0], v4(7));
}

TEST(Mdns, StaysWithFewMessages) {
  const lamp l;
  const reloco::array<mdns::service, 1> services{mdns::service{"Lamp", "_http._tcp", 80}};
  mdns::responder offer({"lamp", l.addresses.as_span()}, services.as_span());
  reloco::array<mdns::found_service, 4> room{};
  mdns::browser find("_http._tcp", room.as_span());
  std::uint64_t now = 0;
  ASSERT_TRUE(offer.start(at(now), 1));
  ASSERT_TRUE(find.start(at(now), 2));
  (void)run(now, 10000, offer, find);
  ASSERT_TRUE(find.services().size() == 1 && find.services()[0].is_ready());
  (void)find.take_change();
  const auto sent = run(now, 1800000, offer, find); // half an hour
  EXPECT_LT(sent.size(), 100U);
  EXPECT_GT(sent.size(), 20U);
  EXPECT_FALSE(find.take_change());
  EXPECT_TRUE(find.services()[0].is_ready());
}

TEST(Mdns, Leaves) {
  const lamp l;
  const reloco::array<mdns::service, 1> services{mdns::service{"Lamp", "_http._tcp", 80}};
  mdns::responder offer({"lamp", l.addresses.as_span()}, services.as_span());
  reloco::array<mdns::found_service, 4> room{};
  mdns::browser find("_http._tcp", room.as_span());
  std::uint64_t now = 0;
  ASSERT_TRUE(offer.start(at(now), 1));
  ASSERT_TRUE(find.start(at(now), 2));
  (void)run(now, 3000, offer, find);
  ASSERT_EQ(find.services().size(), 1U);
  offer.leave(at(now));
  EXPECT_FALSE(offer.finished());
  (void)run(now, 5000, offer, find);
  EXPECT_TRUE(offer.finished());
  EXPECT_FALSE(offer.deadline().has_value());
  EXPECT_EQ(find.services().size(), 0U);
}

TEST(Mdns, ForgetsWhatFellSilent) {
  const lamp l;
  const reloco::array<mdns::service, 1> services{mdns::service{"Lamp", "_http._tcp", 80}};
  mdns::responder offer({"lamp", l.addresses.as_span()}, services.as_span());
  reloco::array<mdns::found_service, 4> room{};
  mdns::browser find("_http._tcp", room.as_span());
  std::uint64_t now = 0;
  ASSERT_TRUE(offer.start(at(now), 1));
  ASSERT_TRUE(find.start(at(now), 2));
  (void)run(now, 3000, offer, find);
  ASSERT_TRUE(find.services().size() == 1 && find.services()[0].is_ready());
  (void)run(now, 125000, find);
  ASSERT_EQ(find.services().size(), 1U);
  EXPECT_FALSE(find.services()[0].is_ready()); // nobody says where it is any more
  (void)run(now, 4600000, find);
  EXPECT_EQ(find.services().size(), 0U);
}

TEST(Mdns, TakesAnotherNameIfItHasTo) {
  const lamp l;
  const reloco::array<socket_address, 1> other{v4(9)};
  const reloco::array<mdns::service, 1> first{mdns::service{"Lamp", "_http._tcp", 80}};
  const reloco::array<mdns::service, 1> second{mdns::service{"lamp", "_http._tcp", 81}};
  mdns::responder a({"lamp", l.addresses.as_span()}, first.as_span());
  mdns::responder b({"lamp", other.as_span()}, second.as_span());
  std::uint64_t now = 0;
  ASSERT_TRUE(a.start(at(now), 1));
  (void)run(now, 3000, a);
  ASSERT_TRUE(b.start(at(now), 2));
  (void)run(now, 9000, a, b);
  reloco::array<char, 63> host{};
  reloco::array<char, 63> name{};
  EXPECT_TRUE(a.is_ready() && b.is_ready());
  EXPECT_EQ(str(a.host_name(host.as_span())), "lamp");
  EXPECT_EQ(str(a.instance_name(0, name.as_span())), "Lamp");
  EXPECT_EQ(str(b.host_name(host.as_span())), "lamp-2");
  EXPECT_EQ(str(b.instance_name(0, name.as_span())), "lamp (2)");
}

TEST(Mdns, TwoAtOnce) {
  for (std::uint64_t seed = 0; seed < 20; ++seed) {
    const reloco::array<socket_address, 1> one{v4(8)};
    const reloco::array<socket_address, 1> other{v4(9)};
    mdns::responder a({"lamp", one.as_span()}, {});
    mdns::responder b({"lamp", other.as_span()}, {});
    std::uint64_t now = 0;
    ASSERT_TRUE(a.start(at(now), seed));
    ASSERT_TRUE(b.start(at(now), seed + 100));
    (void)run(now, 15000, a, b);
    reloco::array<char, 63> x{};
    reloco::array<char, 63> y{};
    EXPECT_TRUE(a.is_ready() && b.is_ready());
    EXPECT_NE(str(a.host_name(x.as_span())), str(b.host_name(y.as_span()))) << seed;
  }
}

TEST(Mdns, ManyServicesInSeveralMessages) {
  const lamp l;
  std::vector<std::string> names;
  for (int i = 0; i < 16; ++i) {
    names.push_back("Service with a name that is rather long, number " + std::to_string(i));
  }
  const std::string long_text(200, 't');
  const reloco::array<string_view, 2> text{string_view(long_text.data(), long_text.size()), "x"};
  reloco::array<mdns::service, 16> services{};
  for (std::size_t i = 0; i < services.size(); ++i) {
    services[i] = {string_view(names.at(i).data(), names.at(i).size()), "_http._tcp",
                   static_cast<std::uint16_t>(8000 + i), text.as_span()};
  }
  mdns::responder offer({"lamp", l.addresses.as_span()}, services.as_span());
  reloco::array<mdns::found_service, 20> room{};
  mdns::browser find("_http._tcp", room.as_span());
  std::uint64_t now = 0;
  ASSERT_TRUE(offer.start(at(now), 1));
  ASSERT_TRUE(find.start(at(now), 2));
  (void)run(now, 8000, offer, find);
  ASSERT_EQ(find.services().size(), 16U);
  for (const mdns::found_service &s : find.services()) {
    EXPECT_TRUE(s.is_ready());
    EXPECT_TRUE(s.text("x").has_value());
  }
}

TEST(Mdns, AnswersAUsualDnsClient) {
  const reloco::array<socket_address, 1> addresses{v4(7)};
  mdns::responder offer({"lamp", addresses.as_span()}, {});
  std::uint64_t now = 0;
  ASSERT_TRUE(offer.start(at(now), 1));
  (void)run(now, 3000, offer);
  reloco::array<std::byte, reloco::net::dns::max_query> query{};
  const auto n = reloco::net::dns::write_query(query.as_span(), 0x1234, "Lamp.local", reloco::net::dns::record_type::a);
  ASSERT_TRUE(n);
  buffer out{};
  const std::size_t size = offer.receive(query.as_span().first(*n), v4(3, 40000), at(now), out.as_span());
  ASSERT_NE(size, 0U);
  std::vector<socket_address> found;
  const auto keep = [&found](const socket_address &a) noexcept -> reloco::result<void> {
    found.push_back(a);
    return {};
  };
  const auto r = reloco::net::dns::read_response(out.as_span().first(size), query.as_span().first(*n), 80, keep);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->time_to_live, 10U);
  EXPECT_EQ(found, std::vector<socket_address>{v4(7, 80)});
  EXPECT_FALSE(offer.deadline().has_value()); // nothing for the group
  const auto other = reloco::net::dns::write_query(query.as_span(), 1, "camp.local", reloco::net::dns::record_type::a);
  ASSERT_TRUE(other);
  EXPECT_EQ(offer.receive(query.as_span().first(*other), v4(3, 40000), at(now), out.as_span()), 0U);
}

TEST(Mdns, TheBytes) {
  // The announcement, as RFC 6762 and 6763 want it.
  const reloco::array<socket_address, 1> addresses{v4(7)};
  const reloco::array<string_view, 1> text{"a=b"};
  const reloco::array<mdns::service, 1> services{mdns::service{"L", "_x._tcp", 258, text.as_span()}};
  mdns::responder offer({"h", addresses.as_span()}, services.as_span());
  std::uint64_t now = 0;
  ASSERT_TRUE(offer.start(at(now), 1));
  const auto sent = run(now, 3000, offer);
  ASSERT_EQ(sent.size(), 5U); // three questions, 250 ms apart, and two announcements after a second
  EXPECT_EQ(sent.at(1).when - sent.at(0).when, 250U);
  EXPECT_EQ(sent.at(3).when - sent.at(2).when, 250U);
  EXPECT_EQ(sent.at(4).when - sent.at(3).when, 1000U);
  const auto hex = [](const std::vector<std::byte> &bytes) {
    std::string out(bytes.size() * 2, ' ');
    RELOCO_UNSAFE("the string's own characters") {
      EXPECT_TRUE(reloco::hex_encode(view(bytes), span<char>(out.data(), out.size())));
    }
    return out;
  };
  EXPECT_EQ(hex(sent.at(0).bytes),
            "000000000002000000020000"         // two questions, two records of what will be
            "0168056c6f63616c0000ff8001"       // h.local, any, alone
            "014c025f78045f746370c00e00ff8001" // L._x._tcp.local
            "c00c0001000100000078"             // A
            "0004c0000207"
            "c0190021000100000078" // SRV
            "0008000000000102c00c");
  EXPECT_EQ(hex(sent.at(3).bytes), "000084000000000500000000"
                                   "0168056c6f63616c00000180010000007800" // h.local A
                                   "04c0000207"
                                   "025f78045f746370c00e000c000100001194" // _x._tcp.local PTR
                                   "0004014cc023"
                                   "c0370021800100000078" // SRV
                                   "0008000000000102c00c"
                                   "c0370010800100001194" // TXT
                                   "000403613d62"
                                   "095f7365727669636573075f646e732d7364045f756470c00e000c000100001194" // the types
                                   "0002c023");
}

TEST(Mdns, NotPossible) {
  const reloco::array<string_view, 1> empty{""};
  const std::string long_name(64, 'n');
  const string_view too_long(long_name.data(), long_name.size());
  const auto refuses = [](const mdns::host &h, const mdns::service &s) {
    const reloco::array<mdns::service, 1> services{s};
    mdns::responder r(h, services.as_span());
    const auto done = r.start(at(0), 1);
    return !done && done.error() == error::invalid_argument && r.finished();
  };
  const mdns::service good{"a", "_a._tcp", 1};
  EXPECT_FALSE(refuses({"h", {}}, good));
  EXPECT_TRUE(refuses({"", {}}, good));
  EXPECT_TRUE(refuses({"h.local", {}}, good));
  EXPECT_TRUE(refuses({too_long, {}}, good));
  EXPECT_TRUE(refuses({"h", {}}, {"", "_a._tcp", 1}));
  EXPECT_TRUE(refuses({"h", {}}, {too_long, "_a._tcp", 1}));
  EXPECT_TRUE(refuses({"h", {}}, {"a", "_a._tcp", 1, empty.as_span()}));
  for (const string_view type : {"", "_a", "a._tcp", "_a._sctp", "_._tcp", "_a._tcp.local"}) {
    EXPECT_TRUE(refuses({"h", {}}, {"a", type, 1}));
    mdns::browser b(type, {});
    EXPECT_EQ(b.start(at(0), 1).error(), error::invalid_argument);
  }
  mdns::host_query q("a.b.local");
  EXPECT_EQ(q.start(at(0), 1).error(), error::invalid_argument);
}

#if RELOCO_IO_HAS_SOCKETS

namespace {

namespace io = reloco::io;
using reactor = io::reactor;

/** On the loopback interface, so that nothing leaves this machine. */
class IoMdns : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(r.open());
    if (!io::mdns_socket(ipv4_address::loopback())) {
      GTEST_SKIP() << "no multicast here";
    }
  }
  static reloco::net::udp_socket socket() {
    auto s = io::mdns_socket(ipv4_address::loopback());
    EXPECT_TRUE(s);
    return std::move(*s);
  }
  reactor r;
};

struct seen {
  int ends{0};
  error end{};
  bool ready{false};
  std::size_t most{0};
  std::size_t now{0};
};

} // namespace

TEST_F(IoMdns, OffersFindsAndLeaves) {
  const auto ours = socket();
  const auto theirs = socket();
  const reloco::array<socket_address, 1> addresses{v4(7)};
  const reloco::array<mdns::service, 1> services{mdns::service{"Lamp", "_reloco-test._tcp", 80}};
  mdns::responder offer(mdns::host{"reloco-test", addresses.as_span()}, services.as_span());
  reloco::array<mdns::found_service, 4> room{};
  mdns::browser find("_reloco-test._tcp", room.as_span());
  const test_cell<seen> a{};
  const test_cell<seen> b{};
  io::mdns_runner<reactor, mdns::responder> offering(r);
  io::mdns_runner<reactor, mdns::browser> finding(r);
  offering.start(
      ours, offer, 1, [&a](mdns::responder &o) noexcept { a->ready = o.is_ready(); },
      [&a](const reloco::result<void> &end) noexcept {
        ++a->ends;
        a->end = end ? error{} : end.error();
      });
  finding.start(
      theirs, find, 2,
      [&b](mdns::browser &f) noexcept {
        b->now = f.services().size();
        b->most = std::max(b->most, b->now);
        b->ready = b->ready || (b->now == 1 && f.services()[0].is_ready());
      },
      [&b](const reloco::result<void> &end) noexcept {
        ++b->ends;
        b->end = end ? error{} : end.error();
      });
  for (int i = 0; i < 1000 && !b->ready; ++i) {
    ASSERT_TRUE(r.run_for(duration::from_millis(10)));
  }
  if (!a->ready || !b->ready) {
    GTEST_SKIP() << "multicast does not come back on this machine's loopback interface";
  }
  EXPECT_EQ(b->most, 1U);
  offering.leave();
  for (int i = 0; i < 1000 && b->now != 0; ++i) {
    ASSERT_TRUE(r.run_for(duration::from_millis(10)));
  }
  EXPECT_EQ(b->now, 0U);
  EXPECT_EQ(a->ends, 1);
  EXPECT_EQ(a->end, error{});
  EXPECT_FALSE(offering.busy());
  finding.cancel();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(b->ends, 1);
  EXPECT_EQ(b->end, error::operation_canceled);
}

TEST_F(IoMdns, Ends) {
  const auto ours = socket();
  const test_cell<seen> o{};
  const auto into = [&o](const reloco::result<void> &end) noexcept {
    ++o->ends;
    o->end = end ? error{} : end.error();
  };
  const auto nothing = [](mdns::host_query &) noexcept {};
  const reactor::cancel_signal stop(r);
  {
    mdns::host_query wrong("a.b");
    io::mdns_runner<reactor, mdns::host_query> runner(r);
    runner.start(ours, wrong, 1, nothing, into);
    ASSERT_TRUE(r.run());
    EXPECT_EQ(o->end, error::invalid_argument);
  }
  mdns::host_query ask("reloco-nobody");
  mdns::host_query other("reloco-nobody.local");
  io::mdns_runner<reactor, mdns::host_query> runner(r);
  runner.start(ours, ask, 1, nothing, into, stop);
  ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  EXPECT_EQ(o->ends, 1);
  (void)stop.emit();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(o->ends, 2);
  EXPECT_EQ(o->end, error::operation_canceled);
  runner.start(ours, other, 1, nothing, into);
  runner.leave();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(o->ends, 3);
  EXPECT_EQ(o->end, error{});
}

#if RELOCO_HAS_COROUTINES
namespace {
reloco::task<void> look(const reactor &r, const reloco::net::udp_socket &s, const test_cell<seen> &o,
                        const reactor::cancel_signal &stop) {
  mdns::host_query ask("reloco-nobody");
  const auto end = co_await io::mdns_run(r, s, ask, 1, [](mdns::host_query &) noexcept {}, stop);
  ++o->ends;
  o->end = end ? error{} : end.error();
}
} // namespace
TEST_F(IoMdns, Coroutine) {
  const auto ours = socket();
  const test_cell<seen> o{};
  const reactor::cancel_signal stop(r);
  ASSERT_TRUE(io::spawn(r, look(r, ours, o, stop)));
  ASSERT_TRUE(run_ready(r, duration::from_millis(5)));
  EXPECT_EQ(o->ends, 0);
  (void)stop.emit();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(o->ends, 1);
  EXPECT_EQ(o->end, error::operation_canceled);
}
#endif

#endif // RELOCO_IO_HAS_SOCKETS
