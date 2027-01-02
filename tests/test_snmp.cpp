// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// snmp.hpp: requests made elsewhere, and those of a manager made here. Built without a crypto library and with some.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/der.hpp>
#include <reloco/snmp.hpp>

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

namespace snmp = reloco::snmp;
namespace der = reloco::der;
using reloco::array;
using reloco::duration;
using reloco::error;
using reloco::optional;
using reloco::span;
using reloco::string_view;
using snmp::oid;
using snmp::status;
using snmp::type;
using snmp::value;
using bytes = std::vector<std::byte>;

// Made with Python: the password is "maplesyrup", and the engine that of engine_id_from_mac(9, 02:00:00:00:00:07).
constexpr const char *key_in_hex = "e4b38e716d7fb829705fdb749fb96466793374416b485105124eff5475d51471";
constexpr const char *get_2c =
    "303402010104067075626c6963a02702014d020100020100301c300c06082b060102010101000500300c06082b0601020101"
    "09000500";
constexpr const char *discover =
    "3039020103300f02021092020300ffe30401040201030410300e0400020100020100040004000400301104000400a00b0201"
    "4d0201000201003000";
constexpr const char *signed_get =
    "307e020103300f02021092020300ffe3040105020103043c303a040b8000000903020000000007020103020203e804086f70"
    "657261746f720418d3e9a5cfa919fe8f0bf06f5eea97eb18d2b30a0762a1dc3f0400302a040b800000090302000000000704"
    "00a01902014d020100020100300e300c06082b060102010101000500";
constexpr const char *late_get =
    "307e020103300f02021092020300ffe3040105020103043c303a040b8000000903020000000007020103020202bc04086f70"
    "657261746f7204186f4b54ec4b87c060a2bdde515a453f940e9ecbc8dea29afb0400302a040b800000090302000000000704"
    "00a01902014d020100020100300e300c06082b060102010101000500";

span<const std::byte> view(const bytes &b RELOCO_LIFETIMEBOUND) { return {b.data(), b.size()}; }
span<std::byte> room(bytes &b RELOCO_LIFETIMEBOUND) { return {b.data(), b.size()}; }
bytes to_bytes(span<const std::byte> s) {
  bytes b;
  for (const std::byte v : s) {
    b.push_back(v);
  }
  return b;
}
bytes from_hex(const char *text) {
  bytes b;
  RELOCO_UNSAFE("a literal of pairs of digits") {
    for (; *text != 0; text += 2) {
      const char pair[3] = {text[0], text[1], 0};
      b.push_back(static_cast<std::byte>(std::strtoul(pair, nullptr, 16)));
    }
  }
  return b;
}
std::string to_text(span<const std::byte> s) {
  std::string t;
  for (const std::byte v : s) {
    t += std::to_integer<char>(v);
  }
  return t;
}

constexpr oid system_group = oid::of(1, 3, 6, 1, 2, 1, 1);
constexpr oid table = oid::of(1, 3, 6, 1, 4, 1, 9, 5);

/** A few scalars, and a table with 2 columns and 20 rows. */
struct RELOCO_OWNER mib {
  mib() {
    for (const unsigned i : {1U, 3U, 4U, 6U}) {
      names.push_back(system_group / i / 0);
    }
    for (unsigned column = 1; column < 3; ++column) {
      for (unsigned row = 1; row <= 20; ++row) {
        names.push_back(table / column / row);
      }
    }
  }
  [[nodiscard]] bool next(oid &name) const noexcept {
    return snmp::next_of(span<const oid>(names.data(), names.size()), name);
  }
  [[nodiscard]] value get(const oid &name) const noexcept RELOCO_LIFETIMEBOUND {
    if (name == system_group / 1 / 0) {
      return value::text("a pump");
    }
    if (name == system_group / 3 / 0) {
      return value::counter64(~std::uint64_t{0});
    }
    if (name == system_group / 4 / 0) {
      return value::octets(view(contact));
    }
    if (name == system_group / 6 / 0) {
      return value::integer(volume);
    }
    if (name.starts_with(table) && name.size() == table.size() + 2) {
      return value::gauge(name.numbers()[table.size()] * 100 + name.numbers()[table.size() + 1]);
    }
    return value::missing();
  }
  status set(const oid &name, const value &v, bool commit) noexcept {
    calls += commit ? 'c' : 't';
    if (name == system_group / 4 / 0) {
      if (v.type != type::octets) {
        return status::wrong_type;
      }
      contact = commit ? to_bytes(v.bytes) : contact;
      return status::good;
    }
    if (name == system_group / 6 / 0) {
      if (v.type != type::integer || v.number > 100) {
        return status::wrong_value;
      }
      volume = commit ? static_cast<std::int32_t>(v.number) : volume;
      return status::good;
    }
    return status::not_writable;
  }
  std::vector<oid> names{};
  bytes contact{};
  std::int32_t volume{-129};
  std::string calls{};
};

struct item {
  oid name{};
  value what{};
};
/** Writes the variables of a request, the last one first. */
void put_items(der::writer &w, const std::vector<item> &items) {
  const std::size_t from = w.size();
  for (std::size_t i = items.size(); i-- != 0;) {
    const std::size_t one = w.size();
    array<std::byte, 300> buffer{};
    const value &v = items.at(i).what;
    if (v.type == type::integer) {
      w.integer(v.number);
    } else {
      w.value(static_cast<der::tag>(v.type), v.bytes);
    }
    snmp::detail::writer name(buffer.as_span());
    name.name(items.at(i).name.numbers());
    w.raw(name.written());
    w.wrap(der::tag::sequence, one);
  }
  w.wrap(der::tag::sequence, from);
}
bytes request(int version, string_view community, std::uint8_t kind, const std::vector<item> &items, int first = 0,
              int second = 0) {
  bytes out(4000);
  der::writer w(room(out));
  put_items(w, items);
  w.integer(second);
  w.integer(first);
  w.integer(77);
  w.wrap(static_cast<der::tag>(kind));
  w.value(der::tag::octet_string, community.as_bytes());
  w.integer(version);
  w.wrap(der::tag::sequence);
  const auto done = w.finish();
  EXPECT_TRUE(done);
  return done ? to_bytes(*done) : bytes();
}

/** An answer: "error index: value value ..". */
std::string read_pdu(span<const std::byte> all, std::uint8_t kind = 0xA2) {
  snmp::detail::reader in(all);
  const auto pdu = in.next(kind);
  if (!pdu.has_value() || !in.at_end()) {
    return "no answer";
  }
  snmp::detail::reader p(*pdu);
  const auto id = p.integer();
  const auto what = p.integer();
  const auto where = p.integer();
  const auto list = p.next(0x30);
  if (!id.has_value() || !what.has_value() || !where.has_value() || !list.has_value() || !p.at_end()) {
    return "malformed";
  }
  std::string s = std::to_string(*what) + " " + std::to_string(*where) + ":";
  snmp::detail::reader items(*list);
  while (!items.at_end()) {
    snmp::detail::reader one(items.next(0x30).value_or(span<const std::byte>()));
    const auto name = one.next(0x06);
    oid n;
    const auto v = one.next();
    if (!name.has_value() || !snmp::detail::reader::name(*name, n) || !v.has_value()) {
      return s + " malformed";
    }
    if (n.starts_with(table) && n.size() == table.size() + 2) {
      s += " [" + std::to_string(n.numbers()[table.size()]) + "." + std::to_string(n.numbers()[table.size() + 1]) + "]";
    }
    s += " ";
    if (v->tag == 0x04) {
      s += "'" + to_text(v->content) + "'";
    } else if (v->tag == 0x06) {
      s += "oid";
    } else if (v->tag == 0x05 || v->tag >= 0x80) {
      EXPECT_TRUE(v->content.empty());
      if (v->tag == 0x05) {
        s += "null";
      } else if (v->tag == 0x82) {
        s += "end";
      } else {
        s += "none";
      }
    } else {
      const auto number = snmp::detail::reader::number(v->content, v->tag == 0x02);
      s += number.has_value() ? std::to_string(static_cast<std::uint64_t>(*number)) : "?";
    }
  }
  return s;
}
std::string read_answer(span<const std::byte> all) {
  snmp::detail::reader in(all);
  snmp::detail::reader body(in.next(0x30).value_or(span<const std::byte>()));
  (void)body.integer();
  (void)body.next(0x04);
  span<const std::byte> rest = all.last(body.left());
  return read_pdu(rest);
}

class SnmpTest : public ::testing::Test {
protected:
  SnmpTest() {
    options.read_community = "public";
    options.write_community = "private";
    options.engine_id = engine.as_span();
    options.boots = 3;
    options.users = users.as_span();
    const auto k = snmp::key_from_password("maplesyrup", engine.as_span());
    EXPECT_TRUE(k);
    if (k) {
      operator_key = *k;
    }
  }
  std::string ask(const bytes &q, std::size_t size = 1400) {
    bytes in = q;
    bytes out(size);
    snmp::agent agent(options);
    const std::size_t n = agent.handle(room(in), room(out), things, duration::from_secs(1000));
    return n == 0 ? "silence" : read_answer(view(out).first(n));
  }
  mib things{};
  array<std::byte, 11> engine{snmp::engine_id_from_mac(9, {{2, 0, 0, 0, 0, 7}})};
  reloco::sha256_digest operator_key{};
  array<snmp::user, 3> users{{{"operator", operator_key.as_span(), {}, true},
                              {"guest", {}, {}, false},
                              {"spy", operator_key.as_span(), operator_key.as_span().first(16), false}}};
  snmp::options options{};
};

TEST(Snmp, Names) {
  constexpr oid a = oid::of(1, 3, 6);
  static_assert(a < a / 0 && a / 0 < a / 1 && (a / 1).starts_with(a) && !a.starts_with(a / 1));
  const auto parsed = oid::parse("1.3.6.4294967295");
  ASSERT_TRUE(parsed);
  EXPECT_EQ(*parsed, a / 0xFFFFFFFFU);
  for (const string_view bad : {"", ".", "1.", ".1", "1..2", "1.x", "1.4294967296", "1 2"}) {
    EXPECT_FALSE(oid::parse(bad)) << bad.to_std();
  }
  oid full;
  for (std::size_t i = 0; i < snmp::max_oid; ++i) {
    EXPECT_TRUE(full.add(1));
  }
  EXPECT_FALSE(full.add(1));
  const array<oid, 2> sorted{a, a / 2};
  oid name;
  EXPECT_TRUE(snmp::next_of(sorted.as_span(), name));
  EXPECT_EQ(name, a);
  name = a / 1 / 5;
  EXPECT_TRUE(snmp::next_of(sorted.as_span(), name));
  EXPECT_EQ(name, a / 2);
  EXPECT_FALSE(snmp::next_of(sorted.as_span(), name));
}

TEST(Snmp, Numbers) {
  // As ASN.1 wants them: the shortest form that keeps the sign.
  const auto written = [](std::int64_t v, bool with_sign) {
    bytes b(12);
    snmp::detail::writer w(room(b));
    w.number(0x02, v, with_sign);
    return to_bytes(w.written());
  };
  for (const std::int64_t v :
       {0LL, 1LL, 127LL, 128LL, 255LL, 256LL, -1LL, -128LL, -129LL, 65535LL, 0x7FFFFFFFLL, -0x80000000LL}) {
    bytes b(12);
    der::writer w(room(b));
    w.integer(v);
    const auto good = w.finish();
    ASSERT_TRUE(good);
    EXPECT_EQ(written(v, true), to_bytes(*good)) << v;
  }
  EXPECT_EQ(written(-1, false), from_hex("020900ffffffffffffffff"));
}

TEST_F(SnmpTest, Get) {
  bytes in = from_hex(get_2c);
  bytes out(484);
  snmp::agent agent(options);
  const std::size_t n = agent.handle(room(in), room(out), things, duration::from_secs(1));
  EXPECT_EQ(to_bytes(view(out).first(n)), from_hex("308200420201010406"
                                                   "7075626c6963"
                                                   "a282003302014d0201000201003082002630820012"
                                                   "06082b06010201010100"
                                                   "0406612070756d703082000c06082b060102010109008000"));
  EXPECT_EQ(read_answer(view(out).first(n)), "0 0: 'a pump' none");
  EXPECT_EQ(ask(request(1, "public", 0xA0, {{system_group / 3 / 0, {}}, {system_group / 6 / 0, {}}})),
            "0 0: 18446744073709551615 18446744073709551487");
  EXPECT_EQ(ask(request(1, "publi", 0xA0, {{system_group / 1 / 0, {}}})), "silence");
  EXPECT_EQ(ask(request(1, "", 0xA0, {{system_group / 1 / 0, {}}})), "silence");
  EXPECT_EQ(ask(request(2, "public", 0xA0, {{system_group / 1 / 0, {}}})), "silence");
  EXPECT_EQ(ask(request(1, "public", 0xA2, {{system_group / 1 / 0, {}}})), "silence");
  options.read_community = string_view();
  EXPECT_EQ(ask(request(1, "public", 0xA0, {})), "silence");
  EXPECT_EQ(ask(request(1, "", 0xA0, {})), "silence");
}

TEST_F(SnmpTest, Next) {
  EXPECT_EQ(ask(request(1, "public", 0xA1, {{system_group, {}}, {system_group / 6 / 0, {}}, {table / 2 / 20, {}}})),
            "0 0: 'a pump' [1.1] 101 [2.20] end");
  // Version 1 has no 64-bit counters, so it does not hear of them, and no values that are missing.
  EXPECT_EQ(ask(request(0, "public", 0xA1, {{system_group / 1 / 0, {}}})), "0 0: ''");
  EXPECT_EQ(ask(request(0, "public", 0xA0, {{system_group / 1 / 0, {}}, {system_group / 3 / 0, {}}})),
            "2 2: null null");
  EXPECT_EQ(ask(request(0, "public", 0xA1, {{table / 2 / 20, {}}})), "2 1: [2.20] null");
}

TEST_F(SnmpTest, Bulk) {
  EXPECT_EQ(ask(request(1, "public", 0xA5, {{system_group, {}}, {table / 1, {}}, {table / 2 / 18, {}}}, 1, 4)),
            "0 0: 'a pump' [1.1] 101 [2.19] 219 [1.2] 102 [2.20] 220 [1.3] 103 [2.20] end [1.4] 104 [2.20] end");
  EXPECT_EQ(ask(request(1, "public", 0xA5, {{table / 2 / 20, {}}}, 0, 1000)), "0 0: [2.20] end"); // nothing comes again
  EXPECT_EQ(ask(request(1, "public", 0xA5, {{system_group, {}}, {table, {}}}, 1, 0)), "0 0: 'a pump'");
  EXPECT_EQ(ask(request(1, "public", 0xA5, {{system_group, {}}}, 5, 5)), "0 0: 'a pump'");
  // As many as fit.
  EXPECT_EQ(ask(request(1, "public", 0xA5, {{table, {}}}, 0, 1000), 100), "0 0: [1.1] 101 [1.2] 102 [1.3] 103");
  EXPECT_EQ(ask(request(0, "public", 0xA5, {{table, {}}}, 0, 1000)), "silence");
}

TEST_F(SnmpTest, Set) {
  const auto with = [](const value &a, const value &b) {
    return std::vector<item>{{system_group / 4 / 0, a}, {system_group / 6 / 0, b}};
  };
  EXPECT_EQ(ask(request(1, "public", 0xA3, with(value::text("me"), value::integer(5)))), "6 1: 'me' 5");
  EXPECT_EQ(things.calls, "");
  EXPECT_EQ(ask(request(1, "private", 0xA3, with(value::text("me"), value::integer(500)))), "10 2: 'me' 500");
  EXPECT_EQ(things.calls, "tt");
  EXPECT_TRUE(things.contact.empty()); // all or nothing
  EXPECT_EQ(ask(request(0, "private", 0xA3, with(value::text("me"), value::integer(500)))), "3 2: 'me' 500");
  EXPECT_EQ(ask(request(1, "private", 0xA3, {{system_group / 1 / 0, value::text("x")}})), "17 1: 'x'");
  EXPECT_EQ(ask(request(0, "private", 0xA3, {{system_group / 1 / 0, value::text("x")}})), "2 1: 'x'");
  things.calls.clear();
  EXPECT_EQ(ask(request(1, "private", 0xA3, with(value::text("me"), value::integer(-5)))),
            "0 0: 'me' 18446744073709551611");
  EXPECT_EQ(things.calls, "ttcc");
  EXPECT_EQ(things.volume, -5);
  EXPECT_EQ(to_text(view(things.contact)), "me");
  // An address of 3 bytes, and one that is not to be changed at all.
  const array<std::byte, 4> ip{};
  value three = value::address(ip.as_span());
  three.bytes = ip.as_span().first(3);
  EXPECT_EQ(ask(request(1, "private", 0xA3, {{system_group / 4 / 0, three}})).substr(0, 4), "7 1:");

  struct constant {
    [[nodiscard]] bool next(oid &) const noexcept { return false; }
    [[nodiscard]] value get(const oid &) const noexcept { return value::missing(); }
  };
  constant nothing;
  snmp::agent agent(options);
  bytes in = request(1, "private", 0xA3, {{system_group / 4 / 0, value::integer(1)}});
  bytes out(500);
  const std::size_t n = agent.handle(room(in), room(out), nothing, duration());
  EXPECT_EQ(read_answer(view(out).first(n)), "17 1: 1");
}

TEST_F(SnmpTest, SmallRoomAndNonsense) {
  things.contact.assign(300, std::byte{'x'});
  const bytes q = request(1, "public", 0xA0, {{system_group / 4 / 0, {}}});
  EXPECT_EQ(ask(q, 200), "1 0:"); // too big
  EXPECT_EQ(ask(request(0, "public", 0xA0, {{system_group / 4 / 0, {}}}), 200), "1 0: null");
  EXPECT_EQ(ask(q, 20), "silence");
  for (std::size_t i = 0; i < q.size(); ++i) {
    bytes cut = q;
    cut.resize(i);
    EXPECT_EQ(ask(cut), "silence") << i;
    for (const unsigned v : {0U, 0x7FU, 0x80U, 0x84U, 0xFFU}) {
      bytes other = q;
      other.at(i) = static_cast<std::byte>(v);
      (void)ask(other);
    }
  }
  // A MIB that goes around in circles.
  struct circle {
    [[nodiscard]] bool next(oid &name) const noexcept {
      name = system_group;
      return true;
    }
    [[nodiscard]] value get(const oid &) const noexcept { return value::missing(); }
  };
  circle around;
  snmp::agent agent(options);
  bytes in = request(1, "public", 0xA1, {{table, {}}});
  bytes out(500);
  const std::size_t n = agent.handle(room(in), room(out), around, duration());
  EXPECT_EQ(read_answer(view(out).first(n)), "5 1: null");
}

/** Of a message of version 3. */
struct opened {
  std::int64_t id{0};
  unsigned flags{0};
  std::int64_t boots{0};
  std::int64_t time{0};
  std::string user{};
  bytes mac{};
  bytes salt{};
  bytes content{}; // the scoped PDU, or what it became
};
opened open(span<const std::byte> all) {
  opened o;
  snmp::detail::reader in(all);
  snmp::detail::reader body(in.next(0x30).value_or(span<const std::byte>()));
  EXPECT_EQ(body.integer().value_or(0), 3);
  snmp::detail::reader head(body.next(0x30).value_or(span<const std::byte>()));
  o.id = head.integer().value_or(0);
  (void)head.integer();
  o.flags = std::to_integer<unsigned>(head.next(0x04).value_or(span<const std::byte>())[0]);
  snmp::detail::reader outer(body.next(0x04).value_or(span<const std::byte>()));
  snmp::detail::reader p(outer.next(0x30).value_or(span<const std::byte>()));
  EXPECT_EQ(p.next(0x04).value_or(span<const std::byte>()).size(), 11U);
  o.boots = p.integer().value_or(0);
  o.time = p.integer().value_or(0);
  o.user = to_text(p.next(0x04).value_or(span<const std::byte>()));
  o.mac = to_bytes(p.next(0x04).value_or(span<const std::byte>()));
  o.salt = to_bytes(p.next(0x04).value_or(span<const std::byte>()));
  o.content = to_bytes(all.last(body.left()));
  return o;
}
std::string read_scoped(const bytes &b, std::uint8_t kind = 0xA2) {
  snmp::detail::reader in(view(b));
  snmp::detail::reader s(in.next(0x30).value_or(span<const std::byte>()));
  (void)s.next(0x04);
  (void)s.next(0x04);
  return read_pdu(view(b).last(s.left()), kind);
}
/** Not AES: enough to see that key, vector and data arrive. */
bool toy_cipher(bool encrypts, span<const std::byte> key, span<const std::byte> iv, span<std::byte> data) noexcept {
  if (key.size() != 16 || iv.size() != 16) {
    return false;
  }
  for (std::size_t i = 0; i < data.size(); ++i) {
    const std::byte pad = key[i % 16] ^ iv[i % 16];
    data[i] = encrypts ? static_cast<std::byte>(std::to_integer<unsigned>(data[i] ^ pad) + 1U)
                       : static_cast<std::byte>(std::to_integer<unsigned>(data[i]) - 1U) ^ pad;
  }
  return true;
}

TEST_F(SnmpTest, Keys) {
  EXPECT_EQ(to_bytes(operator_key.as_span()), from_hex(key_in_hex));
  EXPECT_EQ(snmp::key_from_password("short", engine.as_span()).error(), error::invalid_argument);
}

TEST_F(SnmpTest, Version3) {
  snmp::agent agent(options);
  auto handle = [&values = things](snmp::agent &to, bytes q, unsigned seconds) {
    bytes out(1400);
    const std::size_t n = to.handle(room(q), room(out), values, duration::from_secs(seconds));
    return to_bytes(view(out).first(n));
  };
  // Who are you, and what is the time?
  const auto hello = open(view(handle(agent, from_hex(discover), 1000)));
  EXPECT_EQ(hello.id, 4242);
  EXPECT_EQ(hello.flags, 0U);
  EXPECT_EQ(hello.boots, 3);
  EXPECT_EQ(hello.time, 1000);
  EXPECT_EQ(read_scoped(hello.content, 0xA8), "0 0: 1"); // usmStatsUnknownEngineIDs

  const bytes answer = handle(agent, from_hex(signed_get), 1100);
  const auto got = open(view(answer));
  EXPECT_EQ(got.flags, 1U);
  EXPECT_EQ(got.user, "operator");
  EXPECT_EQ(read_scoped(got.content), "0 0: 'a pump'");
  // It is signed.
  bytes zeroed = answer;
  ASSERT_EQ(got.mac.size(), 24U);
  std::size_t at = 0;
  while (to_bytes(view(answer).subspan(at, 24)) != got.mac) {
    ++at;
  }
  for (std::size_t i = 0; i < 24; ++i) {
    zeroed.at(at + i) = std::byte{0};
  }
  const auto mac = reloco::hmac_sha256(operator_key.as_span(), view(zeroed));
  ASSERT_TRUE(mac);
  EXPECT_EQ(to_bytes(mac->as_span().first(24)), got.mac);

  // An old message, one of another start, and a changed one.
  const auto late = open(view(handle(agent, from_hex(late_get), 1000)));
  EXPECT_EQ(late.flags, 1U); // the time is signed, or anybody could set the manager's
  EXPECT_EQ(read_scoped(late.content, 0xA8), "0 0: 1");
  snmp::options next_start = options;
  next_start.boots = 4;
  snmp::agent restarted(next_start);
  EXPECT_EQ(open(view(handle(restarted, from_hex(signed_get), 1000))).boots, 4);
  bytes changed = from_hex(signed_get);
  changed.at(changed.size() - 1) ^= std::byte{1};
  const auto refused = open(view(handle(agent, changed, 1000)));
  EXPECT_EQ(refused.flags, 0U);
  EXPECT_EQ(refused.user, "");
  EXPECT_EQ(read_scoped(refused.content, 0xA8), "0 0: 1");
  // Without an engine there is no version 3.
  next_start.engine_id = {};
  snmp::agent without(next_start);
  EXPECT_TRUE(handle(without, from_hex(discover), 1).empty());
}

TEST_F(SnmpTest, Traps) {
  snmp::agent agent(options);
  bytes out(500);
  const array<snmp::binding, 1> with{{{system_group / 6 / 0, value::integer(9)}}};
  const auto plain = agent.write_trap(room(out), "public", table / 0 / 1, with.as_span(), duration::from_secs(5));
  ASSERT_TRUE(plain);
  snmp::detail::reader in(*plain);
  snmp::detail::reader body(in.next(0x30).value_or(span<const std::byte>()));
  EXPECT_EQ(body.integer().value_or(0), 1);
  EXPECT_EQ(to_text(body.next(0x04).value_or(span<const std::byte>())), "public");
  EXPECT_EQ(read_pdu(plain->last(body.left()), 0xA7), "0 0: 500 oid 9");
  EXPECT_EQ(agent.write_trap(room(out).first(50), "public", table, {}, duration()).error(), error::capacity_exceeded);

  const auto secret = users[2];
  EXPECT_EQ(agent.write_trap(room(out), secret, table, {}, duration()).error(), error::invalid_state); // no cipher
  snmp::options ciphered = options;
  ciphered.cipher = snmp::cipher_ref(toy_cipher);
  snmp::agent encrypting(ciphered);
  const auto t = encrypting.write_trap(room(out), secret, table / 0 / 1, with.as_span(), duration::from_secs(5));
  ASSERT_TRUE(t);
  auto o = open(*t);
  EXPECT_EQ(o.flags, 3U);
  ASSERT_EQ(o.salt.size(), 8U);
  snmp::detail::reader outer(view(o.content));
  bytes data = to_bytes(outer.next(0x04).value_or(span<const std::byte>()));
  bytes iv{{}, {}, {}, std::byte{3}, {}, {}, {}, std::byte{5}};
  for (const std::byte b : o.salt) {
    iv.push_back(b);
  }
  EXPECT_EQ(read_scoped(data, 0xA7), "no answer");
  ASSERT_TRUE(toy_cipher(false, secret.privacy_key, view(iv), room(data)));
  EXPECT_EQ(read_scoped(data, 0xA7), "0 0: 500 oid 9");
}

} // namespace
