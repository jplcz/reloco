// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// json_pointer.hpp, with the examples of RFC 6901, 6902 and 7396.

#include <gtest/gtest.h>

#include <reloco/json_pointer.hpp>

#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::json;

json doc(const std::string &text) {
  auto j = json::parse(reloco::string_view(text.data(), text.size()));
  EXPECT_TRUE(j) << text;
  return j ? std::move(*j) : json(nullptr);
}
std::string str(reloco::string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
std::string name(error e) { return str(reloco::error_name(e)); }
std::string text(const json &j) {
  const auto t = j.dump();
  EXPECT_TRUE(t);
  return t ? str(t->view()) : std::string();
}
std::string at(const json &j, reloco::string_view pointer) {
  const auto v = reloco::json_at(j, pointer);
  return v ? text(*v) : name(v.error());
}

TEST(JsonPointer, Examples) {
  const json j = doc(
      R"({"foo":["bar","baz"],"":0,"a/b":1,"c%d":2,"e^f":3,"g|h":4,"i\\j":5,"k\"l":6," ":7,"m~n":8,"~1":9,"m~n":10})");
  EXPECT_EQ(at(j, ""), text(j));
  EXPECT_EQ(at(j, "/foo"), R"(["bar","baz"])");
  EXPECT_EQ(at(j, "/foo/0"), R"("bar")");
  EXPECT_EQ(at(j, "/"), "0");
  EXPECT_EQ(at(j, "/a~1b"), "1");
  EXPECT_EQ(at(j, "/c%d"), "2");
  EXPECT_EQ(at(j, "/i\\j"), "5");
  EXPECT_EQ(at(j, "/ "), "7");
  EXPECT_EQ(at(j, "/m~0n"), "10"); // the last one counts
  EXPECT_EQ(at(j, "/~01"), "9");
  for (const char *missing : {"/x", "/foo/2", "/foo/-", "/foo/00", "/foo/x", "/foo/0/x", "/foo/", "//", "/~0",
                              "/foo/99999999999999999999999"}) {
    EXPECT_EQ(at(j, missing), "not_found") << missing;
  }
  for (const char *bad : {"foo", "/~", "/~2", "/foo/~"}) {
    EXPECT_EQ(at(j, bad), "invalid_argument") << bad;
  }
}

TEST(JsonPointer, Changes) {
  json j = doc(R"({"a":[1,{"b/c":2}]})");
  auto v = reloco::json_at(j, "/a/1/b~1c");
  ASSERT_TRUE(v);
  *v = json(3);
  EXPECT_EQ(text(j), R"({"a":[1,{"b/c":3}]})");
}

TEST(Json, Insert) {
  json j = doc("[]");
  for (const std::size_t at : {0U, 0U, 2U, 1U}) {
    ASSERT_TRUE(j.try_insert(at, json(j.size())));
  }
  EXPECT_EQ(text(j), "[1,3,0,2]");
  EXPECT_EQ(j.try_insert(5, json(1)).error(), error::out_of_bounds);
  EXPECT_TRUE(j.erase(std::size_t{3}));
  ASSERT_TRUE(j.try_push_back(json(9)));
  EXPECT_EQ(text(j), "[1,3,0,9]");
  json o = doc("{}");
  EXPECT_EQ(o.try_insert(0, json(1)).error(), error::invalid_argument);
}

struct example {
  std::string document;
  std::string patch;
  std::string result;
};

TEST(JsonPatch, Examples) {
  const std::vector<example> all{
      {R"({"foo":"bar"})", R"([{"op":"add","path":"/baz","value":"qux"}])", R"({"foo":"bar","baz":"qux"})"},
      {R"({"foo":["bar","baz"]})", R"([{"op":"add","path":"/foo/1","value":"qux"}])", R"({"foo":["bar","qux","baz"]})"},
      {R"({"baz":"qux","foo":"bar"})", R"([{"op":"remove","path":"/baz"}])", R"({"foo":"bar"})"},
      {R"({"foo":["bar","qux","baz"]})", R"([{"op":"remove","path":"/foo/1"}])", R"({"foo":["bar","baz"]})"},
      {R"({"baz":"qux","foo":"bar"})", R"([{"op":"replace","path":"/baz","value":"boo"}])",
       R"({"baz":"boo","foo":"bar"})"},
      {R"({"foo":{"bar":"baz","waldo":"fred"},"qux":{"corge":"grault"}})",
       R"([{"op":"move","from":"/foo/waldo","path":"/qux/thud"}])",
       R"({"foo":{"bar":"baz"},"qux":{"corge":"grault","thud":"fred"}})"},
      {R"({"foo":["all","grass","cows","eat"]})", R"([{"op":"move","from":"/foo/1","path":"/foo/3"}])",
       R"({"foo":["all","cows","eat","grass"]})"},
      {R"({"baz":"qux","foo":["a",2,"c"]})",
       R"([{"op":"test","path":"/baz","value":"qux"},{"op":"test","path":"/foo/1","value":2}])",
       R"({"baz":"qux","foo":["a",2,"c"]})"},
      {R"({"baz":"qux"})", R"([{"op":"test","path":"/baz","value":"bar"}])", "invalid_state"},
      {R"({"foo":"bar"})", R"([{"op":"add","path":"/child","value":{"grandchild":{}}}])",
       R"({"foo":"bar","child":{"grandchild":{}}})"},
      {R"({"foo":"bar"})", R"([{"op":"add","path":"/baz/bat","value":"qux"}])", "not_found"},
      {R"({"/":9,"~1":10})", R"([{"op":"test","path":"/~01","value":10},{"op":"add","path":"/~1","value":1}])",
       R"({"/":1,"~1":10})"},
      {R"({"foo":["bar"]})", R"([{"op":"add","path":"/foo/-","value":["abc","def"]}])",
       R"({"foo":["bar",["abc","def"]]})"},
      {R"({"a":[1,2]})", R"([{"op":"add","path":"/a/3","value":1}])", "out_of_bounds"},
      {R"({"a":{"b":1}})", R"([{"op":"copy","from":"/a","path":"/a/c"}])", R"({"a":{"b":1,"c":{"b":1}}})"},
      {R"({"a":{"b":1}})", R"([{"op":"move","from":"/a","path":"/a/c"}])", "bad_message"},
      {R"({"a":{"b":1}})", R"([{"op":"move","from":"/a/b","path":""}])", "1"},
      {R"({"a":1})", R"([{"op":"move","from":"/a","path":"/a"}])", R"({"a":1})"},
      {R"({"a":1})", R"([{"op":"replace","path":"","value":[1]}])", "[1]"},
      {R"({"a":1})", R"([{"op":"replace","path":"/b","value":1}])", "not_found"},
      {R"({"a":1})", R"([{"op":"remove","path":"/b"}])", "not_found"},
      {R"({"a":1})", R"([{"op":"spoil","path":"/a","value":1}])", "bad_message"},
      {R"({"a":1})", R"([{"op":"add","path":"/a"}])", "bad_message"},
      {R"({"a":1})", R"([{"op":"add","path":"a","value":1}])", "bad_message"},
      {R"({"a":1})", R"([{"op":"copy","path":"/a"}])", "bad_message"},
      {R"({"a":1})", R"([{"op":"remove","path":"/a"},7])", "bad_message"},
      {R"({"a":1})", R"({"op":"remove","path":"/a"})", "bad_message"},
  };
  for (const example &e : all) {
    json j = doc(e.document);
    const auto ok = reloco::json_patch(j, doc(e.patch));
    EXPECT_EQ(ok ? text(j) : name(ok.error()), e.result) << e.patch;
    if (!ok) {
      EXPECT_EQ(text(j), e.document);
    }
  }
}

TEST(JsonMergePatch, Examples) {
  const std::vector<example> all{
      {R"({"a":"b"})", R"({"a":"c"})", R"({"a":"c"})"},
      {R"({"a":"b"})", R"({"b":"c"})", R"({"a":"b","b":"c"})"},
      {R"({"a":"b"})", R"({"a":null})", "{}"},
      {R"({"a":"b","b":"c"})", R"({"a":null})", R"({"b":"c"})"},
      {R"({"a":["b"]})", R"({"a":"c"})", R"({"a":"c"})"},
      {R"({"a":"c"})", R"({"a":["b"]})", R"({"a":["b"]})"},
      {R"({"a":{"b":"c"}})", R"({"a":{"b":"d","c":null}})", R"({"a":{"b":"d"}})"},
      {R"({"a":[{"b":"c"}]})", R"({"a":[1]})", R"({"a":[1]})"},
      {R"(["a","b"])", R"(["c","d"])", R"(["c","d"])"},
      {R"({"a":"b"})", R"(["c"])", R"(["c"])"},
      {R"({"a":"foo"})", "null", "null"},
      {R"({"a":"foo"})", R"("bar")", R"("bar")"},
      {R"({"e":null})", R"({"a":1})", R"({"e":null,"a":1})"},
      {R"([1,2])", R"({"a":"b","c":null})", R"({"a":"b"})"},
      {"{}", R"({"a":{"bb":{"ccc":null}}})", R"({"a":{"bb":{}}})"},
      {R"({"x":{"y":{"z":1}},"w":2})", R"({"x":{"y":{"q":{"r":3}},"s":{}},"w":null,"v":4})",
       R"({"x":{"y":{"z":1,"q":{"r":3}},"s":{}},"v":4})"},
  };
  for (const example &e : all) {
    json j = doc(e.document);
    ASSERT_TRUE(reloco::json_merge_patch(j, doc(e.patch)));
    EXPECT_EQ(text(j), e.result) << e.patch;
  }
}

TEST(JsonPointer, Equivalent) {
  const json a = doc(R"({"a":[1,{"b":2,"c":[]},"x"],"d":{},"e":null})");
  EXPECT_TRUE(reloco::json_equivalent(a, a));
  EXPECT_TRUE(reloco::json_equivalent(a, doc(R"({"e":null,"d":{},"a":[1,{"c":[],"b":2},"x"]})")));
  const std::vector<std::string> others{
      R"({"a":[1,{"b":2,"c":[]},"x"],"d":{},"f":null})", R"({"a":[1,{"b":2,"c":[]}],"d":{},"e":null})",
      R"({"a":[{"b":2,"c":[]},1,"x"],"d":{},"e":null})", R"({"a":[1,{"b":2,"c":{}},"x"],"d":{},"e":null})",
      R"({"a":[1,{"b":3,"c":[]},"x"],"d":{},"e":null})", "[]"};
  for (const std::string &other : others) {
    EXPECT_FALSE(reloco::json_equivalent(a, doc(other))) << other;
    EXPECT_FALSE(reloco::json_equivalent(doc(other), a)) << other;
  }
  const auto inner = reloco::json_at(a, "/a/1");
  ASSERT_TRUE(inner);
  EXPECT_TRUE(reloco::json_equivalent(*inner, doc(R"({"c":[],"b":2})")));
  // Numbers by value, whatever their type is; here as the bits of 2.0, -0.0, 2^63 and 0.5.
  EXPECT_TRUE(reloco::json_equivalent(json(2), json::from_float_bits(0x4000000000000000U)));
  EXPECT_TRUE(reloco::json_equivalent(json(0), json::from_float_bits(0x8000000000000000U)));
  EXPECT_TRUE(reloco::json_equivalent(json(std::uint64_t{1} << 63U), json::from_float_bits(0x43E0000000000000U)));
  EXPECT_FALSE(
      reloco::json_equivalent(json((std::uint64_t{1} << 63U) + 1U), json::from_float_bits(0x43E0000000000000U)));
  EXPECT_FALSE(reloco::json_equivalent(json(0), json::from_float_bits(0x3FE0000000000000U)));
  EXPECT_FALSE(reloco::json_equivalent(json(1), json(true)));
}

// Of entries with the same key, the last one is what a lookup finds: only that one counts.
TEST(JsonPointer, RepeatedKeys) {
  const json twice = doc(R"({"a":1,"b":[],"a":{"c":2}})");
  EXPECT_TRUE(reloco::json_equivalent(twice, twice));
  EXPECT_TRUE(reloco::json_equivalent(twice, doc(R"({"a":{"c":2},"b":[]})")));
  EXPECT_TRUE(reloco::json_equivalent(doc(R"({"a":{"c":2},"b":[]})"), twice));
  EXPECT_FALSE(reloco::json_equivalent(twice, doc(R"({"a":1,"b":[]})")));
  EXPECT_FALSE(reloco::json_equivalent(doc(R"({"x":1,"x":1})"), doc(R"({"x":1,"y":2})")));
  EXPECT_FALSE(reloco::json_equivalent(doc(R"({"x":1,"y":2})"), doc(R"({"x":1,"x":1})")));

  json removed = doc(R"({"a":1,"b":[],"a":{"c":2}})");
  ASSERT_TRUE(reloco::json_patch(removed, doc(R"([{"op":"remove","path":"/a"}])")));
  EXPECT_EQ(text(removed), R"({"b":[]})");
  json merged = doc(R"({"a":1,"b":[],"a":{"c":2}})");
  ASSERT_TRUE(reloco::json_merge_patch(merged, doc(R"({"a":null})")));
  EXPECT_EQ(text(merged), R"({"b":[]})");
}

} // namespace
