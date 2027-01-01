// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// json_schema.hpp. It was also run with the official test suite of JSON Schema for draft 2020-12: all that the draft
// requires is right, but for `\p` in patterns and vocabularies of one's own.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/json_schema.hpp>
#include <reloco/measured_allocator.hpp>

#include <cstddef>
#include <string>

namespace {

using reloco::error;
using reloco::json;
using reloco::json_schema;
using reloco::string_view;

std::string str(string_view v) {
  std::string s;
  for (const char c : v) {
    s += c;
  }
  return s;
}
/** @brief What a schema says about a document: `ok`, or where in the document and which keyword; or an error. */
std::string check(string_view schema, string_view document) {
  const auto s = json::parse(schema);
  const auto d = json::parse(document);
  if (!s || !d) {
    return "no JSON";
  }
  reloco::string where;
  const auto compiled = json_schema::compile(*s, {}, reloco::default_allocator(), where);
  if (!compiled) {
    return "wrong schema at " + str(where.view());
  }
  const auto good = compiled->accepts(*d);
  const auto verdict = compiled->check(*d);
  if (!good || !verdict) {
    return "too much";
  }
  EXPECT_EQ(*good, verdict->valid);
  return verdict->valid ? "ok" : str(verdict->instance.view()) + " " + str(verdict->schema.view());
}

TEST(JsonSchema, Values) {
  EXPECT_EQ(check("true", "1"), "ok");
  EXPECT_EQ(check("false", "1"), " #");
  EXPECT_EQ(check(R"({"type": "integer"})", "1"), "ok");
  EXPECT_EQ(check(R"({"type": "integer"})", "\"1\""), " #/type");
  EXPECT_EQ(check(R"({"type": ["null", "string"]})", "null"), "ok");
  EXPECT_EQ(check(R"({"type": ["null", "string"]})", "false"), " #/type");
  EXPECT_EQ(check(R"({"enum": [1, {"a": 1, "b": 2}]})", R"({"b": 2, "a": 1})"), "ok");
  EXPECT_EQ(check(R"({"enum": [1, "a"]})", "2"), " #/enum");
  EXPECT_EQ(check(R"({"const": [false]})", "[0]"), " #/const");
  EXPECT_EQ(check(R"({"minimum": -3, "exclusiveMaximum": 18446744073709551615})", "18446744073709551614"), "ok");
  EXPECT_EQ(check(R"({"minimum": -3})", "-4"), " #/minimum");
  EXPECT_EQ(check(R"({"exclusiveMaximum": 7})", "7"), " #/exclusiveMaximum");
  EXPECT_EQ(check(R"({"multipleOf": 7})", "-21"), "ok");
  EXPECT_EQ(check(R"({"multipleOf": 7})", "20"), " #/multipleOf");
  EXPECT_EQ(check(R"({"multipleOf": 7})", "\"text\""), "ok");
}

TEST(JsonSchema, Texts) {
  EXPECT_EQ(check(R"({"maxLength": 2})", "\"\u4F60\u597D\""), "ok"); // characters, not bytes
  EXPECT_EQ(check(R"({"minLength": 3})", "\"\u4F60\u597D\""), " #/minLength");
  EXPECT_EQ(check(R"({"pattern": "^a+$"})", "\"aaa\""), "ok");
  EXPECT_EQ(check(R"({"pattern": "^a+$"})", "\"aab\""), " #/pattern");
  EXPECT_EQ(check("{\"pattern\": \"^\u00E9{2}.$\"}", "\"\u00E9\u00E9\u4F60\""), "ok");
  EXPECT_EQ(check(R"x({"properties": {"x": {"pattern": "(?=a)"
}
}
})x",
                  "1"),
            "wrong schema at #/properties/x");
}

TEST(JsonSchema, Lists) {
  EXPECT_EQ(check(R"({"items": {"type": "integer"}})", "[1, 2, \"x\"]"), "/2 #/items/type");
  EXPECT_EQ(check(R"({"prefixItems": [{"type": "string"}], "items": false})", "[\"a\", 1]"), "/1 #/items");
  EXPECT_EQ(check(R"({"items": [{"type": "string"}], "additionalItems": {"type": "null"}})", "[\"a\", null]"), "ok");
  EXPECT_EQ(check(R"({"contains": {"const": 1}, "minContains": 2, "maxContains": 3})", "[1, 0, 1]"), "ok");
  EXPECT_EQ(check(R"({"contains": {"const": 1}, "minContains": 2})", "[1, 0]"), " #/contains");
  EXPECT_EQ(check(R"({"contains": {"const": 1}, "maxContains": 1})", "[1, 1]"), " #/contains");
  EXPECT_EQ(check(R"({"minItems": 1, "maxItems": 2})", "[1, 2, 3]"), " #/maxItems");
  EXPECT_EQ(check(R"({"uniqueItems": true})", R"([1, true, [1], [true], {"a": 1}, {"a": 2}])"), "ok");
  EXPECT_EQ(check(R"({"uniqueItems": true})", R"([{"a": 1, "b": 2}, 5, {"b": 2, "a": 1}])"), " #/uniqueItems");
}

TEST(JsonSchema, Objects) {
  constexpr string_view server = R"({"type": "object", "required": ["host", "port"],
    "properties": {"host": {"type": "string"}, "port": {"type": "integer", "minimum": 1, "maximum": 65535}},
    "patternProperties": {"^x-": {"type": "string"}}, "additionalProperties": false})";
  EXPECT_EQ(check(server, R"({"port": 80, "host": "a", "x-y": "z"})"), "ok");
  EXPECT_EQ(check(server, R"({"port": 80})"), " #/required");
  EXPECT_EQ(check(server, R"({"port": 0, "host": "a"})"), "/port #/properties/port/minimum");
  EXPECT_EQ(check(server, R"({"port": 80, "host": "a", "x-y": 1})"), "/x-y #/patternProperties/^x-/type");
  EXPECT_EQ(check(server, R"({"port": 80, "host": "a", "a/b": 1})"), "/a~1b #/additionalProperties");
  EXPECT_EQ(check(R"({"propertyNames": {"maxLength": 2}})", R"({"ab": 1, "abc": 1})"),
            "/abc #/propertyNames/maxLength");
  EXPECT_EQ(check(R"({"minProperties": 1})", "{}"), " #/minProperties");
  EXPECT_EQ(check(R"({"dependentRequired": {"a": ["b"]}})", R"({"a": 1})"), " #/dependentRequired");
  EXPECT_EQ(check(R"({"dependencies": {"a": ["b"], "c": {"required": ["d"]}}})", R"({"c": 1})"),
            " #/dependencies/c/required");
  EXPECT_EQ(check(R"({"dependentSchemas": {"a": {"required": ["b"]}}})", R"({"b": 1})"), "ok");
}

TEST(JsonSchema, Choices) {
  EXPECT_EQ(check(R"({"allOf": [{"minimum": 1}, {"maximum": 3}]})", "4"), " #/allOf/1/maximum");
  EXPECT_EQ(check(R"({"anyOf": [{"maximum": 1}, {"minimum": 3}]})", "2"), " #/anyOf");
  EXPECT_EQ(check(R"({"oneOf": [{"minimum": 1}, {"minimum": 3}]})", "2"), "ok");
  EXPECT_EQ(check(R"({"oneOf": [{"minimum": 1}, {"minimum": 3}]})", "4"), " #/oneOf");
  EXPECT_EQ(check(R"({"not": {"type": "null"}})", "null"), " #/not");
  constexpr string_view branch = R"({"if": {"minimum": 10}, "then": {"multipleOf": 10}, "else": {"minimum": 5}})";
  EXPECT_EQ(check(branch, "20"), "ok");
  EXPECT_EQ(check(branch, "21"), " #/then/multipleOf");
  EXPECT_EQ(check(branch, "4"), " #/else/minimum");
}

TEST(JsonSchema, Unevaluated) {
  constexpr string_view s = R"({"allOf": [{"properties": {"a": true}}], "anyOf": [{"properties": {"b": {"const": 1}}},
    {"properties": {"c": true}}], "unevaluatedProperties": false})";
  EXPECT_EQ(check(s, R"({"a": 1, "b": 1, "c": 1})"), "ok");
  EXPECT_EQ(check(s, R"({"a": 1, "b": 2, "c": 1})"), "/b #/unevaluatedProperties"); // that choice was not taken
  EXPECT_EQ(check(R"({"prefixItems": [true], "contains": {"const": 5}, "unevaluatedItems": false})", "[1, 5]"), "ok");
  EXPECT_EQ(check(R"({"prefixItems": [true], "contains": {"const": 5}, "unevaluatedItems": false})", "[1, 5, 6]"),
            "/2 #/unevaluatedItems");
}

TEST(JsonSchema, References) {
  constexpr string_view tree = R"({"$ref": "#/$defs/node", "$defs": {"node": {"type": "object", "required": ["value"],
    "properties": {"value": {"type": "integer"}, "below": {"items": {"$ref": "#/$defs/node"}}}}}})";
  EXPECT_EQ(check(tree, R"({"value": 1, "below": [{"value": 2}, {"value": 3, "below": []}]})"), "ok");
  EXPECT_EQ(check(tree, R"({"value": 1, "below": [{"value": 2}, {"value": "3"}]})"),
            "/below/1/value #/$defs/node/properties/value/type");
  EXPECT_EQ(check(R"({"$ref": "#name", "$defs": {"x": {"$anchor": "name", "minimum": 3}}})", "2"),
            " #/$defs/x/minimum");
  EXPECT_EQ(check(R"({"$ref": "#/other/a~1b", "other": {"a/b": {"minimum": 3}}})", "2"), " #/other/a~1b/minimum");
  EXPECT_EQ(check(R"({"not": {"$ref": "#/nothing"}})", "2"), "wrong schema at #/not");
  EXPECT_EQ(check(R"({"$ref": "#"})", "2"), "too much"); // for ever

  // A list of anything, and one that says of what: the outermost name counts.
  constexpr string_view lists = R"({"$id": "http://example.com/numbers", "$ref": "list",
    "$defs": {"item": {"$dynamicAnchor": "item", "type": "integer"},
              "list": {"$id": "list", "items": {"$dynamicRef": "#item"},
                       "$defs": {"item": {"$dynamicAnchor": "item"}}}}})";
  EXPECT_EQ(check(lists, "[1, 2]"), "ok");
  EXPECT_EQ(check(lists, "[1, \"a\"]"), "/1 #/$defs/item/type");
}

TEST(JsonSchema, OtherDocuments) {
  const auto schema = json::parse(R"({"$id": "http://example.com/a/main.json", "$ref": "../b/port.json#/$defs/port"})");
  const auto port = json::parse(R"({"$defs": {"port": {"type": "integer", "maximum": 65535}}})");
  ASSERT_TRUE(schema && port);
  EXPECT_EQ(json_schema::compile(*schema).error(), error::not_found);
  const reloco::array<reloco::json_schema_document, 1> others{
      {{"http://example.com/b/port.json", reloco::value_ref<const json>(*port)}}};
  const auto s = json_schema::compile(*schema, others.as_span());
  ASSERT_TRUE(s);
  const auto verdict = s->check(json(70000));
  ASSERT_TRUE(verdict);
  EXPECT_EQ(str(verdict->schema.view()), "http://example.com/b/port.json#/$defs/port/maximum");
}

TEST(JsonSchema, WrongSchemas) {
  for (const string_view s :
       {string_view("1"), string_view(R"({"type": "any"})"), string_view(R"({"minimum": "1"})"),
        string_view(R"({"multipleOf": 0})"), string_view(R"({"required": "a"})"), string_view(R"({"maxLength": -1})"),
        string_view(R"({"properties": []})"), string_view(R"({"allOf": {}})"), string_view(R"({"enum": 1})")}) {
    EXPECT_EQ(check(s, "1"), "wrong schema at #") << str(s);
  }
}

TEST(JsonSchema, Limits) {
  // Each level doubles what there is to try.
  const auto schema = json::parse(R"({"anyOf": [{"required": ["x"], "properties": {"a": {"$ref": "#"}}},
    {"properties": {"a": {"allOf": [{"$ref": "#"}, {"$ref": "#"}]}}}]})");
  std::string text = "1";
  for (int i = 0; i < 60; ++i) {
    text = "{\"a\": " + text + "}";
  }
  const auto document = json::parse(string_view(text.data(), text.size()));
  ASSERT_TRUE(schema && document);
  const auto s = json_schema::compile(*schema);
  ASSERT_TRUE(s);
  reloco::json_schema_limits limits;
  limits.max_steps = 100000;
  EXPECT_EQ(s->accepts(*document, reloco::default_allocator(), limits).error(), error::capacity_exceeded);
}

TEST(JsonSchema, WithoutMemory) {
  const auto schema = json::parse(R"({"properties": {"a": {"enum": ["x", "y"]}}, "additionalProperties": false})");
  const auto document = json::parse(R"({"a": "x", "b": 1})");
  ASSERT_TRUE(schema && document);
  bool worked = false;
  for (std::size_t limit = 0; limit < 20000; limit += 200) {
    const reloco::measured_allocator memory("schema", reloco::default_allocator(), limit);
    {
      const auto s = json_schema::compile(*schema, {}, memory.ref());
      const auto v = s ? s->check(*document, memory.ref()) : reloco::unexpected(s.error());
      EXPECT_TRUE(v ? !v->valid : v.error() == error::allocation_failed);
      worked = v.has_value();
    }
    EXPECT_EQ(memory.stats().live, 0U);
  }
  EXPECT_TRUE(worked);
}

} // namespace
