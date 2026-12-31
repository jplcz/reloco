// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// dbus.hpp: messages made by GLib and made here, broken ones, and a client with a bus that is played by the test.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/dbus.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace {

namespace dbus = reloco::dbus;
using dbus::message_type;
using reloco::array;
using reloco::error;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

// Made with GLib (Gio.DBusMessage), in both byte orders.
constexpr string_view little =
    "6c010001b90000004d0000008400000001016f00090000002f6c616d702f6f6e650000000000000002017300100000006f72672e6578"
    "616d706c652e4c616d70000000000000000006017300100000006f72672e6578616d706c652e4c616d70000000000000000008016700"
    "1779626e7169757874736f67617b73767d2879616429617600000000030173000300000053657400000000000100000001000000feff"
    "0300fcffffff0500000000000000faffffffffffffff07000000000000000a0000007a61c5bcc3b3c582c4870000040000002f612f62"
    "0005617b73767d003500000000000000020000004f6e00016200000001000000060000004e6573746564000428757329000000000000"
    "000009000000040000006e696e65000000000800000008000000000000000000f03f1d000000026179000300000078797a0176000173"
    "00000000040000006465657000";
constexpr string_view big =
    "42010001000000b90000004d0000008401016f00000000092f6c616d702f6f6e650000000000000002017300000000106f72672e6578"
    "616d706c652e4c616d70000000000000000006017300000000106f72672e6578616d706c652e4c616d70000000000000000008016700"
    "1779626e7169757874736f67617b73767d2879616429617600000000030173000000000353657400000000000100000000000001fffe"
    "0003fffffffc0000000500000000fffffffffffffffa00000000000000070000000a7a61c5bcc3b3c582c4870000000000042f612f62"
    "0005617b73767d000000003500000000000000024f6e00016200000000000001000000064e6573746564000428757329000000000000"
    "000000000009000000046e696e650000000008000000000000083ff00000000000000000001d026179000000000378797a0176000173"
    "00000000000000046465657000";

bytes from_hex(string_view text) {
  bytes b(text.size() / 2);
  EXPECT_TRUE(reloco::hex_decode(text, span<std::byte>(b)));
  return b;
}
bytes to_bytes(span<const std::byte> s) {
  bytes b;
  for (const std::byte v : s) {
    b.push_back(v);
  }
  return b;
}
std::string text_of(string_view s) {
  std::string out;
  for (const char c : s) {
    out.push_back(c);
  }
  return out;
}

void write_all(dbus::message_writer &w) {
  w.add(std::uint8_t{1}, true, std::int16_t{-2}, std::uint16_t{3}, std::int32_t{-4}, std::uint32_t{5}, std::int64_t{-6},
        std::uint64_t{7}, "za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87", "/a/b", "a{sv}");
  w.open();
  w.open();
  w.add("On");
  w.add_variant(true);
  w.close();
  w.open();
  w.add("Nested");
  w.open_variant("(us)");
  w.open();
  w.add(9U, "nine");
  w.close();
  w.close();
  w.close();
  w.close();
  w.open();
  w.add(std::uint8_t{8});
  w.open();
  w.add(std::uint64_t{0x3ff0000000000000}); // 1.0
  w.close();
  w.close();
  w.open();
  w.open_variant("ay");
  const array<std::byte, 3> xyz{std::byte{'x'}, std::byte{'y'}, std::byte{'z'}};
  w.add_bytes(xyz.as_span());
  w.close();
  w.open_variant("v");
  w.add_variant("deep");
  w.close();
  w.close();
}
constexpr string_view all_types = "ybnqiuxtsoga{sv}(yad)av";

void check_all(const bytes &b) {
  const auto m = dbus::read_message(b);
  ASSERT_TRUE(m);
  EXPECT_EQ(m->serial, 77U);
  EXPECT_TRUE(m->is_call("org.example.Lamp", "Set"));
  EXPECT_FALSE(m->is_call("org.example.Lamp2", "Set"));
  EXPECT_TRUE(m->wants_reply());
  EXPECT_EQ(m->path, "/lamp/one");
  EXPECT_EQ(m->destination, "org.example.Lamp");
  std::uint8_t y = 0;
  bool b1 = false;
  std::int16_t n = 0;
  std::uint16_t q = 0;
  std::int32_t i = 0;
  std::uint32_t u = 0;
  std::int64_t x = 0;
  std::uint64_t t = 0;
  string_view s;
  string_view o;
  string_view g;
  dbus::reader r = m->body();
  EXPECT_EQ(r.signature(), all_types);
  ASSERT_TRUE(r.read(y, b1, n, q, i, u, x, t, s, o, g));
  EXPECT_TRUE(y == 1 && b1 && n == -2 && q == 3 && i == -4 && u == 5 && x == -6 && t == 7);
  EXPECT_EQ(s, "za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87");
  EXPECT_EQ(o, "/a/b");
  EXPECT_EQ(g, "a{sv}");

  auto dictionary = r.list();
  ASSERT_TRUE(dictionary);
  auto on = dictionary->structure();
  ASSERT_TRUE(on);
  EXPECT_EQ(on->text(), string_view("On"));
  auto what = on->variant();
  ASSERT_TRUE(what);
  EXPECT_EQ(what->type(), 'b');
  EXPECT_EQ(what->boolean(), true);
  EXPECT_TRUE(what->at_end() && on->at_end());
  EXPECT_FALSE(dictionary->at_end());
  auto nested = dictionary->structure();
  ASSERT_TRUE(nested);
  EXPECT_TRUE(nested->skip());
  auto pair = nested->variant();
  ASSERT_TRUE(pair);
  auto inside = pair->structure();
  ASSERT_TRUE(inside);
  ASSERT_TRUE(inside->read(u, s));
  EXPECT_TRUE(u == 9 && s == "nine");
  EXPECT_TRUE(dictionary->at_end());
  EXPECT_FALSE(dictionary->skip());

  auto group = r.structure();
  ASSERT_TRUE(group);
  EXPECT_EQ(group->number<std::uint8_t>(), std::uint8_t{8});
  auto numbers = group->list();
  ASSERT_TRUE(numbers);
  EXPECT_EQ(numbers->type(), 'd');
  EXPECT_EQ(numbers->number<std::uint64_t>(), 0x3ff0000000000000U);
  EXPECT_TRUE(numbers->at_end());

  auto any = r.list();
  ASSERT_TRUE(any);
  auto first = any->variant();
  ASSERT_TRUE(first);
  const auto xyz = first->bytes();
  ASSERT_TRUE(xyz);
  EXPECT_EQ(text_of(string_view::from_bytes(*xyz)), "xyz");
  auto second = any->variant();
  ASSERT_TRUE(second);
  auto deep = second->variant();
  ASSERT_TRUE(deep);
  EXPECT_EQ(deep->text(), string_view("deep"));
  EXPECT_TRUE(any->at_end() && r.at_end());
  EXPECT_FALSE(r.boolean());
}

TEST(Dbus, ReadsWhatGlibWrites) {
  check_all(from_hex(little));
  check_all(from_hex(big));
}
TEST(Dbus, WritesTheSame) {
  bytes room(1000);
  dbus::message_writer w(room, dbus::call("org.example.Lamp", "/lamp/one", "org.example.Lamp", "Set", all_types), 77);
  write_all(w);
  const auto made = w.finish();
  ASSERT_TRUE(made);
  check_all(to_bytes(*made));
  // GLib has another order of the fields, so only the bodies can be compared.
  constexpr std::size_t body = 0xb9;
  const bytes theirs = from_hex(little);
  EXPECT_EQ(to_bytes(made->last(body)), to_bytes(span<const std::byte>(theirs).last(body)));
  EXPECT_EQ(made->size(), theirs.size());

  for (std::size_t size = 0; size < made->size(); ++size) { // too little room for it
    bytes small_room(size);
    dbus::message_writer less(small_room,
                              dbus::call("org.example.Lamp", "/lamp/one", "org.example.Lamp", "Set", all_types), 77);
    write_all(less);
    const auto none = less.finish();
    ASSERT_FALSE(none);
    EXPECT_EQ(none.error(), error::capacity_exceeded) << size;
  }
}

TEST(Dbus, NothingBrokenIsRead) {
  for (const string_view text : {little, big}) {
    const bytes good = from_hex(text);
    for (std::size_t size = 0; size < good.size(); ++size) {
      EXPECT_FALSE(dbus::read_message(span<const std::byte>(good).first(size)));
    }
    std::size_t still_read = 0;
    for (std::size_t at = 0; at < good.size(); ++at) {
      for (const unsigned flip : {1U, 0x80U, 0xFFU}) {
        bytes b = good;
        b.at(at) ^= static_cast<std::byte>(flip);
        const auto m = dbus::read_message(b); // whatever it says, all of it can be gone over
        if (m) {
          ++still_read;
          dbus::reader r = m->body();
          while (!r.at_end()) {
            ASSERT_TRUE(r.skip());
          }
        }
      }
    }
    EXPECT_GT(still_read, 0U);
  }
}

TEST(Dbus, TextsAreWhatTheyShouldBe) {
  const auto reads = [](std::size_t from_end, char c) { // of the values "/a", "ai", "x"
    array<std::byte, 200> room{};
    dbus::message_writer w(room.as_span(), dbus::signal_of("/", "a.b", "C", "ogs"), 1);
    w.add("/a", "ai", "x");
    const auto made = w.finish();
    EXPECT_TRUE(made);
    bytes b = to_bytes(*made);
    b.at(b.size() - from_end) = static_cast<std::byte>(c);
    return dbus::read_message(b).has_value();
  };
  EXPECT_TRUE(reads(2, 'y'));
  EXPECT_FALSE(reads(2, '\xff'));
  EXPECT_FALSE(reads(2, '\0'));
  EXPECT_TRUE(reads(13, 'b')); // the path: 4 + 3 bytes, the signature: 1 + 3, a zero, 4 + 2
  EXPECT_FALSE(reads(13, '-'));
  EXPECT_TRUE(reads(9, 'u'));
  EXPECT_FALSE(reads(9, 'z'));
}

TEST(Dbus, Signatures) {
  for (const string_view s : {"", "s", "a{sv}", "a(iiay)", "((y)(n))", "aaaai", "a{s(ii)}", "a{ya{sv}}", "vvv",
                              "(asasasasasasasasasasasasasas)"}) {
    EXPECT_TRUE(dbus::is_signature(s)) << text_of(s);
  }
  for (const string_view s : {"a", "()", "(", ")", "(i", "i)", "{sv}", "a{s}", "a{svs}", "a{vs}", "a{(i)s}", "a{asv}",
                              "a{sv)", "a(sv}", "z", "(a)", "a{}", "a{sa}", "(((((((((((i)))))))))))"}) {
    EXPECT_FALSE(dbus::is_signature(s)) << text_of(s);
  }
}
TEST(Dbus, Names) {
  for (const string_view s : {"/", "/a", "/a/b_1", "/1"}) {
    EXPECT_TRUE(dbus::is_object_path(s)) << text_of(s);
  }
  for (const string_view s : {"", "a", "/a/", "//", "/a//b", "/a-b"}) {
    EXPECT_FALSE(dbus::is_object_path(s)) << text_of(s);
  }
  EXPECT_TRUE(dbus::is_bus_name(":1.42"));
  EXPECT_TRUE(dbus::is_bus_name("org.ex-ample.Lamp"));
  for (const string_view s : {"", ":", "org", "org.", ".org", "a..b", "org.1a", "org.a b"}) {
    EXPECT_FALSE(dbus::is_bus_name(s)) << text_of(s);
  }
  EXPECT_TRUE(dbus::is_interface_name("a.b_1"));
  EXPECT_FALSE(dbus::is_interface_name("a.b-1"));
  EXPECT_TRUE(dbus::is_member_name("Get2"));
  EXPECT_FALSE(dbus::is_member_name("2Get"));
  EXPECT_FALSE(dbus::is_member_name(""));
}
TEST(Dbus, WriterChecks) {
  const auto made = [](const dbus::head &h, const auto &fill) {
    array<std::byte, 300> room{};
    dbus::message_writer w(room.as_span(), h, 1);
    fill(w);
    return w.finish().has_value();
  };
  const dbus::head ok = dbus::signal_of("/a", "a.b", "C", "sai");
  EXPECT_TRUE(made(ok, [](dbus::message_writer &w) { w.add("x"), w.open(), w.add(1, 2), w.close(); }));
  EXPECT_TRUE(made(ok, [](dbus::message_writer &w) { w.add("x"), w.open(), w.close(); }));
  EXPECT_FALSE(made(ok, [](dbus::message_writer &w) { w.add("x"); }));
  EXPECT_FALSE(made(ok, [](dbus::message_writer &w) { w.add("x"), w.open(), w.add(1); }));
  EXPECT_FALSE(made(ok, [](dbus::message_writer &w) { w.add("x"), w.open(), w.add(1U), w.close(); }));
  EXPECT_FALSE(made(ok, [](dbus::message_writer &w) { w.add("x"), w.open(), w.close(), w.close(); }));
  EXPECT_FALSE(made(ok, [](dbus::message_writer &w) { w.add("x"), w.open(), w.close(), w.add(1); }));
  EXPECT_FALSE(made(ok, [](dbus::message_writer &w) { w.add("\xff"), w.open(), w.close(); }));
  EXPECT_FALSE(made(ok, [](dbus::message_writer &w) { w.open(); }));
  const auto nothing = [](dbus::message_writer &) {};
  EXPECT_TRUE(made(dbus::signal_of("/a", "a.b", "C"), nothing));
  EXPECT_FALSE(made(dbus::signal_of("/a/", "a.b", "C"), nothing));
  EXPECT_FALSE(made(dbus::signal_of("/a", "", "C"), nothing));
  EXPECT_FALSE(made(dbus::signal_of("/a", "a.b", "C\n"), nothing));
  EXPECT_FALSE(made(dbus::signal_of("/a", "a.b", "C", "a"), nothing));
  EXPECT_TRUE(made(dbus::call("", "/a", "", "C"), nothing));
  EXPECT_FALSE(made(dbus::call("x", "/a", "", "C"), nothing));
}

TEST(Dbus, Addresses) {
  array<char, 40> room{};
  auto path = [&room](string_view address) {
    const auto p = dbus::socket_path(address, room.as_span());
    return p ? text_of(*p) : std::string("none");
  };
  EXPECT_EQ(path("unix:path=/run/user/1000/bus"), "/run/user/1000/bus");
  EXPECT_EQ(path("tcp:host=a,port=1;unix:guid=12,path=/a%20b,x=y"), "/a b");
  EXPECT_EQ(path("unix:abstract=/tmp/dbus-1,guid=3"), "@/tmp/dbus-1");
  EXPECT_EQ(path("unix:tmpdir=/tmp"), "none");
  EXPECT_EQ(path("unix:path=/a%2"), "none");
  EXPECT_EQ(path("unix:path=/a%zz"), "none");
  EXPECT_EQ(path(""), "none");
  EXPECT_EQ(dbus::socket_path("unix:path=/run/user/1000/bus/that/is/longer/than/that", room.as_span()),
            reloco::unexpected(error::name_too_long));
}

void append(bytes &to, const bytes &what) {
  for (const std::byte b : what) {
    to.push_back(b);
  }
}
/** @brief What a bus says, given to a client. */
void give(dbus::client &c, span<const std::byte> b) {
  const auto room = c.receive_room();
  ASSERT_GE(room.size(), b.size());
  room.first(b.size()).copy_from(b);
  c.received(b.size());
}
template <typename... T> bytes made(const dbus::head &h, std::uint32_t serial, const T &...values) {
  bytes room(1000);
  dbus::message_writer w(room, h, serial);
  w.add(values...);
  const auto b = w.finish();
  EXPECT_TRUE(b);
  return b ? to_bytes(*b) : bytes();
}
dbus::head answer(std::uint32_t to, string_view signature RELOCO_LIFETIMEBOUND = {}) {
  dbus::head h;
  h.type = message_type::method_return;
  h.reply_serial = to;
  h.signature = signature;
  return h;
}

TEST(Dbus, ClientLogsInAndTalks) {
  bytes in(300);
  bytes out(400);
  dbus::client c(in, out);
  ASSERT_TRUE(c.start());
  const string_view login = "AUTH EXTERNAL\r\nDATA\r\nBEGIN\r\n";
  ASSERT_GT(c.output().size(), login.size() + 1);
  EXPECT_EQ(c.output()[0], std::byte{0});
  c.sent(1);
  EXPECT_EQ(string_view::from_bytes(c.output().first(login.size())), login);
  const auto hello = dbus::read_message(c.output().subspan(login.size()));
  ASSERT_TRUE(hello);
  EXPECT_TRUE(hello->is_call("org.freedesktop.DBus", "Hello"));
  c.sent(c.output().size());

  bytes all = to_bytes(string_view("DATA\r\nOK 0123456789abcdef\r\n").as_bytes());
  append(all, made(answer(1, "s"), 1, ":1.7"));
  append(all, made(dbus::signal_of("/a", "org.example.Lamp", "Changed", "sb"), 2, "kitchen", true));
  append(all, made(dbus::call("", "/a", "org.example.Lamp", "Unknown"), 3));
  int seen = 0;
  for (std::size_t i = 0; i < all.size(); ++i) { // byte by byte
    give(c, span<const std::byte>(all).subspan(i, 1));
    const auto m = c.next();
    ASSERT_TRUE(m);
    if (!m->has_value()) {
      continue;
    }
    ++seen;
    EXPECT_EQ(c.name(), ":1.7");
    if (seen == 1) {
      string_view where;
      bool on = false;
      EXPECT_TRUE((*m)->is_signal("org.example.Lamp", "Changed"));
      ASSERT_TRUE((*m)->read(where, on));
      EXPECT_TRUE(where == "kitchen" && on);
      EXPECT_FALSE((*m)->read(on));
      EXPECT_TRUE(c.refuse(**m));
      EXPECT_TRUE(c.output().empty());
    } else {
      EXPECT_TRUE(c.refuse(**m));
      const auto no = dbus::read_message(c.output());
      ASSERT_TRUE(no);
      EXPECT_EQ(no->type, message_type::error);
      EXPECT_EQ(no->reply_serial, 3U);
      EXPECT_EQ(no->error_name, "org.freedesktop.DBus.Error.UnknownMethod");
      c.sent(c.output().size());
    }
  }
  EXPECT_EQ(seen, 2);

  // Messages that wait to be sent are not moved while they are.
  const dbus::head ping = dbus::call(":1.1", "/", "org.freedesktop.DBus.Peer", "Ping");
  ASSERT_TRUE(c.send(ping));
  const std::size_t one = c.begin_send().size();
  ASSERT_TRUE(c.send(ping));
  EXPECT_EQ(c.output().size(), 2 * one);
  auto n = c.send(ping);
  while (n) {
    n = c.send(ping);
  }
  EXPECT_EQ(n, reloco::unexpected(error::busy));
  c.sent(one);
  EXPECT_TRUE(c.send(ping));
  const bytes much(500, std::byte{'x'});
  c.sent(c.output().size());
  EXPECT_EQ(c.send(dbus::call(":1.1", "/", "a.b", "C", "s"), string_view::from_bytes(span<const std::byte>(much))),
            reloco::unexpected(error::capacity_exceeded));
}
TEST(Dbus, ClientThatIsNotWanted) {
  const auto ends_with = [](const bytes &b) {
    bytes in(300);
    bytes out(400);
    dbus::client c(in, out);
    EXPECT_TRUE(c.start());
    give(c, b);
    error why = error::busy;
    if (const auto m = c.next(); !m) {
      why = m.error();
    }
    return why;
  };
  const auto lines = [](string_view s) { return to_bytes(s.as_bytes()); };
  EXPECT_EQ(ends_with(lines("REJECTED EXTERNAL\r\n")), error::permission_denied);
  EXPECT_EQ(ends_with(lines("ERROR\r\n")), error::permission_denied);
  EXPECT_EQ(ends_with(lines("DATA\r\n")), error::busy);
  EXPECT_EQ(ends_with(lines("OK 1\r\nHTTP/1.1 400 Bad")), error::bad_message);
  bytes no = lines("OK 1\r\n");
  dbus::head h = answer(1, "s");
  h.type = message_type::error;
  h.error_name = "org.freedesktop.DBus.Error.LimitsExceeded";
  const bytes why = made(h, 1, "too many");
  append(no, why);
  EXPECT_EQ(ends_with(no), error::permission_denied);
  bytes too_large = lines("OK 1\r\n");
  const bytes large = made(answer(1, "s"), 1, "x");
  append(too_large, to_bytes(span<const std::byte>(large).first(16)));
  too_large.at(6 + 5) = std::byte{2}; // 512 more bytes
  EXPECT_EQ(ends_with(too_large), error::message_too_large);
}

} // namespace
