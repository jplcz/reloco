// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Streaming CBOR and JSON readers/writers and the json value, built without RELOCO_ENABLE_FLOAT
// (test_json_float.cpp covers the float path in its own executable).

#include "reloco/lifetime.hpp"
#include <cstddef>
#include <gtest/gtest.h>
#include <reloco/json.hpp>

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

using reloco::data_kind;
using reloco::error;
using reloco::json;

namespace {

struct budget_allocator_tag {};
long budget = -1;
long outstanding = 0;

} // namespace

template <> struct reloco::allocator_traits<budget_allocator_tag> {
  using context_type = void;
  static reloco::result<reloco::mem_block> allocate(std::size_t bytes, std::size_t alignment) noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      if (budget == 0) {
        return reloco::unexpected(reloco::error::allocation_failed);
      }
      if (budget > 0) {
        --budget;
      }
      // malloc, not aligned_alloc: macOS rejects alignments below sizeof(void *), and MSVC has none.
      RELOCO_UNSAFE("the counting allocator returns malloc blocks, freed by its deallocate") {
        void *p = alignment <= alignof(std::max_align_t) ? std::malloc(bytes == 0 ? 1 : bytes) : nullptr;
        if (p == nullptr) {
          return reloco::unexpected(reloco::error::allocation_failed);
        }
        ++outstanding;
        return reloco::mem_block{p, bytes};
      }
    }
  }
  static void deallocate(void *p, std::size_t) noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      --outstanding;
      RELOCO_UNSAFE("the values pass back only blocks the counting allocator returned, each once") { std::free(p); }
    }
  }
};

namespace {

std::vector<std::byte> unhex(const std::string &h) {
  std::vector<std::byte> out;
  for (std::size_t i = 0; i + 1 < h.size(); i += 2) {
    out.push_back(static_cast<std::byte>(std::stoul(h.substr(i, 2), nullptr, 16)));
  }
  return out;
}

std::string tohex(reloco::span<const std::byte> b) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    const std::string digits = "0123456789abcdef";
    std::string out;
    for (const std::byte x : b) {
      out += digits[static_cast<unsigned>(x) >> 4U];
      out += digits[static_cast<unsigned>(x) & 0xFU];
    }
    return out;
  }
}

reloco::span<const std::byte> view(const std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) {
  return {v.data(), v.size()};
}
reloco::span<const std::byte> view(const reloco::vector<std::byte> &v RELOCO_LIFETIMEBOUND) {
  return {v.data(), v.size()};
}

std::string str(reloco::string_view s) {
  RELOCO_UNSAFE("test code: pointers and iterators passed come from the same live container") {
    return std::string(s.data(), s.size());
  }
}

/** @brief Writes with a cbor_writer into a buffer and returns the hex. */
template <typename F> std::string cbor_hex(F &&write) {
  std::vector<std::byte> storage(512);
  reloco::buffer_sink sink(reloco::span<std::byte>(storage.data(), storage.size()));
  reloco::cbor_writer w(sink);
  write(w);
  EXPECT_TRUE(w.finish());
  return tohex(sink.written());
}

template <typename F> std::string json_text(F &&write, int indent = -1) {
  reloco::string out;
  reloco::string_sink sink(out);
  reloco::json_writer w(sink, indent);
  write(w);
  EXPECT_TRUE(w.finish());
  return str(out.view());
}

/** @brief A compact rendering of a reader's events, for comparing whole streams. */
template <typename Reader, typename Decode> std::string events(Reader &r, Decode &&decode) {
  RELOCO_UNSAFE("test code: pointers and iterators passed come from the same live container") {
    std::string out;
    for (;;) {
      auto e = r.next();
      if (!e) {
        return out + "error";
      }
      switch (e.value().kind) {
      case data_kind::end:
        return out;
      case data_kind::null:
        out += "null ";
        break;
      case data_kind::undefined:
        out += "undef ";
        break;
      case data_kind::boolean:
        out += e.value().boolean ? "true " : "false ";
        break;
      case data_kind::integer:
        out += std::to_string(e.value().as_int64()) + " ";
        break;
      case data_kind::unsigned_integer:
        out += std::to_string(e.value().as_uint64()) + " ";
        break;
      case data_kind::float_bits:
        out += "f:" + std::to_string(e.value().value) + " ";
        break;
      case data_kind::number_text:
        out += "n:" + str(e.value().text()) + " ";
        break;
      case data_kind::text:
      case data_kind::bytes:
        out += (e.value().kind == data_kind::text ? "\"" : "h'") + decode(e.value()) +
               (e.value().kind == data_kind::text ? "\" " : "' ");
        break;
      case data_kind::begin_array:
        out += e.value().sized ? "[" + std::to_string(e.value().value) + " " : "[_ ";
        break;
      case data_kind::end_array:
        out += "] ";
        break;
      case data_kind::begin_object:
        out += e.value().sized ? "{" + std::to_string(e.value().value) + " " : "{_ ";
        break;
      case data_kind::end_object:
        out += "} ";
        break;
      case data_kind::tag:
        out += "tag" + std::to_string(e.value().value) + " ";
        break;
      case data_kind::simple:
        out += "simple" + std::to_string(e.value().value) + " ";
        break;
      }
    }
  }
}

std::string cbor_events(const std::string &hex) {
  const auto bytes = unhex(hex);
  reloco::cbor_reader r(view(bytes));
  auto decode = [](const reloco::data_event &e) {
    std::vector<std::byte> buf(static_cast<std::size_t>(e.value));
    auto n = reloco::cbor_reader::decode_string(e, reloco::span<std::byte>(buf.data(), buf.size()));
    EXPECT_TRUE(n);
    std::string s;
    for (const std::byte b : buf) {
      s += static_cast<char>(b);
    }
    return e.kind == data_kind::bytes ? tohex(view(buf)) : s;
  };
  std::string out = events(r, decode);
  if (r.consumed() != bytes.size() && out.find("error") == std::string::npos) {
    out += "trailing";
  }
  return out;
}

std::string json_events(const std::string &text) {
  reloco::json_reader r(reloco::string_view(text.data(), text.size()));
  auto decode = [](const reloco::data_event &e) {
    std::string buf(static_cast<std::size_t>(e.value), '\0');
    auto n = reloco::json_reader::decode_string(e, reloco::span<char>(buf.data(), buf.size()));
    EXPECT_TRUE(n);
    return buf;
  };
  return events(r, decode);
}

class CborTest : public ::testing::Test {};
class JsonStreamTest : public ::testing::Test {};
class JsonValueTest : public ::testing::Test {
protected:
  void TearDown() override {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      budget = -1;
      EXPECT_EQ(outstanding, 0);
    }
  }
};

// ---- CBOR -----------------------------------------------------------------------------------------------------

TEST_F(CborTest, ReadsRfc8949AppendixA) {
  struct vector_case {
    std::string hex;
    std::string events;
  };
  const std::vector<vector_case> cases = {
      {"00", "0 "},
      {"17", "23 "},
      {"1818", "24 "},
      {"1903e8", "1000 "},
      {"1b000000e8d4a51000", "1000000000000 "},
      {"1bffffffffffffffff", "18446744073709551615 "},
      {"20", "-1 "},
      {"3903e7", "-1000 "},
      {"3b7fffffffffffffff", "-9223372036854775808 "},
      {"f90000", "f:0 "},
      {"f98000", "f:9223372036854775808 "},
      {"f93c00", "f:4607182418800017408 "},
      {"f97bff", "f:4679235614791434240 "},             // 65504.0
      {"fa47c35000", "f:4681608360884174848 "},         // 100000.0
      {"f90001", "f:4499096027743125504 "},             // 5.960464477539063e-8
      {"fb3ff199999999999a", "f:4607632778762754458 "}, // 1.1
      {"f97c00", "f:9218868437227405312 "},             // infinity
      {"f97e00", "f:9221120237041090560 "},             // NaN
      {"f4", "false "},
      {"f6", "null "},
      {"f7", "undef "},
      {"f0", "simple16 "},
      {"f8ff", "simple255 "},
      {"c074323031332d30332d32315432303a30343a30305a", "tag0 \"2013-03-21T20:04:00Z\" "},
      {"4401020304", "h'01020304' "},
      {"62c3bc", "\"\xc3\xbc\" "},
      {"8301820203820405", "[3 1 [2 2 3 ] [2 4 5 ] ] "},
      {"a201020304", "{2 1 2 3 4 } "},
      {"826161a161626163", "[2 \"a\" {1 \"b\" \"c\" } ] "},
      {"5f42010243030405ff", "h'0102030405' "},
      {"7f657374726561646d696e67ff", "\"streaming\" "},
      {"9fff", "[_ ] "},
      {"9f018202039f0405ffff", "[_ 1 [2 2 3 ] [_ 4 5 ] ] "},
      {"bf6346756ef563416d7421ff", "{_ \"Fun\" true \"Amt\" -2 } "},
  };
  for (const vector_case &c : cases) {
    EXPECT_EQ(cbor_events(c.hex), c.events) << c.hex;
  }
}

TEST_F(CborTest, RejectsMalformedInput) {
  const std::vector<std::string> bad = {
      "",                   // nothing
      "18",                 // truncated argument
      "1c",                 // reserved additional information
      "62c3",               // truncated string
      "62c328",             // invalid UTF-8
      "ff",                 // break outside an indefinite container
      "8201",               // array missing an element
      "bf01ff",             // indefinite map with a key but no value
      "5f6161ff",           // text chunk inside a byte string
      "5f5f4101ffff",       // nested indefinite chunk
      "c6ff",               // tag before break
      "f818",               // two-byte simple value below 32
      "9b00000000ffffffff", // count the input cannot hold
      "3bffffffffffffffff", // below INT64_MIN (out_of_range)
  };
  for (const std::string &h : bad) {
    EXPECT_EQ(cbor_events(h).find("error") != std::string::npos, true) << h;
  }
  std::string deep;
  for (std::size_t i = 0; i <= reloco::data_max_depth; ++i) {
    deep += "81";
  }
  deep += "00";
  const auto bytes = unhex(deep);
  reloco::cbor_reader r(view(bytes));
  reloco::result<reloco::data_event> e = r.next();
  while (e && e.value().kind != data_kind::end) {
    e = r.next();
  }
  ASSERT_FALSE(e);
  EXPECT_EQ(e.error(), error::capacity_exceeded);
}

TEST_F(CborTest, StopsAfterOneItemForSequences) {
  EXPECT_EQ(cbor_events("0102"), "1 trailing");
  EXPECT_EQ(cbor_events("a10102ff"), "{1 1 2 } trailing"); // a break after the item is not part of it
  const auto bytes = unhex("820102f5");
  reloco::cbor_reader r(view(bytes));
  while (r.next().value().kind != data_kind::end) {
  }
  EXPECT_EQ(r.consumed(), 3U);
}

TEST_F(CborTest, WritesPreferredSerialization) {
  EXPECT_EQ(cbor_hex([](reloco::cbor_writer &w) { w.value(0); }), "00");
  EXPECT_EQ(cbor_hex([](reloco::cbor_writer &w) { w.value(24); }), "1818");
  EXPECT_EQ(cbor_hex([](reloco::cbor_writer &w) { w.value(1000000); }), "1a000f4240");
  EXPECT_EQ(cbor_hex([](reloco::cbor_writer &w) { w.value(UINT64_MAX); }), "1bffffffffffffffff");
  EXPECT_EQ(cbor_hex([](reloco::cbor_writer &w) { w.value(-1000); }), "3903e7");
  EXPECT_EQ(cbor_hex([](reloco::cbor_writer &w) { w.value(INT64_MIN); }), "3b7fffffffffffffff");
  struct float_case {
    std::uint64_t bits;
    std::string hex;
  };
  const std::vector<float_case> floats = {
      {0x0000000000000000ULL, "f90000"},
      {0x8000000000000000ULL, "f98000"},
      {0x3ff8000000000000ULL, "f93e00"},
      {0x40effc0000000000ULL, "f97bff"},
      {0x40f86a0000000000ULL, "fa47c35000"},
      {0x47efffffe0000000ULL, "fa7f7fffff"},
      {0x7e37e43c8800759cULL, "fb7e37e43c8800759c"},
      {0x3e70000000000000ULL, "f90001"},
      {0x3f10000000000000ULL, "f90400"},
      {0xc010000000000000ULL, "f9c400"},
      {0xc010666666666666ULL, "fbc010666666666666"},
      {0x7ff0000000000000ULL, "f97c00"},
      {0xfff0000000000000ULL, "f9fc00"},
      {0x7ff8000000000000ULL, "f97e00"},
      {0x000012688b70e62bULL, "fb000012688b70e62b"},
      {0x3ff199999999999aULL, "fb3ff199999999999a"},
  };
  for (const float_case &f : floats) {
    EXPECT_EQ(cbor_hex([&f](reloco::cbor_writer &w) { w.float_bits(f.bits); }), f.hex);
    // And back: the reader widens to the same double bits.
    const auto bytes = unhex(f.hex);
    reloco::cbor_reader r(view(bytes));
    EXPECT_EQ(r.next().value().value, f.bits) << f.hex;
  }
}

TEST_F(CborTest, WritesContainersAndStrings) {
  EXPECT_EQ(cbor_hex([](reloco::cbor_writer &w) {
              w.begin_object(2).key("a").value(1).key("b").begin_array(2).value(2).value(3).end_array().end_object();
            }),
            "a26161016162820203");
  EXPECT_EQ(cbor_hex([](reloco::cbor_writer &w) {
              w.begin_array() << 1;
              w.begin_array(2) << 2 << 3;
              w.end_array().begin_array() << 4 << 5;
              w.end_array().end_array();
            }),
            "9f018202039f0405ffff");
  EXPECT_EQ(cbor_hex([](reloco::cbor_writer &w) { w.tag(0).value("2013-03-21T20:04:00Z"); }),
            "c074323031332d30332d32315432303a30343a30305a");
  const std::vector<std::byte> raw = unhex("01020304");
  EXPECT_EQ(cbor_hex([&raw](reloco::cbor_writer &w) {
              w << nullptr << true;
              w.undefined().bytes(view(raw)).simple(16);
            }),
            "f6f5f74401020304f0");
}

TEST_F(CborTest, WriterErrorsStick) {
  std::vector<std::byte> storage(4);
  reloco::buffer_sink sink(reloco::span<std::byte>(storage.data(), storage.size()));
  reloco::cbor_writer w(sink);
  w.value("too long for the buffer").value(1);
  EXPECT_EQ(w.finish().error(), error::capacity_exceeded);

  std::vector<std::byte> big(64);
  reloco::buffer_sink s2(reloco::span<std::byte>(big.data(), big.size()));
  reloco::cbor_writer a(s2);
  a.begin_array().end_object();
  EXPECT_EQ(a.finish().error(), error::invalid_state);
  reloco::cbor_writer b(s2);
  b.begin_array();
  EXPECT_EQ(b.finish().error(), error::invalid_state);
  reloco::cbor_writer c(s2);
  c.string(reloco::string_view("\xff", 1));
  EXPECT_EQ(c.finish().error(), error::invalid_argument);
  reloco::cbor_writer d(s2);
  d.simple(24);
  EXPECT_EQ(d.finish().error(), error::invalid_argument);
}

TEST_F(CborTest, SkipJumpsOverAContainer) {
  const auto bytes = unhex("83a2616101616282020381f501"); // [{"a":1,"b":[2,3]}, [true], 1]
  reloco::cbor_reader r(view(bytes));
  EXPECT_EQ(r.next().value().kind, data_kind::begin_array);
  EXPECT_EQ(r.next().value().kind, data_kind::begin_object);
  ASSERT_TRUE(r.skip());
  EXPECT_EQ(r.next().value().kind, data_kind::begin_array);
  ASSERT_TRUE(r.skip());
  EXPECT_EQ(r.next().value().as_uint64(), 1U);
  EXPECT_EQ(r.next().value().kind, data_kind::end_array);
  EXPECT_EQ(r.next().value().kind, data_kind::end);
}

// ---- JSON stream ----------------------------------------------------------------------------------------------

TEST_F(JsonStreamTest, ReadsEvents) {
  EXPECT_EQ(json_events(R"( {"a" : [1, -2, true, false, null, "x"], "b":{}} )"),
            "{_ \"a\" [_ 1 -2 true false null \"x\" ] \"b\" {_ } } ");
  EXPECT_EQ(json_events("18446744073709551615"), "18446744073709551615 ");
  EXPECT_EQ(json_events("-9223372036854775808"), "-9223372036854775808 ");
  EXPECT_EQ(json_events("18446744073709551616"), "n:18446744073709551616 ");
  EXPECT_EQ(json_events("-9223372036854775809"), "n:-9223372036854775809 ");
  EXPECT_EQ(json_events("[0, -0, 1.5, 2e10, -3E-2]"), "[_ 0 0 n:1.5 n:2e10 n:-3E-2 ] ");
  EXPECT_EQ(json_events(R"("\"\\\/\b\f\n\r\t\u0041\u00e9\u20ac\ud83d\ude00")"),
            "\"\"\\/\b\f\n\r\tA\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80\" ");
  EXPECT_EQ(json_events("\"\xe6\xb0\xb4\""), "\"\xe6\xb0\xb4\" ");
}

TEST_F(JsonStreamTest, IsStrict) {
  const std::vector<std::string> bad = {
      "",       " ",       "[1,]",      "{\"a\":1,}",  "01",          "1.",       ".5",
      "-",      "+1",      "[1 2]",     "{\"a\" 1}",   "{1:2}",       "'a'",      "tru",
      "nul",    "\"\\x\"", "\"\x01\"",  "\"\\ud800\"", "\"\\udc00\"", "[\"a\"]x", "\"\xff\"",
      "[",      "{",       "\"abc",     "1e",          "1e+",         "--1",      "[1,,2]",
      "/*c*/1", "[1]//",   "\"\\u12\"", "NaN",         "Infinity",    "{\"a\"}",  "1 2",
  };
  for (const std::string &t : bad) {
    EXPECT_NE(json_events(t).find("error"), std::string::npos) << t;
  }
  std::string ok(reloco::data_max_depth, '[');
  ok += std::string(reloco::data_max_depth, ']');
  EXPECT_EQ(json_events(ok).find("error"), std::string::npos);
  const std::string deep = "[" + ok + "]";
  reloco::json_reader r(reloco::string_view(deep.data(), deep.size()));
  reloco::result<reloco::data_event> e = r.next();
  while (e && e.value().kind != data_kind::end) {
    e = r.next();
  }
  ASSERT_FALSE(e);
  EXPECT_EQ(e.error(), error::capacity_exceeded);
}

TEST_F(JsonStreamTest, NegativeZeroIsUnsigned) {
  // `integer` events are negative; -0 reads as unsigned 0, as writing it back gives (found by fuzzing).
  reloco::json_reader r("-0");
  const auto e = r.next();
  ASSERT_TRUE(e);
  EXPECT_EQ(e->kind, data_kind::unsigned_integer);
  EXPECT_EQ(e->value, 0U);
  reloco::json_reader negative("-1");
  EXPECT_EQ(negative.next().value().kind, data_kind::integer);
}

TEST_F(JsonStreamTest, ErrorIsFinal) {
  // The key is read before its missing colon is found; reading on must not resume after it (found by fuzzing).
  const std::string text = R"({"a""b":1})";
  reloco::json_reader r(reloco::string_view(text.data(), text.size()));
  EXPECT_EQ(r.next().value().kind, data_kind::begin_object);
  EXPECT_EQ(r.next().error(), error::bad_message);
  EXPECT_EQ(r.next().error(), error::bad_message);
  EXPECT_FALSE(r.skip());
}

TEST_F(CborTest, ErrorIsFinal) {
  const auto bytes = unhex("82ff01"); // a break inside a definite array
  reloco::cbor_reader r(view(bytes));
  EXPECT_EQ(r.next().value().kind, data_kind::begin_array);
  EXPECT_EQ(r.next().error(), error::bad_message);
  EXPECT_EQ(r.next().error(), error::bad_message);
}

TEST_F(JsonStreamTest, WritesCompactAndIndented) {
  auto doc = [](reloco::json_writer &w) {
    w.begin_object().key("a").begin_array() << 1 << -2 << true << nullptr;
    w.end_array().key("b").begin_object().end_object().key("c").begin_array().end_array().key("d") << "x\"y\n";
    w.end_object();
  };
  EXPECT_EQ(json_text(doc), R"({"a":[1,-2,true,null],"b":{},"c":[],"d":"x\"y\n"})");
  EXPECT_EQ(json_text(doc, 2), "{\n  \"a\": [\n    1,\n    -2,\n    true,\n    null\n  ],\n  \"b\": {},\n  \"c\": [],\n"
                               "  \"d\": \"x\\\"y\\n\"\n}");
  EXPECT_EQ(json_text([](reloco::json_writer &w) { w.value(reloco::string_view("\x01\x1f\x7f", 3)); }),
            "\"\\u0001\\u001f\x7f\"");
}

TEST_F(JsonStreamTest, WritesCborOnlyItemsPerRfc8949Section61) {
  const std::vector<std::byte> raw = unhex("fbff00");
  EXPECT_EQ(json_text([&raw](reloco::json_writer &w) {
              w.begin_array().bytes(view(raw)).undefined().tag(1).value(5).end_array();
            }),
            R"(["-_8A",null,5])");
  // A string where a key belongs is the key, so CBOR maps transcode directly.
  EXPECT_EQ(json_text([](reloco::json_writer &w) { w.begin_object(1).string("k").string("v").end_object(); }),
            R"({"k":"v"})");
  EXPECT_EQ(json_text([](reloco::json_writer &w) { w.number_text("-1.5e3"); }), "-1.5e3");
}

TEST_F(JsonStreamTest, WriterErrors) {
  reloco::string out;
  reloco::string_sink sink(out);
  auto expect = [&sink](error want, auto &&write) {
    reloco::json_writer w(sink);
    write(w);
    EXPECT_EQ(w.finish().error(), want);
  };
  expect(error::invalid_state, [](reloco::json_writer &w) { w.begin_object().value(1); });
  expect(error::invalid_state, [](reloco::json_writer &w) { w.begin_array().key("a"); });
  expect(error::invalid_state, [](reloco::json_writer &w) { w.begin_object().key("a").end_object(); });
  expect(error::invalid_state, [](reloco::json_writer &w) { w.begin_array().end_object(); });
  expect(error::invalid_state, [](reloco::json_writer &w) { w.value(1).value(2); });
  expect(error::invalid_state, [](reloco::json_writer &) {});
  expect(error::invalid_argument, [](reloco::json_writer &w) { w.value(reloco::string_view("\xc3", 1)); });
  expect(error::invalid_argument, [](reloco::json_writer &w) { w.number_text("01"); });
  // Without RELOCO_ENABLE_FLOAT, floats are written in integer arithmetic, for a limited range only.
  expect(error::unsupported_operation, [](reloco::json_writer &w) { w.float_bits(0x0000000000000001ULL); });
  expect(error::unsupported_operation, [](reloco::json_writer &w) { w.simple(16); });
  expect(error::capacity_exceeded, [](reloco::json_writer &w) {
    for (std::size_t i = 0; i <= reloco::data_max_depth; ++i) {
      w.begin_array();
    }
  });
}

// ---- json value -----------------------------------------------------------------------------------------------

TEST_F(JsonValueTest, ParseAndRead) {
  auto doc = json::parse(R"({"name":"eth0","mtu":1500,"neg":-7,"up":true,"addrs":["10.0.0.1","fe80::1"],"n":null})");
  ASSERT_TRUE(doc);
  const json &j = doc.value();
  EXPECT_TRUE(j.is_object());
  EXPECT_EQ(j.size(), 6U);
  EXPECT_EQ(j["mtu"].get<std::uint16_t>().value(), 1500);
  EXPECT_EQ(j["mtu"].get<std::int8_t>().error(), error::out_of_range);
  EXPECT_EQ(j["neg"].get<int>().value(), -7);
  EXPECT_EQ(j["neg"].get<unsigned>().error(), error::out_of_range);
  EXPECT_EQ(j["name"].get<int>().error(), error::invalid_argument);
  EXPECT_EQ(str(j["addrs"][1].get<reloco::string_view>().value()), "fe80::1");
  EXPECT_EQ(j["addrs"][2].get<reloco::string_view>().error(), error::not_found);
  EXPECT_EQ(j["missing"]["deeper"][0].get<bool>().error(), error::not_found);
  EXPECT_FALSE(j["missing"].exists());
  EXPECT_TRUE(j["missing"].is_null());
  EXPECT_TRUE(j["n"].exists());
  EXPECT_TRUE(j.value("up", false));
  EXPECT_EQ(j.value("mtu", 0), 1500);
  EXPECT_EQ(j.value("absent", 9), 9);
  EXPECT_EQ(j.value("name", 9), 9); // wrong type: the fallback
  EXPECT_EQ(str(j.value("name", "none")), "eth0");
  EXPECT_EQ(str(j["addrs"].value("x", "none")), "none");
  EXPECT_TRUE(j.contains("up"));
  EXPECT_EQ(str(j["addrs"].try_get().value().get().type_name()), "array");
  EXPECT_EQ(j.try_at("absent").error(), error::not_found);
  EXPECT_EQ(j.try_at(std::size_t{0}).error(), error::invalid_argument);
  EXPECT_EQ(j["addrs"].try_get().value().get().try_at(std::size_t{5}).error(), error::out_of_bounds);
  // The last of repeated keys wins, as when parsing into a map.
  const auto repeated = json::parse(R"({"k":1,"k":2})");
  EXPECT_EQ(repeated.value()["k"].get<int>().value(), 2);
  // Escaped keys and strings.
  auto esc = json::parse(R"({"a\u0062":"c\td"})");
  ASSERT_TRUE(esc);
  EXPECT_EQ(str(esc.value()["ab"].get<reloco::string_view>().value()), "c\td");
}

TEST_F(JsonValueTest, FloatsNeedTheOptIn) {
  RELOCO_UNSAFE("test code: pointers and iterators passed come from the same live container") {
    EXPECT_EQ(json::parse("1.5").error(), error::unsupported_operation);
    EXPECT_EQ(json::parse("[1e3]").error(), error::unsupported_operation);
    // CBOR floats are kept as bits and written back exactly.
    const auto bytes = unhex("82f93e00fb3ff199999999999a");
    auto j = json::from_cbor(view(bytes));
    ASSERT_TRUE(j);
    EXPECT_EQ(j.value()[0].try_get().value().get().float_bits().value(), 0x3ff8000000000000ULL);
    std::vector<std::byte> out(32);
    auto n = j.value().to_cbor(reloco::span<std::byte>(out.data(), out.size()));
    ASSERT_TRUE(n);
    EXPECT_EQ(tohex(reloco::span<const std::byte>(out.data(), n.value())), "82f93e00fb3ff199999999999a");
    // Dumping writes them in integer arithmetic.
    auto text = j.value().dump();
    ASSERT_TRUE(text);
    EXPECT_EQ(std::string(text.value().data(), text.value().size()), "[1.5,1.1]");
  }
}

TEST_F(JsonValueTest, BuildAndModify) {
  json j;
  EXPECT_TRUE(j.is_null());
  ASSERT_TRUE(j.try_set("ok", true));
  EXPECT_TRUE(j.is_object());
  ASSERT_TRUE(j.try_set("iface", "eth0"));
  ASSERT_TRUE(j.try_set("count", 3U));
  auto list = j.try_set("list", json::array());
  ASSERT_TRUE(list);
  ASSERT_TRUE(list.value().get().try_push_back(1));
  ASSERT_TRUE(list.value().get().try_push_back("two"));
  ASSERT_TRUE(list.value().get().try_push_back(json::object()));
  EXPECT_EQ(str(j.dump().value().view()), R"({"ok":true,"iface":"eth0","count":3,"list":[1,"two",{}]})");

  ASSERT_TRUE(j.try_set("ok", false)); // replaces in place
  EXPECT_EQ(j.size(), 4U);
  EXPECT_EQ(j.try_push_back(1).error(), error::invalid_argument);
  json num(5);
  EXPECT_EQ(num.try_set("a", 1).error(), error::invalid_argument);
  EXPECT_EQ(json::try_string(reloco::string_view("\xff", 1)).error(), error::invalid_argument);

  EXPECT_TRUE(j.erase("count"));
  EXPECT_FALSE(j.erase("count"));
  EXPECT_TRUE(j.try_at("list").value().get().erase(std::size_t{1}));
  EXPECT_EQ(str(j.dump().value().view()), R"({"ok":false,"iface":"eth0","list":[1,{}]})");

  std::string keys;
  for (auto e : j.items()) {
    keys += str(e.key()) + ":" + str(e.value().type_name()) + " ";
  }
  EXPECT_EQ(keys, "ok:boolean iface:string list:array ");
  std::size_t values = 0;
  for (const json &v : j) {
    values += v.is_primitive() ? 1U : 0U;
  }
  EXPECT_EQ(values, 2U);

  // Moving a child over its own parent.
  j = std::move(j.try_at("list").value().get());
  EXPECT_EQ(str(j.dump().value().view()), "[1,{}]");
  j.clear();
  EXPECT_TRUE(j.is_array());
  EXPECT_TRUE(j.empty());
}

TEST_F(JsonValueTest, CborRoundTripAndTranscode) {
  // RFC 8949 Appendix A: {_ "Fun": true, "Amt": -2} and ["a", {_ "b": "c"}].
  auto a = json::from_cbor(view(unhex("bf6346756ef563416d7421ff")));
  ASSERT_TRUE(a);
  EXPECT_EQ(str(a.value().dump().value().view()), R"({"Fun":true,"Amt":-2})");
  auto b = json::from_cbor(view(unhex("826161bf61626163ff")));
  ASSERT_TRUE(b);
  EXPECT_EQ(str(b.value().dump().value().view()), R"(["a",{"b":"c"}])");
  // Written back definite and shortest.
  auto a_cbor = a.value().to_cbor();
  ASSERT_TRUE(a_cbor);
  EXPECT_EQ(tohex(view(a_cbor.value())), "a26346756ef563416d7421");

  auto doc = json::parse(R"({"a":[1,{"b":[[],{}]},"\u00fc"],"c":{"d":null,"e":18446744073709551615}})");
  ASSERT_TRUE(doc);
  auto cbor = doc.value().to_cbor();
  ASSERT_TRUE(cbor);
  auto back = json::from_cbor(view(cbor.value()));
  ASSERT_TRUE(back);
  EXPECT_EQ(back.value(), doc.value());

  // Binary becomes base64url in JSON; undefined reads as null.
  auto bin = json::from_cbor(view(unhex("a2617844fbff0001617af7")));
  ASSERT_TRUE(bin);
  EXPECT_EQ(str(bin.value().dump().value().view()), R"({"x":"-_8AAQ","z":null})");
  EXPECT_EQ(bin.value()["x"].get<reloco::span<const std::byte>>().value().size(), 4U);
}

TEST_F(JsonValueTest, CborErrors) {
  EXPECT_EQ(json::from_cbor(view(unhex("a10102"))).error(), error::unsupported_operation); // integer key
  EXPECT_EQ(json::from_cbor(view(unhex("c11a514b67b0"))).error(), error::unsupported_operation);
  auto tagged =
      json::from_cbor(view(unhex("c11a514b67b0")), reloco::default_allocator(), reloco::json_cbor_tags::ignore);
  ASSERT_TRUE(tagged);
  EXPECT_EQ(tagged.value().get<std::uint32_t>().value(), 1363896240U);
  EXPECT_EQ(json::from_cbor(view(unhex("f0"))).error(), error::unsupported_operation); // simple(16)
  EXPECT_EQ(json::from_cbor(view(unhex("0102"))).error(), error::bad_message);         // trailing
  EXPECT_EQ(json::from_cbor(view(unhex("82"))).error(), error::bad_message);
}

TEST_F(JsonValueTest, EqualityAndClone) {
  EXPECT_EQ(json(1), json(1U));
  EXPECT_NE(json(-1), json(UINT64_MAX));
  EXPECT_NE(json(1), json(true));
  EXPECT_EQ(json::from_float_bits(0), json::from_float_bits(0x8000000000000000ULL));
  EXPECT_NE(json::from_float_bits(0x7ff8000000000000ULL), json::from_float_bits(0x7ff8000000000000ULL));
  auto x = json::parse(R"({"a":[1,2,{"b":"c"}],"d":{}})");
  auto y = json::parse(R"({"a":[1,2,{"b":"c"}],"d":{}})");
  auto z = json::parse(R"({"a":[1,2,{"b":"C"}],"d":{}})");
  auto reordered = json::parse(R"({"d":{},"a":[1,2,{"b":"c"}]})");
  EXPECT_EQ(x.value(), y.value());
  EXPECT_NE(x.value(), z.value());
  EXPECT_NE(x.value(), reordered.value()); // objects compare in order
  // An array inside an object, parsed or built, is the same value (its entries carry no key).
  json built = json::object();
  ASSERT_TRUE(built.try_set("a", json::array()));
  ASSERT_TRUE(built.try_at("a").value().get().try_push_back(1));
  ASSERT_TRUE(built.try_at("a").value().get().try_push_back(2));
  EXPECT_EQ(json::parse(R"({"a":[1,2]})").value(), built);
  auto cbor = built.to_cbor();
  ASSERT_TRUE(cbor);
  EXPECT_EQ(json::from_cbor(reloco::span<const std::byte>(cbor.value().data(), cbor.value().size())).value(), built);
  auto c = x.value().try_clone();
  ASSERT_TRUE(c);
  EXPECT_EQ(c.value(), x.value());
}

TEST_F(JsonValueTest, DeepValuesUseNoStack) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    // Far deeper than any recursive implementation could survive in a small stack; the readers and writers stop at
    // data_max_depth, but the value itself has no limit.
    json deep;
    json *p = &deep;
    for (int i = 0; i < 200000; ++i) {
      auto next = p->try_push_back(json::object());
      ASSERT_TRUE(next);
      auto inner = next.value().get().try_set("k", json::array());
      ASSERT_TRUE(inner);
      p = &inner.value().get();
    }
    auto copy = deep.try_clone();
    ASSERT_TRUE(copy);
    EXPECT_EQ(copy.value(), deep);
    EXPECT_EQ(deep.dump().error(), error::capacity_exceeded);
  }
}

TEST_F(JsonValueTest, AllocationFailuresLeakNothing) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    reloco::allocator<budget_allocator_tag> alloc;
    const std::string text = R"({"a":[1,"two",{"b\u0063":"d","e":[[],{}]}],"f":"g"})";
    for (long allowed = 0; allowed < 40; ++allowed) {
      budget = allowed;
      auto j = json::parse(reloco::string_view(text.data(), text.size()), alloc.ref());
      budget = -1;
      if (j) {
        for (long clone_budget = 0; clone_budget < 20; ++clone_budget) {
          budget = clone_budget;
          auto c = j.value().try_clone();
          budget = -1;
          if (c) {
            EXPECT_EQ(c.value(), j.value());
          } else {
            EXPECT_EQ(c.error(), error::allocation_failed);
          }
        }
        break;
      }
      EXPECT_EQ(j.error(), error::allocation_failed);
    }
    EXPECT_EQ(outstanding, 0);
  }
}

} // namespace
