// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <reloco/inline_string.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/json_serialize.hpp>
#include <reloco/msgpack.hpp>

#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

using reloco::data_event;
using reloco::data_kind;
using reloco::error;
using reloco::msgpack_reader;
using reloco::msgpack_writer;
using reloco::span;
using reloco::string_view;

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
std::string hex(span<const std::byte> bytes) {
  constexpr string_view digits("0123456789abcdef");
  std::string out;
  for (const std::byte b : bytes) {
    out += digits[std::to_integer<unsigned>(b) >> 4U];
    out += digits[std::to_integer<unsigned>(b) & 15U];
  }
  return out;
}
std::vector<std::byte> unhex(string_view hex_text) {
  const std::string s = str(hex_text);
  std::vector<std::byte> out;
  for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
    out.push_back(static_cast<std::byte>(std::stoi(s.substr(i, 2), nullptr, 16)));
  }
  return out;
}
template <typename F> std::string written(F f) {
  std::vector<std::byte> room(70000);
  reloco::buffer_sink sink({room.data(), room.size()});
  msgpack_writer w(sink);
  f(w);
  return w.finish() ? hex(sink.written()) : "error";
}
/** The one value that @p s holds. */
data_event one(const std::vector<std::byte> &b) {
  msgpack_reader r({b.data(), b.size()});
  const auto e = r.next();
  EXPECT_TRUE(e);
  const auto end = r.next();
  EXPECT_TRUE(end && end->kind == data_kind::end);
  EXPECT_EQ(r.consumed(), b.size());
  return e ? *e : data_event();
}
error why(string_view s) {
  const auto b = unhex(s);
  msgpack_reader r({b.data(), b.size()});
  for (;;) {
    const auto e = r.next();
    if (!e) {
      EXPECT_FALSE(r.next());
      return e.error();
    }
    if (e->kind == data_kind::end) {
      return error{};
    }
  }
}

// The examples and the limits of the specification.
TEST(Msgpack, Integers) {
  const std::vector<std::pair<std::int64_t, string_view>> all = {{0, "00"},
                                                                 {127, "7f"},
                                                                 {128, "cc80"},
                                                                 {255, "ccff"},
                                                                 {256, "cd0100"},
                                                                 {65535, "cdffff"},
                                                                 {65536, "ce00010000"},
                                                                 {4294967295, "ceffffffff"},
                                                                 {4294967296, "cf0000000100000000"},
                                                                 {-1, "ff"},
                                                                 {-32, "e0"},
                                                                 {-33, "d0df"},
                                                                 {-128, "d080"},
                                                                 {-129, "d1ff7f"},
                                                                 {-32768, "d18000"},
                                                                 {-32769, "d2ffff7fff"},
                                                                 {INT32_MIN, "d280000000"},
                                                                 {std::int64_t{INT32_MIN} - 1, "d3ffffffff7fffffff"},
                                                                 {INT64_MIN, "d38000000000000000"}};
  for (const auto &[v, text] : all) {
    EXPECT_EQ(written([n = v](msgpack_writer &w) { w.value(n); }), str(text));
    const auto bytes = unhex(text);
    const data_event e = one(bytes);
    EXPECT_EQ(e.kind, v < 0 ? data_kind::integer : data_kind::unsigned_integer);
    EXPECT_EQ(e.as_int64(), v);
  }
  EXPECT_EQ(written([](msgpack_writer &w) { w.value(UINT64_MAX); }), "cfffffffffffffffff");
  EXPECT_EQ(one(unhex("d3000000000000000a")).kind, data_kind::unsigned_integer); // longer than it has to be
  EXPECT_EQ(one(unhex("d3000000000000000a")).as_uint64(), 10U);
}

TEST(Msgpack, OtherScalars) {
  EXPECT_EQ(written([](msgpack_writer &w) { w.value(nullptr); }), "c0");
  EXPECT_EQ(written([](msgpack_writer &w) { w << true; }), "c3");
  EXPECT_EQ(written([](msgpack_writer &w) { w.value("abc"); }), "a3616263");
  EXPECT_EQ(written([](msgpack_writer &w) { w.string("\xFF"); }), "error");
  const auto size_of = [](std::size_t n, bool text) {
    const std::string s(n, 'a');
    return written([&s, text](msgpack_writer &w) {
             const string_view v(s.data(), s.size());
             text ? w.string(v) : w.bytes(v.as_bytes());
           })
        .substr(0, 10);
  };
  EXPECT_EQ(size_of(31, true).substr(0, 4), "bf61");
  EXPECT_EQ(size_of(32, true).substr(0, 6), "d92061");
  EXPECT_EQ(size_of(256, true).substr(0, 8), "da010061");
  EXPECT_EQ(size_of(65536, true), "db00010000");
  EXPECT_EQ(size_of(3, false).substr(0, 6), "c40361");
  EXPECT_EQ(size_of(256, false).substr(0, 8), "c5010061");
  EXPECT_EQ(size_of(65536, false), "c600010000");
}

TEST(Msgpack, Floats) {
  const std::vector<std::pair<std::uint64_t, string_view>> all = {
      {0x3FF8000000000000, "ca3fc00000"},         // 1.5
      {0x8000000000000000, "ca80000000"},         // -0
      {0x3FB999999999999A, "cb3fb999999999999a"}, // 0.1
      {0x47EFFFFFE0000000, "ca7f7fffff"},         // the largest float
      {0x36A0000000000000, "ca00000001"},         // the smallest one
      {0x3E70000000000000, "ca33800000"},         // the smallest half
      {0xFFF0000000000000, "caff800000"},         // -infinity
      {0x7FF8000000000000, "ca7fc00000"},         // not a number
      {0x40EFFC0000000000, "ca477fe000"}};        // 65504
  for (const auto &[bits, text] : all) {
    EXPECT_EQ(written([b = bits](msgpack_writer &w) { w.float_bits(b); }), str(text));
    const auto bytes = unhex(text);
    EXPECT_EQ(one(bytes).value, bits);
  }
}

TEST(Msgpack, Containers) {
  EXPECT_EQ(written([](msgpack_writer &w) {
              w.begin_object(2).key("compact").value(true).key("schema").value(0).end_object();
            }),
            "82a7636f6d70616374c3a6736368656d6100");                         // of msgpack.org
  EXPECT_EQ(written([](msgpack_writer &w) { w.begin_array(16); }), "error"); // open
  EXPECT_EQ(written([](msgpack_writer &w) { w.begin_array(0).end_object(); }), "error");
  const auto many = written([](msgpack_writer &w) {
    w.begin_array(16);
    for (int i = 0; i < 16; ++i) {
      w.value(i);
    }
    w.end_array();
  });
  EXPECT_EQ(many.substr(0, 8), "dc001000");

  const auto bytes = unhex("83a161920102a1629081a16301c0c2");
  msgpack_reader r({bytes.data(), bytes.size()});
  std::string kinds;
  for (auto e = r.next(); e && e->kind != data_kind::end; e = r.next()) {
    kinds += std::to_string(static_cast<int>(e->kind)) + " ";
  }
  const auto k = [](data_kind v) { return std::to_string(static_cast<int>(v)) + " "; };
  EXPECT_EQ(kinds, k(data_kind::begin_object) + k(data_kind::text) + k(data_kind::begin_array) +
                       k(data_kind::unsigned_integer) + k(data_kind::unsigned_integer) + k(data_kind::end_array) +
                       k(data_kind::text) + k(data_kind::begin_array) + k(data_kind::end_array) +
                       k(data_kind::begin_object) + k(data_kind::text) + k(data_kind::unsigned_integer) +
                       k(data_kind::end_object) + k(data_kind::null) + k(data_kind::end_object));
  EXPECT_EQ(r.consumed(), bytes.size() - 1); // the last byte is another item
  msgpack_reader s({bytes.data(), bytes.size()});
  ASSERT_TRUE(s.next());
  EXPECT_TRUE(s.skip());
  EXPECT_EQ(s.next().value().kind, data_kind::end);
}

TEST(Msgpack, Malformed) {
  for (const string_view s : {"", "c1", "cc", "cd01", "a2", "a2ff61", "91", "8101", "dd7fffffff00", "dfffffffff00",
                              "c402aa", "d4", "d401", "c70201aa", "d9"}) {
    EXPECT_EQ(why(s), error::bad_message) << str(s);
  }
  std::string deep;
  for (int i = 0; i < 65; ++i) {
    deep += "91";
  }
  deep += "00";
  EXPECT_EQ(why(string_view(deep)), error::capacity_exceeded);
  EXPECT_EQ(why(string_view(deep).substr(2)), error{});
}

TEST(Msgpack, Extensions) {
  const reloco::array<std::byte, 3> three{std::byte{1}, std::byte{2}, std::byte{3}};
  EXPECT_EQ(written([&](msgpack_writer &w) { w.extension(-5, three.as_span()); }), "c703fb010203");
  EXPECT_EQ(written([&](msgpack_writer &w) { w.extension(5, three.as_span().first(2)); }), "d5050102");
  const auto bytes = unhex("92c703fb01020307");
  msgpack_reader r({bytes.data(), bytes.size()});
  ASSERT_TRUE(r.next());
  const auto tag = r.next();
  ASSERT_TRUE(tag && tag->kind == data_kind::tag);
  EXPECT_EQ(tag->as_int64(), -5);
  const auto data = r.next();
  ASSERT_TRUE(data && data->kind == data_kind::bytes);
  EXPECT_EQ(hex(data->bytes()), "010203");
  EXPECT_EQ(r.next().value().value, 7U);
  EXPECT_EQ(r.next().value().kind, data_kind::end_array);

  const auto time = [](std::int64_t s, std::uint32_t ns) {
    const auto t = reloco::civil_time::from_unix(s, ns);
    EXPECT_TRUE(t);
    std::string text = written([&t](msgpack_writer &w) { w.timestamp(*t); });
    const auto b = unhex(text);
    msgpack_reader in({b.data(), b.size()});
    const auto e = in.next();
    EXPECT_TRUE(e && e->kind == data_kind::tag && e->as_int64() == -1);
    const auto d = in.next();
    const auto back = reloco::msgpack_timestamp(d->bytes());
    EXPECT_TRUE(back && *back == *t);
    return text;
  };
  EXPECT_EQ(time(1, 0), "d6ff00000001");
  EXPECT_EQ(time(1, 1), "d7ff0000000400000001");
  EXPECT_EQ(time(4294967296, 0), "d7ff0000000100000000");
  EXPECT_EQ(time(-1, 5), "c70cff00000005ffffffffffffffff");
  EXPECT_FALSE(reloco::msgpack_timestamp(three.as_span()));
  const auto wrong = unhex("ffffffff00000001");
  EXPECT_FALSE(reloco::msgpack_timestamp({wrong.data(), wrong.size()}));
}

struct part {
  reloco::inline_string<16> name;
  reloco::inline_vector<int, 4> sizes;
  reloco::optional<bool> spare;
  reloco::array<std::byte, 2> raw{};
};
RELOCO_JSON_FIELDS(part, name, sizes, spare, raw)

TEST(Msgpack, OwnTypesAndJson) {
  part p;
  ASSERT_TRUE(p.name.try_append("wheel"));
  ASSERT_TRUE(p.sizes.try_push_back(17));
  ASSERT_TRUE(p.sizes.try_push_back(-1));
  p.raw[1] = std::byte{9};
  reloco::array<std::byte, 64> room{};
  const auto n = reloco::write_msgpack(p, room.as_span());
  ASSERT_TRUE(n);
  EXPECT_EQ(hex(room.as_span().first(*n)), "84a46e616d65a5776865656ca573697a65739211ffa57370617265c0a3726177c4020009");
  part q;
  ASSERT_TRUE(reloco::read_msgpack(room.as_span().first(*n), q));
  EXPECT_EQ(q.name.view(), string_view("wheel"));
  EXPECT_EQ(q.sizes.size(), 2U);
  EXPECT_EQ(q.raw, p.raw);
  EXPECT_EQ(reloco::read_msgpack(room.as_span().first(reloco::checked_add<std::size_t>(*n, 1U).value()), q).error(),
            error::bad_message);
  reloco::data_path where;
  room[11] = std::byte{0xC0}; // the name is null
  EXPECT_FALSE(reloco::read_msgpack(room.as_span().first(*n), q, where));

  auto doc = reloco::json::parse(R"({"a":[1,-2,null,true,"x",{"b":[]}]})");
  ASSERT_TRUE(doc);
  const auto m = reloco::write_msgpack(*doc, room.as_span());
  ASSERT_TRUE(m);
  reloco::json back;
  ASSERT_TRUE(reloco::read_msgpack(room.as_span().first(*m), back));
  EXPECT_EQ(back, *doc);
}

} // namespace
