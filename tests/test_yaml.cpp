// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// yaml.hpp

#include <gtest/gtest.h>

#include <reloco/yaml.hpp>

#include <cstdint>
#include <string>
#include <vector>

struct yaml_settings {
  reloco::string name;
  std::uint16_t port = 80;
  reloco::vector<reloco::string> tags;
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(yaml_settings, name, port, tags)

namespace {

using reloco::error;
using reloco::string_view;

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
/** The document as JSON, or its error. */
std::string read(string_view text) {
  const auto value = reloco::parse_yaml(text);
  if (!value) {
    return str(reloco::error_name(value.error()));
  }
  const auto json = value->dump();
  return json ? str(json->view()) : "cannot be written";
}

struct example {
  std::string yaml;
  std::string json;
};
void check(const std::vector<example> &all) {
  for (const example &e : all) {
    EXPECT_EQ(read(string_view(e.yaml.data(), e.yaml.size())), e.json) << e.yaml;
  }
}

TEST(Yaml, Structure) {
  check({
      {"", "null"},
      {"# only a comment\n", "null"},
      {"a: 1\nb:\n  c: x y # comment\n  d:\ne: ~\n", R"({"a":1,"b":{"c":"x y","d":null},"e":null})"},
      {"- 1\n- - 2\n  - 3\n-\n- a: 4\n  b: 5\n", R"([1,[2,3],null,{"a":4,"b":5}])"},
      {"list:\n- a\n- b\nnext: 1\n", R"({"list":["a","b"],"next":1})"},
      {"a: {b: [1, 2,], 'c':3, d, \"e\": }\r\nf: [\r\n  x y,\r\n  {}]\r\n",
       R"({"a":{"b":[1,2],"c":3,"d":null,"e":null},"f":["x y",{}]})"},
      {"%YAML 1.2\n---\na\n...\n", R"("a")"},
      {"\xEF\xBB\xBFx: 1", R"({"x":1})"},
      {"\"a b\" : 1\n'it''s': 2\nurl: http://x/#y\n", R"({"a b":1,"it's":2,"url":"http://x/#y"})"},
  });
}

TEST(Yaml, Scalars) {
  check({
      {"[null, Null, NULL, ~, nULL]", R"([null,null,null,null,"nULL"])"},
      {"[true, False, TRUE, yes, on]", R"([true,false,true,"yes","on"])"},
      {"[1, -2, +3, 010, 0x1F, 0o17, -0, 0xfg, 1_0]", R"([1,-2,3,10,31,15,0,"0xfg","1_0"])"},
      {"[18446744073709551615, -9223372036854775808]", "[18446744073709551615,-9223372036854775808]"},
      {"18446744073709551616", "out_of_range"},
      {"[2026-12-29, 1.2.3, 1:20, -, .]", "bad_message"},
      {"[2026-12-29, 1.2.3, 1:20, ., e5]", R"(["2026-12-29","1.2.3","1:20",".","e5"])"},
      {"[!!str 1, !!int \"7\", !!null '', ! 2]", R"(["1",7,null,"2"])"},
      {"!!int x", "bad_message"},
      {"!!map [a]", "bad_message"},
      {"!mine x", "unsupported_operation"},
  });
}

TEST(Yaml, Strings) {
  check({
      {"a: one\n  two\n\n  three\nb: 1", R"({"a":"one two\nthree","b":1})"},
      {"\"a\\tb\\x41\\u017C\\U0001F600\\ud83d\\ude00\\\n   c  \n  d\\ \n\n e\"",
       "\"a\\tbA\xC5\xBC\xF0\x9F\x98\x80\xF0\x9F\x98\x80"
       R"(c d \ne")"},
      {"'a\n\n\n  b'", R"("a\n\nb")"},
      {"|\n  a\n   b\n\n  c\n", R"("a\n b\n\nc\n")"},
      {"- |-\n  a\n- |+\n  b\n\n- >\n  c\n  d\n\n  e\n   f\n  g\n", R"(["a","b\n\n","c d\ne\n f\ng\n"])"},
      {"a: |2\n   x\nb: >1-\n  y\n  z\n", R"({"a":" x\n","b":" y\n z"})"},
      {"\"\\q\"", "bad_message"},
      {"\"\\ud800\"", "bad_message"},
      {"'open", "bad_message"},
  });
}

TEST(Yaml, Anchors) {
  check({
      {"a: &x {b: [1, 2]}\nc: *x\nd: [*x, &y 3, *y]\n", R"({"a":{"b":[1,2]},"c":{"b":[1,2]},"d":[{"b":[1,2]},3,3]})"},
      {"base: &b\n  k: 1\nuse: *b\n", R"({"base":{"k":1},"use":{"k":1}})"},
      {"- &a 1\n- &a 2\n- *a\n", "[1,2,2]"},
      {"*a", "not_found"},
      {"&a [*a]", "bad_message"},
  });
  std::string bomb = "a0: &a0 [x, x, x, x, x, x, x, x, x, x]\n";
  for (int i = 1; i < 12; ++i) {
    const std::string last = "*a" + std::to_string(i - 1);
    bomb += "a" + std::to_string(i) + ": &a" + std::to_string(i) + " [" + last;
    for (int k = 0; k < 9; ++k) {
      bomb += ", " + last;
    }
    bomb += "]\n";
  }
  EXPECT_EQ(read(string_view(bomb.data(), bomb.size())), "capacity_exceeded");
}

TEST(Yaml, Errors) {
  check({
      {"a: 1\na: 2", "already_exists"},
      {"{a: 1, a: 2}", "already_exists"},
      {"a: b: c", "bad_message"},
      {"a: - b", "bad_message"},
      {"a:\n\tb: 1", "bad_message"},
      {"a:\n  b: 1\n c: 2", "bad_message"},
      {"- a\nb: 1", "bad_message"},
      {"[1, 2", "bad_message"},
      {"[1 2]]", "bad_message"},
      {"[1,, 2]", "bad_message"},
      {"\"a\" b", "bad_message"},
      {"a: @b", "bad_message"},
      {"a: \x01", "bad_message"},
      {"? a\n: b", "unsupported_operation"},
      {"[a]: b", "unsupported_operation"},
      {"[a: b]", "unsupported_operation"},
      {"&a k: v", "unsupported_operation"},
      {"<<: {a: 1}", "unsupported_operation"},
      {"a\n---\nb\n", "unsupported_operation"}, // two documents
      {std::string(65, '['), "capacity_exceeded"},
  });
  reloco::text_location where;
  EXPECT_FALSE(reloco::yaml_document::parse("a: 1\nb: [2,\n  %]", reloco::default_allocator(), where));
  EXPECT_EQ(where.line, 3U);
  EXPECT_EQ(where.column, 3U);
}

TEST(Yaml, SeveralDocuments) {
  string_view rest = "---\na: 1\n---\n- 2\n...\n# between\n---\nthree\n";
  std::string all;
  while (!rest.empty()) {
    const auto doc = reloco::yaml_document::parse(rest);
    ASSERT_TRUE(doc);
    const auto value = doc->to_json();
    ASSERT_TRUE(value);
    const auto json = value->dump();
    ASSERT_TRUE(json);
    all += str(json->view()) + ";";
    rest = doc->rest();
  }
  EXPECT_EQ(all, R"({"a":1};[2];"three";)");
}

TEST(Yaml, Types) {
  yaml_settings s;
  ASSERT_TRUE(reloco::read_yaml("name: \"a\\tb\"\ntags:\n  - one\n  - |\n    two\n", s));
  EXPECT_EQ(str(s.name.view()), "a\tb");
  EXPECT_EQ(s.port, 80);
  ASSERT_EQ(s.tags.size(), 2U);
  EXPECT_EQ(str(s.tags[1].view()), "two\n");
  reloco::data_path where;
  EXPECT_FALSE(reloco::read_yaml("name: x\nport: many\n", s, where));
  EXPECT_EQ(str(where.view()), "/port");
}

} // namespace
