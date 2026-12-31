// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// mqtt.hpp, and io/mqtt.hpp with a server that the test plays. Built as C++17 and as C++20.

#include "run_ready.hpp"
#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/io/coroutine.hpp>
#include <reloco/io/http_client.hpp>
#include <reloco/io/mqtt.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/sockets.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/mqtt.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
namespace mqtt = reloco::mqtt;
using mqtt::event_kind;
using mqtt::quality;
using namespace std::string_literals;

string_view view(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
span<const std::byte> raw(const std::string &s RELOCO_LIFETIMEBOUND) { return view(s).as_bytes(); }
std::string text(string_view s) {
  std::string t;
  for (const char c : s) {
    t += c;
  }
  return t;
}
std::string text(span<const std::byte> s) {
  std::string t;
  for (const std::byte b : s) {
    t += static_cast<char>(b);
  }
  return t;
}
template <typename T> error error_of(const result<T> &r) { return r ? error{} : r.error(); }

/** A string field: its size and its text. */
std::string field(const std::string &s) {
  return std::string{static_cast<char>(s.size() >> 8U), static_cast<char>(s.size() & 0xFFU)} + s;
}
std::string packet(int type, const std::string &body) {
  EXPECT_LT(body.size(), 128U);
  return std::string{static_cast<char>(type), static_cast<char>(body.size())} + body;
}
std::string number(int id) { return {static_cast<char>(id >> 8), static_cast<char>(id & 0xFF)}; }

const std::string welcome = "\x20\x02\x00\x00"s;
const std::string welcome_back = "\x20\x02\x01\x00"s;

/** An event with texts of its own. */
struct seen {
  event_kind kind;
  int id;
  std::string topic;
  std::string data;
  bool operator==(const seen &o) const { return kind == o.kind && id == o.id && topic == o.topic && data == o.data; }
};
seen copy_of(const mqtt::event &e) { return {e.kind, e.id, text(e.topic), text(e.data)}; }

/** A session and what it writes. */
struct talk {
  mqtt::session<3, 3> s{};
  std::string last{};

  template <typename F> static error write(std::string &last, F f) {
    std::vector<std::byte> out(400);
    const result<std::size_t> n = f(span<std::byte>(out.data(), out.size()));
    last = n ? text(span<const std::byte>(out).first(*n)) : "";
    return error_of(n);
  }
  error connect(const mqtt::connect_options &o = {}) {
    return write(last, [&own = s, &o](span<std::byte> out) { return own.connect(out, o); });
  }
  /** The number, or 0. */
  int publish(const std::string &topic, const std::string &data, const mqtt::publish_options &o = {}) {
    int id = 0;
    refused = write(last, [&own = s, &id, &topic, &data, &o](span<std::byte> out) -> result<std::size_t> {
      const auto r = own.publish(out, view(topic), raw(data), o);
      if (!r) {
        return reloco::unexpected(r.error());
      }
      id = r->id;
      return r->size;
    });
    return id;
  }
  error again(int id, const std::string &topic, const std::string &data, const mqtt::publish_options &o) {
    return write(last, [&own = s, id, &topic, &data, &o](span<std::byte> out) {
      return own.publish_again(out, static_cast<std::uint16_t>(id), view(topic), raw(data), o);
    });
  }
  error subscribe(const std::string &filter, quality q = quality::at_most_once) {
    return write(last, [&own = s, &filter, q](span<std::byte> out) -> result<std::size_t> {
      const auto r = own.subscribe(out, view(filter), q);
      return r ? result<std::size_t>(r->size) : reloco::unexpected(r.error());
    });
  }
  /** Takes one packet, and writes the answer to it. */
  std::vector<seen> receive(const std::string &in) {
    std::vector<seen> events;
    const auto r = s.receive(raw(in));
    refused = error_of(r);
    last.clear();
    if (r) {
      EXPECT_EQ(r->consumed, in.size());
      if (r->event.has_value()) {
        event = *r->event;
        event.topic = {};
        event.data = {};
        event.properties = event.correlation = {};
        event.client_id = event.text = event.content_type = event.response_topic = {};
        events.push_back(copy_of(*r->event));
        EXPECT_EQ(write(last, [&own = s, &e = *r->event](span<std::byte> out) { return own.answer(out, e); }), error{});
      }
    }
    return events;
  }
  error refused{};
  mqtt::event event{};
};
std::vector<seen> just(event_kind kind, int id = 0, const std::string &topic = "", const std::string &data = "") {
  return {seen{kind, id, topic, data}};
}

TEST(MqttTest, Greeting) {
  talk t;
  mqtt::connect_options o;
  o.client_id = "me";
  EXPECT_EQ(t.connect(o), error{});
  EXPECT_EQ(t.last, packet(0x10, field("MQTT") + "\x04\x02\x00\x3C"s + field("me")));
  const std::string secret = "pw";
  o.user = "u";
  o.password = raw(secret);
  o.will = mqtt::will_message{"gone", raw(secret), quality::exactly_once, true};
  o.clean_session = false;
  o.keep_alive = 0x102;
  EXPECT_EQ(t.connect(o), error{});
  EXPECT_EQ(t.last, packet(0x10, field("MQTT") + "\x04\xF4\x01\x02"s + field("me") + field("gone") + field("pw") +
                                     field("u") + field("pw")));

  EXPECT_FALSE(t.s.connected());
  EXPECT_EQ(t.publish("a", "b"), 0);
  EXPECT_EQ(t.refused, error::not_connected);
  EXPECT_EQ(t.receive(welcome_back), just(event_kind::connected));
  EXPECT_TRUE(t.event.session_present);
  EXPECT_TRUE(t.s.connected());

  const auto refused = [](const mqtt::connect_options &bad) { return talk().connect(bad); };
  mqtt::connect_options bad;
  bad.clean_session = false; // needs a name
  EXPECT_EQ(refused(bad), error::invalid_argument);
  bad = {};
  bad.password = raw(secret); // needs a user
  EXPECT_EQ(refused(bad), error::invalid_argument);
  bad = {};
  bad.will = mqtt::will_message{"a/#"};
  EXPECT_EQ(refused(bad), error::invalid_argument);
  bad = {};
  bad.client_id = "\xFF";
  EXPECT_EQ(refused(bad), error::invalid_argument);
  std::vector<std::byte> small(10);
  EXPECT_EQ(error_of(t.s.connect({small.data(), small.size()}, {})), error::capacity_exceeded);
}

TEST(MqttTest, NotLetIn) {
  const std::vector<std::pair<char, error>> codes{
      {'\x01', error::protocol_not_supported}, {'\x02', error::invalid_argument},  {'\x03', error::try_again},
      {'\x04', error::permission_denied},      {'\x05', error::permission_denied}, {'\x06', error::bad_message}};
  for (const auto &[code, e] : codes) {
    talk t;
    EXPECT_EQ(t.connect(), error{});
    EXPECT_TRUE(t.receive("\x20\x02\x00"s + code).empty());
    EXPECT_EQ(t.refused, e);
    EXPECT_FALSE(t.s.connected());
  }
}

TEST(MqttTest, Publishing) {
  talk t;
  EXPECT_EQ(t.connect(), error{});
  (void)t.receive(welcome);
  EXPECT_EQ(t.publish("a/b", "hi"), 0);
  EXPECT_EQ(t.last, packet(0x30, field("a/b") + "hi"));
  mqtt::publish_options once;
  once.qos = quality::at_least_once;
  once.retain = true;
  EXPECT_EQ(t.publish("a", "1", once), 1);
  EXPECT_EQ(t.last, packet(0x33, field("a") + number(1) + "1"));
  mqtt::publish_options exact;
  exact.qos = quality::exactly_once;
  EXPECT_EQ(t.publish("a", "2", exact), 2);
  EXPECT_EQ(t.last, packet(0x34, field("a") + number(2) + "2"));
  EXPECT_EQ(t.s.room(), 1U);
  EXPECT_EQ(t.publish("a", "3", once), 3);
  EXPECT_EQ(t.publish("a", "4", once), 0);
  EXPECT_EQ(t.refused, error::capacity_exceeded);
  EXPECT_EQ(t.publish("a", "0"), 0); // this needs no room
  EXPECT_EQ(t.refused, error{});

  EXPECT_EQ(t.receive(packet(0x40, number(1))), just(event_kind::published, 1));
  EXPECT_EQ(t.last, "");
  EXPECT_TRUE(t.receive(packet(0x40, number(1))).empty()); // twice
  EXPECT_FALSE(t.s.unacknowledged(1));
  EXPECT_TRUE(t.receive(packet(0x70, number(2))).empty()); // too early
  EXPECT_EQ(t.receive(packet(0x50, number(2))), just(event_kind::received, 2));
  EXPECT_EQ(t.last, packet(0x62, number(2)));
  EXPECT_TRUE(t.s.unacknowledged(2));
  EXPECT_EQ(t.receive(packet(0x70, number(2))), just(event_kind::published, 2));
  EXPECT_EQ(t.receive(packet(0x50, number(77))), just(event_kind::received, 77)); // answered all the same
  EXPECT_EQ(t.last, packet(0x62, number(77)));

  for (const std::string &bad : {""s, "a/+"s, "#"s, "a\0"s, "\xC0"s, std::string(70'000, 'a')}) {
    EXPECT_EQ(t.publish(bad, "x"), 0);
    EXPECT_EQ(t.refused, error::invalid_argument);
  }
  // The size takes more bytes, and what does not fit changes nothing.
  EXPECT_EQ(t.publish("a", std::string(200, 'x'), once), 4);
  EXPECT_EQ(t.last.substr(0, 3), "\x33\xCD\x01"s);
  EXPECT_EQ(t.last.size(), 3U + 205U);
  EXPECT_EQ(t.publish("a", std::string(400, 'x'), once), 0);
  EXPECT_EQ(t.refused, error::capacity_exceeded);
  EXPECT_EQ(t.s.room(), 1U);
}

TEST(MqttTest, Receiving) {
  talk t;
  EXPECT_EQ(t.connect(), error{});
  (void)t.receive(welcome);
  EXPECT_EQ(t.receive(packet(0x31, field("a/b") + "hi")), just(event_kind::message, 0, "a/b", "hi"));
  EXPECT_TRUE(t.event.retained);
  EXPECT_EQ(t.last, "");
  EXPECT_EQ(t.receive(packet(0x32, field("a") + number(9))), just(event_kind::message, 9, "a"));
  EXPECT_EQ(t.last, packet(0x40, number(9)));
  EXPECT_EQ(t.receive(packet(0x34, field("a") + number(9) + "x")), just(event_kind::message, 9, "a", "x"));
  EXPECT_EQ(t.last, packet(0x50, number(9)));
  EXPECT_EQ(t.receive(packet(0x3C, field("a") + number(9) + "x")), just(event_kind::repeated, 9, "a", "x"));
  EXPECT_EQ(t.last, packet(0x50, number(9)));
  EXPECT_EQ(t.receive(packet(0x62, number(9))), just(event_kind::released, 9));
  EXPECT_EQ(t.last, packet(0x70, number(9)));
  EXPECT_EQ(t.receive(packet(0x34, field("a") + number(9) + "y")), just(event_kind::message, 9, "a", "y"));
  EXPECT_EQ(t.receive(packet(0x34, field("a") + number(10))).size(), 1U);
  EXPECT_EQ(t.receive(packet(0x34, field("a") + number(11))).size(), 1U);
  EXPECT_TRUE(t.receive(packet(0x34, field("a") + number(12))).empty());
  EXPECT_EQ(t.refused, error::capacity_exceeded);
}

TEST(MqttTest, Subscribing) {
  talk t;
  EXPECT_EQ(t.connect(), error{});
  EXPECT_EQ(t.subscribe("a"), error::not_connected);
  (void)t.receive(welcome);
  EXPECT_EQ(t.subscribe("a/+/b", quality::exactly_once), error{});
  EXPECT_EQ(t.last, packet(0x82, number(1) + field("a/+/b") + "\x02"));
  EXPECT_EQ(t.receive(packet(0x90, number(1) + "\x01")), just(event_kind::subscribed, 1));
  EXPECT_EQ(t.event.qos, quality::at_least_once);
  EXPECT_FALSE(t.event.refused);
  EXPECT_EQ(t.subscribe("secret/#"), error{});
  EXPECT_EQ(t.receive(packet(0x90, number(2) + "\x80")), just(event_kind::subscribed, 2));
  EXPECT_TRUE(t.event.refused);
  EXPECT_EQ(talk::write(t.last,
                        [&s = t.s](span<std::byte> out) -> result<std::size_t> {
                          const auto r = s.unsubscribe(out, "a/+/b");
                          return r ? result<std::size_t>(r->size) : reloco::unexpected(r.error());
                        }),
            error{});
  EXPECT_EQ(t.last, packet(0xA2, number(3) + field("a/+/b")));
  EXPECT_EQ(t.receive(packet(0xB0, number(3))), just(event_kind::unsubscribed, 3));
  for (const std::string &bad : {""s, "a+"s, "+a"s, "a/#/b"s, "a#"s, "##"s, "a\0b"s}) {
    EXPECT_EQ(t.subscribe(bad), error::invalid_argument) << bad;
  }
  for (const std::string &good : {"#"s, "+"s, "/"s, "+/+/#"s}) {
    EXPECT_EQ(t.subscribe(good), good == "+/+/#" ? error::capacity_exceeded : error{}) << good;
  }
}

TEST(MqttTest, NextConnection) {
  talk t;
  EXPECT_EQ(t.connect(), error{});
  (void)t.receive(welcome);
  mqtt::publish_options once;
  once.qos = quality::at_least_once;
  mqtt::publish_options exact;
  exact.qos = quality::exactly_once;
  EXPECT_EQ(t.publish("a", "1", once), 1);
  EXPECT_EQ(t.publish("b", "2", exact), 2);
  EXPECT_EQ(t.subscribe("x"), error{});
  (void)t.receive(packet(0x50, number(2)));
  (void)t.receive(packet(0x34, field("a") + number(9)));
  t.s.lost();
  EXPECT_FALSE(t.s.connected());
  EXPECT_EQ(t.again(1, "a", "1", once), error::not_connected);

  EXPECT_EQ(t.connect(), error{});
  EXPECT_EQ(t.receive(welcome_back), just(event_kind::connected));
  EXPECT_EQ(t.s.room(), 1U); // the subscription is not waited for any more
  EXPECT_EQ(t.again(1, "a", "1", once), error{});
  EXPECT_EQ(t.last, packet(0x3A, field("a") + number(1) + "1"));
  EXPECT_EQ(t.again(1, "a", "1", exact), error::invalid_argument);
  EXPECT_EQ(t.again(2, "b", "2", exact), error{});
  EXPECT_EQ(t.last, packet(0x62, number(2))); // the server has it
  EXPECT_EQ(t.again(3, "x", "", once), error::not_found);
  EXPECT_EQ(t.receive(packet(0x3C, field("a") + number(9))), just(event_kind::repeated, 9, "a"));

  // A server that has forgotten everything.
  EXPECT_EQ(t.connect(), error{});
  (void)t.receive(welcome);
  EXPECT_TRUE(t.s.unacknowledged(1));
  EXPECT_FALSE(t.s.unacknowledged(2));
  EXPECT_EQ(t.receive(packet(0x3C, field("a") + number(9))), just(event_kind::message, 9, "a"));
}

TEST(MqttTest, BadPackets) {
  const auto refused = [](const std::string &p, bool in = true) {
    talk t;
    EXPECT_EQ(t.connect(), error{});
    if (in) {
      (void)t.receive(welcome);
    }
    EXPECT_TRUE(t.receive(p).empty());
    return t.refused;
  };
  EXPECT_EQ(refused(packet(0xD0, ""), false), error::protocol_error);
  EXPECT_EQ(refused(welcome), error::protocol_error);
  EXPECT_EQ(refused(packet(0x82, number(1))), error::protocol_error); // not for a client
  EXPECT_EQ(refused("\x20\x02\x01\x01"s, false), error::bad_message);
  EXPECT_EQ(refused(packet(0x40, "x")), error::bad_message);
  EXPECT_EQ(refused(packet(0x40, number(0))), error::bad_message);
  EXPECT_EQ(refused(packet(0x90, number(1) + "\x03")), error::bad_message);
  EXPECT_EQ(refused(packet(0x36, field("a") + number(1))), error::bad_message);
  EXPECT_EQ(refused(packet(0x32, field("a"))), error::bad_message);
  EXPECT_EQ(refused(packet(0x32, field("a") + number(0))), error::bad_message);
  EXPECT_EQ(refused(packet(0x30, "\xFF\xFF"s + "a")), error::bad_message);
  EXPECT_EQ(refused(packet(0x30, field("a/+"))), error::bad_message);
  EXPECT_EQ(refused(packet(0x30, field("\xFF"))), error::bad_message);
  EXPECT_EQ(refused("\x30\xFF\xFF\xFF\xFF\x01"s), error::bad_message);

  // Incomplete ones are just that.
  mqtt::session<1> s;
  const std::string whole = packet(0x30, field("a") + "hello");
  for (std::size_t n = 0; n < whole.size(); ++n) {
    const std::string part = whole.substr(0, n);
    const auto r = s.receive(raw(part));
    ASSERT_TRUE(r);
    EXPECT_EQ(r->consumed, 0U);
    EXPECT_FALSE(r->event.has_value());
  }
}

/** A packet of MQTT 5 with properties: @p head, their size, and they, then @p rest. */
std::string with(const std::string &head, const std::string &properties, const std::string &rest = "") {
  return head + static_cast<char>(properties.size()) + properties + rest;
}
mqtt::connect_options five() {
  mqtt::connect_options o;
  o.version = mqtt::version::v5;
  return o;
}
const std::string welcome5 = packet(0x20, with("\0\0"s, ""));

TEST(MqttTest, FiveGreeting) {
  talk t;
  EXPECT_EQ(t.connect(five()), error{});
  EXPECT_EQ(t.last, packet(0x10, field("MQTT") + with("\x05\x02\x00\x3C"s, "\x21\x00\x03"s, field(""))));
  mqtt::connect_options o = five();
  o.clean_session = false; // no need for a name, and kept for ever
  o.max_packet = 4096;
  const std::string last_words = "x";
  o.will = mqtt::will_message{"w", raw(last_words), quality::at_most_once, false, 7};
  EXPECT_EQ(t.connect(o), error{});
  EXPECT_EQ(t.last, packet(0x10, field("MQTT") +
                                     with("\x05\x04\x00\x3C"s, "\x11\xFF\xFF\xFF\xFF\x21\x00\x03\x27\x00\x00\x10\x00"s,
                                          field("")) +
                                     with("", "\x18\x00\x00\x00\x07"s, field("w") + field("x"))));

  const std::string in =
      packet(0x20, with("\1\0"s, "\x12"s + field("made-up") + "\x13\x00\x0A\x11\x00\x00\x00\x09\x26"s + field("k") +
                                     field("v")));
  mqtt::session<2> s;
  std::vector<std::byte> out(200);
  ASSERT_TRUE(s.connect({out.data(), out.size()}, five()));
  const auto r = s.receive(raw(in));
  ASSERT_TRUE(r && r->event.has_value());
  EXPECT_EQ(r->event->kind, event_kind::connected);
  EXPECT_TRUE(r->event->session_present);
  EXPECT_TRUE(r->event->client_id == "made-up");
  EXPECT_EQ(r->event->keep_alive.value_or(0), 10);
  EXPECT_EQ(r->event->expiry.value_or(0), 9U);
  int users = 0;
  mqtt::for_each_user_property(*r->event, [&users](const mqtt::user_property &u) noexcept {
    users += u.name == "k" && u.value == "v" ? 1 : 100;
  });
  EXPECT_EQ(users, 1);
}

TEST(MqttTest, FiveNotLetIn) {
  const auto why = [](const std::string &in) {
    talk t;
    EXPECT_EQ(t.connect(five()), error{});
    EXPECT_TRUE(t.receive(in).empty());
    EXPECT_FALSE(t.s.connected());
    return std::pair<error, int>(t.refused, t.s.refusal());
  };
  using p = std::pair<error, int>;
  EXPECT_EQ(why(packet(0x20, with("\0\x87"s, ""))), p(error::permission_denied, 0x87));
  EXPECT_EQ(why(packet(0x20, with("\0\x89"s, "\x1F"s + field("busy")))), p(error::try_again, 0x89));
  EXPECT_EQ(why("\x20\x02\x00\x01"s), p(error::protocol_not_supported, 1)); // it only knows 3.1.1
  EXPECT_EQ(why(packet(0x20, with("\0\x9C"s, ""))), p(error::protocol_error, 0x9C));
  EXPECT_EQ(why(packet(0x20, "\0\0\5x"s)).first, error::bad_message);
  EXPECT_EQ(why(packet(0x20, with("\0\0"s, "\x21\0\0"s))).first, error::protocol_error); // no messages at all
}

TEST(MqttTest, FivePublishing) {
  talk t;
  EXPECT_EQ(t.connect(five()), error{});
  // 2 at a time, 1 alias, exactly_once not, no more than 60 bytes, nothing retained
  EXPECT_EQ(
      t.receive(packet(0x20, with("\0\0"s, "\x21\x00\x02\x22\x00\x01\x24\x01\x27\x00\x00\x00\x3C\x25\x00"s))).size(),
      1U);
  EXPECT_EQ(t.s.room(), 2U);

  mqtt::publish_options o;
  o.alias = true;
  EXPECT_EQ(t.publish("long/topic", "x", o), 0);
  EXPECT_EQ(t.last, packet(0x30, field("long/topic") + with("", "\x23\0\1"s, "x")));
  EXPECT_EQ(t.publish("long/topic", "y", o), 0);
  EXPECT_EQ(t.last, packet(0x30, field("") + with("", "\x23\0\1"s, "y")));
  EXPECT_EQ(t.publish("other", "z", o), 0); // no alias is left for it
  EXPECT_EQ(t.last, packet(0x30, field("other") + with("", "", "z")));

  const mqtt::user_property user{"n", "v"};
  mqtt::publish_options all;
  all.qos = quality::at_least_once;
  all.expiry = 5U;
  all.content_type = "c";
  all.response_topic = "r";
  const std::string which = "i";
  all.correlation = raw(which);
  all.properties = {&user, 1};
  const int id = t.publish("t", "d", all);
  EXPECT_EQ(t.last, packet(0x32, field("t") + number(id) +
                                     with("",
                                          "\2\0\0\0\5\3"s + field("c") + "\x08" + field("r") + "\x09" + field("i") +
                                              "\x26" + field("n") + field("v"),
                                          "d")));
  EXPECT_NE(t.publish("t", "d", {quality::at_least_once}), 0);
  EXPECT_EQ(t.publish("t", "d", {quality::at_least_once}), 0); // the server's limit, not ours
  EXPECT_EQ(t.refused, error::capacity_exceeded);
  EXPECT_EQ(t.subscribe("a/#"), error{}); // which that is not about
  EXPECT_EQ(t.receive(packet(0x40, number(id) + "\x10")), just(event_kind::published, id));
  EXPECT_EQ(t.event.reason, 0x10);
  EXPECT_FALSE(t.event.refused);
  EXPECT_EQ(t.s.room(), 1U); // one of the two is done; the subscription does not count for the server
  EXPECT_EQ(t.publish("t", "d", {quality::exactly_once}), 0);
  EXPECT_EQ(t.refused, error::unsupported_operation);
  EXPECT_EQ(t.publish("t", "d", {quality::at_most_once, true}), 0);
  EXPECT_EQ(t.refused, error::unsupported_operation);
  EXPECT_EQ(t.publish("t", std::string(60, 'x')), 0);
  EXPECT_EQ(t.refused, error::message_too_large);
  all.response_topic = "r/#";
  EXPECT_EQ(t.publish("t", "d", all), 0);
  EXPECT_EQ(t.refused, error::invalid_argument);

  EXPECT_EQ(t.connect(five()), error{}); // the aliases belong to one connection
  EXPECT_EQ(t.receive(packet(0x20, with("\0\0"s, "\x22\x00\x05"s))).size(), 1U);
  EXPECT_EQ(t.publish("long/topic", "x", o), 0);
  EXPECT_EQ(t.last, packet(0x30, field("long/topic") + with("", "\x23\0\1"s, "x")));
}

TEST(MqttTest, FiveRefusals) {
  talk t;
  EXPECT_EQ(t.connect(five()), error{});
  EXPECT_EQ(t.receive(welcome5).size(), 1U);
  int id = t.publish("t", "d", {quality::exactly_once});
  EXPECT_EQ(t.receive(packet(0x50, number(id) + "\x87")), just(event_kind::published, id)); // which ends it
  EXPECT_TRUE(t.event.refused && t.event.reason == 0x87);
  EXPECT_EQ(t.last, "");
  EXPECT_FALSE(t.s.unacknowledged(static_cast<std::uint16_t>(id)));
  id = t.publish("t", "d", {quality::exactly_once});
  EXPECT_EQ(t.receive(packet(0x50, with(number(id) + "\0"s, "\x1F"s + field("fine")))), just(event_kind::received, id));
  EXPECT_EQ(t.last, packet(0x62, number(id)));
  EXPECT_EQ(t.receive(packet(0x70, number(id))), just(event_kind::published, id));

  EXPECT_EQ(t.subscribe("a/#", quality::exactly_once), error{});
  id = 3;
  EXPECT_EQ(t.last, packet(0x82, number(id) + "\0"s + field("a/#") + "\2"));
  EXPECT_EQ(t.receive(packet(0x90, with(number(id), "", "\x87"))), just(event_kind::subscribed, id));
  EXPECT_TRUE(t.event.refused);
  EXPECT_EQ(t.subscribe("a/#", quality::exactly_once), error{});
  EXPECT_EQ(t.receive(packet(0x90, with(number(4), "", "\1"))), just(event_kind::subscribed, 4));
  EXPECT_TRUE(!t.event.refused && t.event.qos == quality::at_least_once);

  EXPECT_EQ(t.receive(packet(0xE0, with("\x8B", ""))), just(event_kind::closing));
  EXPECT_EQ(t.event.reason, 0x8B);
  EXPECT_EQ(t.receive(packet(0xE0, "")), just(event_kind::closing));
}

TEST(MqttTest, FiveReceiving) {
  talk t;
  EXPECT_EQ(t.connect(five()), error{});
  EXPECT_EQ(t.receive(welcome5).size(), 1U);
  const std::string properties =
      "\1\1\2\0\0\0\7\x0B\x80\1\3"s + field("text") + "\x08" + field("back") + "\x09" + field("42");
  const std::string in = packet(0x32, field("a") + number(9) + with("", properties, "data"));
  mqtt::session<2> s;
  std::vector<std::byte> out(200);
  ASSERT_TRUE(s.connect({out.data(), out.size()}, five()));
  ASSERT_TRUE(s.receive(raw(welcome5)));
  const auto r = s.receive(raw(in));
  ASSERT_TRUE(r && r->event.has_value());
  EXPECT_EQ(text(r->event->data), "data");
  EXPECT_EQ(text(r->event->content_type) + text(r->event->response_topic) + text(r->event->correlation), "textback42");
  EXPECT_EQ(r->event->expiry.value_or(0), 7U);

  const auto refused = [](const std::string &p) {
    talk x;
    EXPECT_EQ(x.connect(five()), error{});
    (void)x.receive(welcome5);
    EXPECT_TRUE(x.receive(p).empty());
    return x.refused;
  };
  EXPECT_EQ(refused(packet(0x30, field("a"))), error::bad_message); // no properties
  EXPECT_EQ(refused(packet(0x30, field("a") + "\x05x")), error::bad_message);
  EXPECT_EQ(refused(packet(0x30, field("a") + with("", "\x7F\1"))), error::bad_message); // unknown
  EXPECT_EQ(refused(packet(0x30, field("a") + with("", "\2\1"))), error::bad_message);   // cut off
  EXPECT_EQ(refused(packet(0x30, field("a") + with("", "\3\0\7x"s))), error::bad_message);
  EXPECT_EQ(refused(packet(0x30, field("a") + with("", "\x23\0\1"s))), error::protocol_error); // we allow no alias
  EXPECT_EQ(refused(packet(0x40, number(0) + "\0"s)), error::bad_message);
  EXPECT_EQ(refused(packet(0x90, number(1) + "\0"s)), error::bad_message); // no answer in it
  EXPECT_EQ(refused(packet(0xF0, "")), error::bad_message);
}

TEST(MqttTest, Topics) {
  EXPECT_TRUE(mqtt::topic_matches("a/b", "a/b"));
  EXPECT_TRUE(mqtt::topic_matches("a/+", "a/b"));
  EXPECT_TRUE(mqtt::topic_matches("+/+", "/b"));
  EXPECT_TRUE(mqtt::topic_matches("a/+/c", "a//c"));
  EXPECT_TRUE(mqtt::topic_matches("a/#", "a/b/c"));
  EXPECT_TRUE(mqtt::topic_matches("a/#", "a"));
  EXPECT_TRUE(mqtt::topic_matches("+/#", "a"));
  EXPECT_TRUE(mqtt::topic_matches("#", "a/b"));
  EXPECT_TRUE(mqtt::topic_matches("$SYS/#", "$SYS/x"));
  EXPECT_FALSE(mqtt::topic_matches("#", "$SYS/x"));
  EXPECT_FALSE(mqtt::topic_matches("+/x", "$SYS/x"));
  EXPECT_FALSE(mqtt::topic_matches("a/b", "a"));
  EXPECT_FALSE(mqtt::topic_matches("a", "a/b"));
  EXPECT_FALSE(mqtt::topic_matches("a/+", "a"));
  EXPECT_FALSE(mqtt::topic_matches("a/+", "a/b/c"));
  EXPECT_FALSE(mqtt::topic_matches("a/#", "ab"));
}

} // namespace

#if RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM

namespace {

namespace io = reloco::io;
namespace net = reloco::net;
using reactor = io::reactor;
using transport = io::tcp_transport<reactor>;
using client_type = io::mqtt_client<reactor, 4>;
using run_type = io::mqtt_run<transport, 4>;

struct log {
  std::vector<seen> events{};
  int ends{0};
  error end{};
};

class IoMqttTest : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }

  /** The two ends of a connection. */
  std::pair<transport, net::tcp_stream> connection() const {
    // One that blocks: on macOS a client may be connected before there is something to accept.
    const auto l = net::tcp_listener::bind({net::ipv4_address::loopback(), 0});
    EXPECT_TRUE(l);
    const auto at = l->local_address();
    EXPECT_TRUE(at);
    const test_cell<reloco::optional<net::tcp_stream>> ours{};
    io::tcp_connect_operation<reactor> connect(r);
    io::async_tcp_connect(connect, *at, [&ours](result<net::tcp_stream> s) noexcept { ours->emplace(std::move(*s)); });
    EXPECT_TRUE(r.run());
    auto theirs = l->accept();
    EXPECT_TRUE(theirs && theirs->stream.set_nonblocking(true));
    return {transport(std::move(**ours)), std::move(theirs->stream)};
  }
  static void start(run_type &run, const transport &s RELOCO_LIFETIME_CAPTURE_BY(run),
                    const test_cell<log> &l RELOCO_LIFETIME_CAPTURE_BY(run), const mqtt::connect_options &o = {}) {
    run.start(
        s, o, [&l](const mqtt::event &e) noexcept { l->events.push_back(copy_of(e)); },
        [&l](result<void> end) noexcept {
          ++l->ends;
          l->end = error_of(end);
        });
  }
  static seen last_of(const test_cell<log> &l) { return l->events.at(l->events.size() - 1); }
  /** What the client has sent, once it is @p size bytes. */
  std::string take(const net::tcp_stream &s, std::size_t size) const {
    std::string got;
    for (int i = 0; i < 2000 && got.size() < size; ++i) {
      EXPECT_TRUE(run_ready(r, reloco::duration::from_millis(1)));
      std::vector<std::byte> room(size - got.size());
      if (const auto n = s.read({room.data(), room.size()}); n) {
        got += text(span<const std::byte>(room).first(*n));
      }
    }
    return got;
  }
  void expect(const net::tcp_stream &s, const std::string &what) const { EXPECT_EQ(take(s, what.size()), what); }
  static void put(const net::tcp_stream &s, const std::string &what) { EXPECT_TRUE(s.write_all(raw(what))); }
  void settle() const { EXPECT_TRUE(run_ready(r, reloco::duration::from_millis(5))); }

  reactor r;
  const std::string hello = packet(0x10, field("MQTT") + "\x04\x02\x00\x3C"s + field(""));
};

TEST_F(IoMqttTest, Conversation) {
  const auto [s, server] = connection();
  const client_type client;
  const test_cell<log> l{};
  run_type run(r, client);
  EXPECT_EQ(error_of(client.publish("a", "x")), error::not_connected);
  start(run, s, l);
  EXPECT_TRUE(run.busy());
  expect(server, hello);
  EXPECT_FALSE(client.connected());
  put(server, welcome + packet(0x32, field("in") + number(5) + "1") + "\x30"s); // and the start of another
  expect(server, packet(0x40, number(5)));
  EXPECT_TRUE(client.connected());
  EXPECT_EQ(l->events, (std::vector{seen{event_kind::connected, 0, "", ""}, seen{event_kind::message, 5, "in", "1"}}));
  put(server, packet(0x30, field("in") + "2").substr(1));
  mqtt::publish_options exact;
  exact.qos = quality::exactly_once;
  const auto id = client.publish("out", "3", exact);
  ASSERT_TRUE(id);
  EXPECT_TRUE(client.subscribe("in"));
  expect(server, packet(0x34, field("out") + number(1) + "3") + packet(0x82, number(2) + field("in") + "\0"s));
  EXPECT_EQ(last_of(l), (seen{event_kind::message, 0, "in", "2"}));
  put(server, packet(0x50, number(1)));
  expect(server, packet(0x62, number(1)));
  EXPECT_TRUE(client.unacknowledged(*id));
  put(server, packet(0x70, number(1)));
  settle();
  EXPECT_FALSE(client.unacknowledged(*id));
  EXPECT_EQ(last_of(l), (seen{event_kind::published, 1, "", ""}));

  EXPECT_TRUE(client.publish("out", "last"));
  client.disconnect();
  EXPECT_FALSE(client.publish("out", "too late"));
  put(server, packet(0x30, field("in") + "nobody hears this"));
  expect(server, packet(0x30, field("out") + "last") + "\xE0\x00"s);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(l->ends, 1);
  EXPECT_EQ(l->end, error{});
  EXPECT_FALSE(run.busy());
  EXPECT_FALSE(client.connected());
}

TEST_F(IoMqttTest, Ends) {
  const client_type client;
  const test_cell<log> l{};
  { // the server hangs up
    auto [s, server] = connection();
    run_type run(r, client);
    start(run, s, l);
    expect(server, hello);
    {
      const net::tcp_stream gone = std::move(server);
    }
    ASSERT_TRUE(r.run());
    EXPECT_EQ(l->end, error::connection_reset);
  }
  { // it does not let us in
    const auto [s, server] = connection();
    run_type run(r, client);
    start(run, s, l);
    put(server, "\x20\x02\x00\x05"s);
    ASSERT_TRUE(r.run());
    EXPECT_EQ(l->end, error::permission_denied);
  }
  { // we do not want to any more
    const auto [s, server] = connection();
    run_type run(r, client);
    start(run, s, l);
    run.cancel();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(l->end, error::operation_canceled);
    start(run, s, l);
    settle();
    run.cancel();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(l->end, error::operation_canceled);
  }
  { // options that make no sense
    const auto [s, server] = connection();
    run_type run(r, client);
    mqtt::connect_options o;
    o.clean_session = false;
    start(run, s, l, o);
    ASSERT_TRUE(r.run());
    EXPECT_EQ(l->end, error::invalid_argument);
  }
  EXPECT_EQ(l->ends, 5);
  { // a second run of the same client, and one that is destroyed
    const auto [s, server] = connection();
    const auto [s2, server2] = connection();
    run_type run(r, client);
    start(run, s, l);
    {
      run_type other(r, client);
      start(other, s2, l);
      settle();
      EXPECT_EQ(l->ends, 6);
      EXPECT_EQ(l->end, error::busy);
    }
    {
      const client_type second;
      run_type other(r, second);
      start(other, s2, l);
      settle();
    }
    expect(server, hello);
    put(server, welcome);
    settle();
    EXPECT_TRUE(client.connected()); // the others did not disturb it
    client.disconnect();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(l->ends, 7);
  }
}

TEST_F(IoMqttTest, Silence) {
  const test_cell<log> l{};
  { // the server never says a word
    io::mqtt_client_options co;
    co.connect_timeout = reloco::duration::from_millis(20);
    const client_type client(co);
    const auto [s, server] = connection();
    run_type run(r, client);
    start(run, s, l);
    ASSERT_TRUE(r.run());
    EXPECT_EQ(l->end, error::timed_out);
  }
  const client_type client(io::mqtt_client_options{});
  const auto [s, server] = connection();
  run_type run(r, client);
  mqtt::connect_options o;
  o.keep_alive = 1;
  start(run, s, l, o);
  (void)take(server, hello.size());
  put(server, welcome);
  expect(server, "\xC0\x00"s); // after half a second
  put(server, "\xD0\x00"s);
  expect(server, "\xC0\x00"s);
  EXPECT_EQ(last_of(l).kind, event_kind::pong);
  EXPECT_EQ(l->ends, 1);
  ASSERT_TRUE(r.run()); // no answer to the second one
  EXPECT_EQ(l->ends, 2);
  EXPECT_EQ(l->end, error::timed_out);
}

TEST_F(IoMqttTest, FullBuffers) {
  io::mqtt_client_options co;
  co.send_buffer = 64;
  co.receive_buffer = 64;
  const client_type client(co);
  const test_cell<log> l{};
  const auto [s, server] = connection();
  run_type run(r, client);
  start(run, s, l);
  expect(server, hello);
  // More answers than fit at once: none is lost.
  std::string many = welcome;
  std::string answers;
  for (int i = 1; i <= 300; ++i) {
    many += packet(0x32, field("t") + number(i));
    answers += packet(0x40, number(i));
  }
  put(server, many);
  expect(server, answers);
  EXPECT_EQ(l->events.size(), 301U);
  // We may not say more than fits.
  int fit = 0;
  while (client.publish("t", "0123456789")) {
    ++fit;
  }
  EXPECT_EQ(fit, 4);
  EXPECT_EQ(error_of(client.publish("t", "0123456789")), error::capacity_exceeded);
  settle();
  EXPECT_TRUE(client.publish("t", "0123456789"));
  // Nor can the server.
  put(server, packet(0x30, field("t") + std::string(80, 'x')));
  ASSERT_TRUE(r.run());
  EXPECT_EQ(l->end, error::message_too_large);
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> converse(const reactor &r, const client_type &client, const transport &s, std::vector<seen> &events,
                            error &end) {
  const mqtt::connect_options options;
  const test_cell<std::vector<seen>> got{};
  const auto e = co_await io::run_mqtt(r, client, s, options, [&got, &client](const mqtt::event &ev) noexcept {
    got->push_back(copy_of(ev));
    client.disconnect();
  });
  events = *got;
  end = error_of(e);
}
TEST_F(IoMqttTest, Coroutine) {
  const auto [s, server] = connection();
  const client_type client;
  std::vector<seen> events;
  error end = error::io_error;
  ASSERT_TRUE(io::spawn(r, converse(r, client, s, events, end)));
  expect(server, hello);
  put(server, welcome);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(end, error{});
  EXPECT_EQ(events, just(event_kind::connected));
}
#endif

} // namespace

#endif
