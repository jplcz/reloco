// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/doip.hpp>
#include <reloco/lin.hpp>
#include <reloco/uds.hpp>

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace {

using reloco::array;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::span;
namespace lin = reloco::lin;
namespace doip = reloco::doip;

using bytes = std::vector<std::byte>;
bytes make(std::initializer_list<unsigned> values) {
  bytes out;
  for (const unsigned v : values) {
    out.push_back(static_cast<std::byte>(v));
  }
  return out;
}
span<const std::byte> view(const bytes &b RELOCO_LIFETIMEBOUND) { return {b.data(), b.size()}; }
bytes copy(span<const std::byte> s) {
  bytes out;
  for (const std::byte b : s) {
    out.push_back(b);
  }
  return out;
}

// ---- LIN

TEST(Lin, IdsAndChecksums) {
  static_assert(lin::protect(0x00) == std::byte{0x80} && lin::protect(0x3C) == std::byte{0x3C});
  static_assert(lin::protect(0x3D) == std::byte{0x7D} && lin::protect(0x4A) == lin::protect(0x0A));
  unsigned good = 0;
  for (unsigned v = 0; v < 256; ++v) {
    const auto id = lin::id_of(static_cast<std::byte>(v));
    good += id.has_value() ? 1U : 0U;
    EXPECT_TRUE(!id || *id == (v & 0x3FU));
  }
  EXPECT_EQ(good, 64U);
  // The example of the specification: 0x4A, 0x55, 0x93, 0xE5 gives 0xE6.
  const bytes data = make({0x4A, 0x55, 0x93, 0xE5});
  EXPECT_EQ(lin::checksum(0, view(data), lin::checksum_kind::classic), std::byte{0xE6});
  const bytes with_id = make({0x80, 0x4A, 0x55, 0x93, 0xE5});
  EXPECT_EQ(lin::checksum(0, view(data)), lin::checksum(0, view(with_id), lin::checksum_kind::classic));
  EXPECT_EQ(lin::checksum(0x3C, view(data)), std::byte{0xE6});
  EXPECT_EQ(lin::frame_time(8, 19'200).as_micros(), 9041U); // 124 bits and 40 %
}

TEST(Lin, Frames) {
  lin::node commander;
  lin::node door;
  ASSERT_TRUE(commander.on_break());
  ASSERT_TRUE(door.on_break());
  auto to_all = [&](std::byte b) {
    const auto c = commander.push(b);
    const auto d = door.push(b);
    EXPECT_TRUE(c && d);
    return d ? d->what : lin::event::nothing;
  };
  const auto head = lin::header_of(0x12);
  EXPECT_EQ(to_all(head[0]), lin::event::nothing);
  EXPECT_EQ(to_all(head[1]), lin::event::header);
  const bytes state = make({1, 2, 3});
  EXPECT_FALSE(commander.expect(9));
  EXPECT_TRUE(commander.expect(3));
  EXPECT_FALSE(commander.expect(3));
  const bytes wire = copy(door.publish(view(state)));
  ASSERT_EQ(wire.size(), 4U);
  std::size_t n = 0;
  for (const std::byte b : wire) {
    const auto d = door.push(b);
    ASSERT_TRUE(d);
    EXPECT_EQ(d->what, ++n == 4 ? lin::event::sent : lin::event::nothing);
    const auto c = commander.push(b);
    ASSERT_TRUE(c);
    EXPECT_EQ(c->what, n == 4 ? lin::event::received : lin::event::nothing);
    if (n == 4) {
      EXPECT_EQ(c->id, 0x12);
      EXPECT_EQ(copy(c->data), state);
    }
  }
  EXPECT_TRUE(door.publish(view(state)).empty()); // too late
  EXPECT_TRUE(commander.on_break());
}

TEST(Lin, Damage) {
  lin::node bus;
  EXPECT_TRUE(bus.push(std::byte{0x12})); // before the first break
  ASSERT_TRUE(bus.on_break());
  EXPECT_EQ(bus.push(std::byte{0x54}).error(), error::protocol_error);
  EXPECT_TRUE(bus.push(std::byte{0x55}));
  ASSERT_TRUE(bus.on_break());
  EXPECT_TRUE(bus.push(lin::sync));
  EXPECT_EQ(bus.push(std::byte{0x00}).error(), error::protocol_error);

  const auto begin = [](lin::node &n) {
    EXPECT_TRUE(n.push(lin::sync));
    EXPECT_TRUE(n.push(lin::protect(5)));
  };
  ASSERT_TRUE(bus.on_break());
  begin(bus);
  ASSERT_TRUE(bus.expect(1));
  EXPECT_TRUE(bus.push(std::byte{1}));
  EXPECT_EQ(bus.push(std::byte{1}).error(), error::bad_message);
  EXPECT_TRUE(bus.on_break());
  begin(bus);
  ASSERT_TRUE(bus.expect(2));
  EXPECT_TRUE(bus.push(std::byte{1}));
  EXPECT_EQ(bus.on_break().error(), error::timed_out);
  begin(bus);
  const bytes one = make({7});
  EXPECT_EQ(bus.publish(view(one)).size(), 2U);
  EXPECT_EQ(bus.push(std::byte{3}).error(), error::io_error);
  EXPECT_TRUE(bus.on_break());
}

TEST(Lin, Schedule) {
  constexpr array<lin::slot, 2> table{{{1, duration::from_millis(10)}, {2, duration::from_millis(20)}}};
  constexpr array<lin::slot, 1> other{{{9, duration::from_millis(5)}}};
  lin::schedule plan(table.as_span());
  const instant start = instant::now();
  const auto at = [start](unsigned ms) { return start + duration::from_millis(ms); };
  EXPECT_FALSE(plan.next().has_value());
  EXPECT_EQ(plan.due(at(0)), 1);
  EXPECT_FALSE(plan.due(at(9)).has_value());
  EXPECT_EQ(plan.due(at(12)), 2);
  EXPECT_FALSE(plan.due(at(31)).has_value());
  EXPECT_EQ(plan.next(), at(32));
  EXPECT_EQ(plan.due(at(32)), 1);
  plan.change(other.as_span());
  EXPECT_FALSE(plan.due(at(41)).has_value());
  EXPECT_EQ(plan.due(at(42)), 9);
  EXPECT_EQ(plan.due(at(47)), 9);
  lin::schedule none({});
  EXPECT_FALSE(none.due(start).has_value());
}

// ---- DoIP

doip::message parse(span<const std::byte> in RELOCO_LIFETIMEBOUND) {
  const auto m = doip::read(in);
  EXPECT_TRUE(m && m->has_value());
  doip::message out;
  if (m && m->has_value()) {
    out = **m;
  }
  EXPECT_EQ(out.size, in.size());
  return out;
}
doip::vehicle car() {
  doip::vehicle v;
  std::size_t i = 0;
  for (const char c : std::string("WVWZZZ1JZXW000001")) {
    v.vin[i++] = c;
  }
  v.address = 0x1000;
  v.eid.as_span().fill(std::byte{0xAB});
  return v;
}

TEST(Doip, Header) {
  array<std::byte, 64> room{};
  const auto sent = doip::ask_identity(room.as_span());
  ASSERT_TRUE(sent);
  EXPECT_EQ(copy(*sent), make({0xFF, 0x00, 0x00, 0x01, 0, 0, 0, 0}));
  for (std::size_t n = 0; n < sent->size(); ++n) {
    const auto part = doip::read(sent->first(n));
    ASSERT_TRUE(part);
    EXPECT_FALSE(part->has_value());
  }
  const bytes wrong = make({2, 2});
  EXPECT_EQ(doip::read(view(wrong)).error(), error::bad_message);
  const bytes large = make({2, 0xFD, 0x80, 1, 0xFF, 0xFF, 0xFF, 0xFF});
  EXPECT_EQ(doip::read(view(large)).error(), error::message_too_large);
  EXPECT_EQ(doip::ask_identity(room.as_span().first(7)).error(), error::capacity_exceeded);
}

TEST(Doip, Identity) {
  const auto v = car();
  array<std::byte, 64> ask{};
  array<std::byte, 64> say{};
  auto other = v.vin;
  other[0] = 'X';
  auto answered = [&](const doip::bytes_to_send &question) {
    EXPECT_TRUE(question);
    const auto a = doip::answer_datagram(parse(*question), v, {}, say.as_span());
    EXPECT_TRUE(a);
    return a ? copy(*a) : bytes();
  };
  EXPECT_TRUE(answered(doip::ask_identity(ask.as_span(), other)).empty());
  EXPECT_TRUE(answered(doip::ask_identity(ask.as_span(), v.gid)).empty());
  EXPECT_EQ(answered(doip::ask_identity(ask.as_span(), v.eid)).size(), 40U);
  EXPECT_EQ(answered(doip::ask_identity(ask.as_span(), v.vin)).size(), 40U);
  const bytes a = answered(doip::ask_identity(ask.as_span()));
  const auto got = doip::vehicle::read(parse(view(a)));
  ASSERT_TRUE(got);
  EXPECT_TRUE(got->vin == v.vin && got->eid == v.eid && got->gid == v.gid);
  EXPECT_EQ(got->address, 0x1000);
  const bytes status = make({3, 0xFC, 0x40, 1, 0, 0, 0, 0});
  EXPECT_EQ(answered(view(status)), make({3, 0xFC, 0x40, 2, 0, 0, 0, 3, 0, 1, 0}));
  const bytes power = make({2, 0xFD, 0x40, 3, 0, 0, 0, 0});
  EXPECT_EQ(answered(view(power)), make({2, 0xFD, 0x40, 4, 0, 0, 0, 1, 1}));
  EXPECT_TRUE(answered(view(a)).empty());
  EXPECT_EQ(doip::vehicle::read(parse(view(power))).error(), error::invalid_argument);
}

TEST(Doip, Conversation) {
  array<std::byte, 128> up{};
  array<std::byte, 128> down{};
  array<std::byte, 128> more{};
  doip::tester t(0x0E80, 0x1000);
  doip::entity v(0x1000);
  const bytes request = make({0x22, 0xF1, 0x90});
  EXPECT_EQ(t.ask(view(request), up.as_span()).error(), error::invalid_state);
  EXPECT_EQ(v.answer(view(request), down.as_span()).error(), error::invalid_state);

  const auto hello = t.activate(up.as_span());
  ASSERT_TRUE(hello);
  EXPECT_EQ(copy(*hello), make({2, 0xFD, 0, 5, 0, 0, 0, 7, 0x0E, 0x80, 0, 0, 0, 0, 0}));
  const auto welcome = v.take(parse(*hello), down.as_span());
  ASSERT_TRUE(welcome);
  EXPECT_EQ(welcome->what, doip::event::active);
  EXPECT_EQ(v.peer(), 0x0E80);
  const auto known = t.take(parse(welcome->send), more.as_span());
  ASSERT_TRUE(known);
  EXPECT_EQ(known->what, doip::event::active);

  const auto ask = t.ask(view(request), up.as_span());
  ASSERT_TRUE(ask);
  const auto got = v.take(parse(*ask), down.as_span());
  ASSERT_TRUE(got);
  EXPECT_EQ(got->what, doip::event::diagnostic);
  EXPECT_EQ(copy(got->data), request);
  EXPECT_EQ(copy(got->send), make({2, 0xFD, 0x80, 2, 0, 0, 0, 5, 0x10, 0, 0x0E, 0x80, 0}));
  const auto receipt = t.take(parse(got->send), more.as_span());
  ASSERT_TRUE(receipt);
  EXPECT_EQ(receipt->what, doip::event::accepted);
  const bytes value = make({0x62, 0xF1, 0x90, 'V'});
  const auto answer = v.answer(view(value), down.as_span());
  ASSERT_TRUE(answer);
  const auto end = t.take(parse(*answer), more.as_span());
  ASSERT_TRUE(end);
  EXPECT_EQ(end->what, doip::event::diagnostic);
  EXPECT_EQ(end->from, 0x1000);
  EXPECT_TRUE(reloco::uds::check_answer(view(request), end->data));

  const auto alive = v.alive_check(down.as_span());
  ASSERT_TRUE(alive);
  const auto here = t.take(parse(*alive), more.as_span());
  ASSERT_TRUE(here);
  EXPECT_EQ(copy(here->send), make({2, 0xFD, 0, 8, 0, 0, 0, 2, 0x0E, 0x80}));
  const auto quiet = v.take(parse(here->send), up.as_span());
  ASSERT_TRUE(quiet);
  EXPECT_TRUE(quiet->send.empty());
}

TEST(Doip, Refusals) {
  array<std::byte, 64> up{};
  array<std::byte, 64> down{};
  doip::entity v(0x1000);
  doip::tester first(0x0E80, 0x2000);
  doip::tester second(0x0E81, 0x1000);
  // Tells @p to what @p m leads to at the vehicle.
  auto error_of = [&](doip::tester &to, const doip::bytes_to_send &m) {
    EXPECT_TRUE(m);
    const auto e = v.take(parse(*m), down.as_span());
    EXPECT_TRUE(e);
    if (!e) {
      return error{};
    }
    array<std::byte, 64> room{};
    const auto r = to.take(parse(e->send), room.as_span());
    error out{};
    if (!r) {
      out = r.error();
    }
    return out;
  };
  EXPECT_EQ(error_of(first, first.activate(up.as_span(), 0xE0)), error::permission_denied);
  EXPECT_EQ(first.reason(), 0x06);
  EXPECT_FALSE(first.is_active());
  EXPECT_EQ(error_of(first, first.activate(up.as_span())), error{});
  EXPECT_EQ(error_of(second, second.activate(up.as_span())), error::permission_denied);
  EXPECT_EQ(second.reason(), 0x02);
  const bytes request = make({0x3E, 0});
  auto ask = first.ask(view(request), up.as_span());
  EXPECT_EQ(error_of(first, ask), error::permission_denied);
  EXPECT_EQ(first.reason(), 0x03);
  first.set_target(0xE400);
  ask = first.ask(view(request), up.as_span());
  EXPECT_EQ(error_of(first, ask), error{});
  EXPECT_EQ(error_of(first, doip::ask_identity(up.as_span())), error::permission_denied);
  EXPECT_EQ(first.reason(), 0x01);
  const bytes empty = make({2, 0xFD, 0x80, 1, 0, 0, 0, 4, 0x0E, 0x80, 0x10, 0});
  EXPECT_EQ(error_of(first, view(empty)), error::permission_denied);
  EXPECT_EQ(first.reason(), 0x04);
  const bytes short_one = make({2, 0xFD, 0, 6, 0, 0, 0, 1, 0});
  EXPECT_EQ(first.take(parse(view(short_one)), up.as_span()).error(), error::bad_message);
}

} // namespace
