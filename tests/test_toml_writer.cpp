// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// write_toml of toml.hpp.

#include <gtest/gtest.h>

#include <reloco/fixed_point.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/toml.hpp>

#include <algorithm>
#include <cstdint>
#include <string>

namespace toml_out {

struct server {
  reloco::string host;
  std::uint16_t port = 80;
  reloco::optional<reloco::string> note{};
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(server, host, port, note)

struct display {
  int brightness = 0;
  reloco::inline_vector<int, 4> color{};
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(display, brightness, color)

struct settings {
  reloco::vector<server> servers;
  display screen;
  reloco::string name; // simple values are written first, wherever they are
  bool on = false;
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(settings, servers, screen, name, on)

struct tuning {
  reloco::fixed_point<std::int32_t, 16> gain{};
  reloco::vector<std::byte> key{};
};
RELOCO_JSON_FIELDS(tuning, gain, key)

} // namespace toml_out

namespace {

using reloco::error;
using reloco::json;
using reloco::string_view;

string_view view(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }

std::string text_of(string_view t) {
  std::string out;
  for (const char c : t) {
    out += c;
  }
  return out;
}

reloco::string text(string_view t) { return reloco::string::try_create(t).value(); }

/** What `write_toml` makes of a JSON text, which reads back as the same. */
std::string toml_of(const std::string &source) {
  const auto j = json::parse(view(source));
  EXPECT_TRUE(j) << source;
  reloco::string out;
  if (const auto r = reloco::write_toml(*j, out); !r) {
    const string_view name = reloco::error_name(r.error());
    return text_of(name);
  }
  const auto again = reloco::parse_toml(out.view());
  EXPECT_TRUE(again) << text_of(out.view());
  if (again) { // the order may differ, but the second time everything is where it belongs
    reloco::string second;
    EXPECT_TRUE(reloco::write_toml(*again, second));
    EXPECT_EQ(second.view(), out.view());
  }
  return text_of(out.view());
}

TEST(TomlWriterTest, Types) {
  toml_out::settings s;
  s.name = text("web \"1\"");
  s.on = true;
  s.screen.brightness = -5;
  ASSERT_TRUE(s.screen.color.try_push_back(1));
  ASSERT_TRUE(s.screen.color.try_push_back(2));
  for (const std::uint16_t port : {std::uint16_t{80}, std::uint16_t{443}}) {
    toml_out::server one;
    one.host = text("a.example");
    one.port = port;
    if (port == 443) {
      one.note = text("tls");
    }
    ASSERT_TRUE(s.servers.try_push_back(std::move(one)));
  }
  reloco::string out;
  ASSERT_TRUE(reloco::write_toml(s, out));
  EXPECT_EQ(text_of(out.view()), R"(name = "web \"1\""
on = true

[[servers]]
host = "a.example"
port = 80

[[servers]]
host = "a.example"
port = 443
note = "tls"

[screen]
brightness = -5
color = [1, 2]
)");
  toml_out::settings back;
  ASSERT_TRUE(reloco::read_toml(out.view(), back));
  EXPECT_EQ(back.servers.size(), 2U);
  EXPECT_EQ(back.servers[1].port, 443);
  EXPECT_FALSE(back.servers[0].note.has_value());
  EXPECT_EQ(back.screen.brightness, -5);
  EXPECT_EQ(back.name.view(), s.name.view());

  reloco::array<char, 300> buffer{};
  const auto n = reloco::write_toml(s, buffer.as_span());
  ASSERT_TRUE(n);
  EXPECT_EQ(string_view(buffer.as_span().first(*n)), out.view());
  EXPECT_EQ(reloco::write_toml(s, buffer.as_span().first(*n - 1)).error(), error::capacity_exceeded);
}

TEST(TomlWriterTest, Tables) {
  EXPECT_EQ(toml_of("{}"), "");
  EXPECT_EQ(toml_of(R"({"a":{"b":{"c":1}},"d":2})"), "d = 2\n\n[a.b]\nc = 1\n");
  EXPECT_EQ(toml_of(R"({"a":{}})"), "[a]\n");
  EXPECT_EQ(toml_of(R"({"a":{"x":{},"y":1}})"), "[a]\ny = 1\n\n[a.x]\n");
  EXPECT_EQ(toml_of(R"({"a":[{"b":[{"c":1},{}],"d":{"e":2}},{"f":3}],"z":{"g":4}})"),
            "[[a]]\n\n[[a.b]]\nc = 1\n\n[[a.b]]\n\n[a.d]\ne = 2\n\n[[a]]\nf = 3\n\n[z]\ng = 4\n");
}

TEST(TomlWriterTest, Lines) {
  EXPECT_EQ(toml_of(R"({"a":[],"b":[[1,2],[],["x"]],"c":[{"d":1,"e":{}},2],"f":[true,{"g":[{}]}]})"),
            "a = []\nb = [[1, 2], [], [\"x\"]]\nc = [{d = 1, e = {}}, 2]\nf = [true, {g = [{}]}]\n");
  EXPECT_EQ(toml_of(R"({"":1,"a b":2,"a-B_9":3,"ü":{"x.y":{"z":4}}})"),
            "\"\" = 1\n\"a b\" = 2\na-B_9 = 3\n\n[\"ü\".\"x.y\"]\nz = 4\n");
  EXPECT_EQ(toml_of(R"({"s":"\u0000\b\t\n\f\r\"\\\u001f\u007fé/'"})"),
            "s = \"\\u0000\\b\\t\\n\\f\\r\\\"\\\\\\u001f\\u007fé/'\"\n");
  EXPECT_EQ(toml_of(R"({"a":-9223372036854775808,"b":9223372036854775807,"c":18446744073709551615,"d":0})"),
            "a = -9223372036854775808\nb = 9223372036854775807\nc = 18446744073709551615\nd = 0\n");
}

TEST(TomlWriterTest, WhatTomlHasNot) {
  EXPECT_EQ(toml_of(R"({"a":null,"b":{"c":null},"d":[1,{"e":null,"f":2,"g":null}]})"), "d = [1, {f = 2}]\n\n[b]\n");
  EXPECT_EQ(toml_of(R"({"a":[1,null]})"), "unsupported_operation");
  EXPECT_EQ(toml_of(R"({"a":[null]})"), "unsupported_operation");
  EXPECT_EQ(toml_of("[1]"), "invalid_argument");
}

TEST(TomlWriterTest, FixedPointAndBytes) {
  toml_out::tuning t;
  t.gain = reloco::fixed_point<std::int32_t, 16>::from_raw(-0x18000);
  for (int i = 0; i < 50; ++i) {
    ASSERT_TRUE(t.key.try_push_back(static_cast<std::byte>(i * 5)));
  }
  reloco::string out;
  ASSERT_TRUE(reloco::write_toml(t, out));
  EXPECT_TRUE(out.view().starts_with("gain = -1.5\nkey = \"AAUKDxQ"));
  toml_out::tuning back;
  ASSERT_TRUE(reloco::read_toml(out.view(), back));
  EXPECT_EQ(back.gain, t.gain);
  ASSERT_EQ(back.key.size(), 50U);
  for (std::size_t i = 0; i < 50; ++i) {
    EXPECT_EQ(back.key[i], t.key[i]);
  }
}

TEST(TomlWriterTest, SpecialFloats) {
  auto j = json::object();
  ASSERT_TRUE(j.try_set("a", json::from_float_bits(0x7FF0000000000000ULL)));
  ASSERT_TRUE(j.try_set("b", json::from_float_bits(0xFFF0000000000000ULL)));
  ASSERT_TRUE(j.try_set("c", json::from_float_bits(0x7FF8000000000000ULL)));
  reloco::string out;
  ASSERT_TRUE(reloco::write_toml(j, out));
  EXPECT_EQ(text_of(out.view()), "a = inf\nb = -inf\nc = nan\n");
}

} // namespace
