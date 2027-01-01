// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// lwm2m.hpp and lwm2m_content.hpp: the examples of the specification, and the life of a device with a server.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/coap.hpp>
#include <reloco/duration.hpp>
#include <reloco/error.hpp>
#include <reloco/inline_string.hpp>
#include <reloco/instant.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/lwm2m.hpp>
#include <reloco/lwm2m_content.hpp>
#include <reloco/network_sim.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace {

namespace coap = reloco::coap;
namespace lwm2m = reloco::lwm2m;
using coap::content_format;
using lwm2m::path;
using lwm2m::value;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::span;
using reloco::string_view;
using bytes = span<const std::byte>;

/** @brief What a result or an optional has, which must be there. */
template <typename R> auto got(R r) {
  EXPECT_TRUE(r.has_value());
  return std::move(*r);
}

template <typename... Bytes> constexpr reloco::array<std::byte, sizeof...(Bytes)> raw(Bytes... v) {
  return {{static_cast<std::byte>(v)...}};
}

bool same(bytes a, bytes b) { return std::equal(a.begin(), a.end(), b.begin(), b.end()); }

// ---- values and formats ----

TEST(Lwm2mPath, TextAndOrder) {
  EXPECT_EQ(path().text().view(), "/");
  EXPECT_EQ(path(3, 0, 9).text().view(), "/3/0/9");
  EXPECT_EQ(path(65534, 65534, 65534, 65534).text().view(), "/65534/65534/65534/65534");
  EXPECT_EQ(path(10300, 100).text().view(), "/10300/100");
  for (const string_view text : {"/3/0/9", "/65534/65534/65534/65534", "/0", "/10/20/30/40"}) {
    const auto p = path::parse(text);
    ASSERT_TRUE(p);
    EXPECT_EQ(p->text().view(), text);
  }
  EXPECT_EQ(got(path::parse("")).depth(), 0U);
  EXPECT_EQ(got(path::parse("/")).depth(), 0U);
  for (const string_view text : {"3", "/3/", "//", "/3//1", "/65535", "/1/2/3/4/5", "/a", "/-1", "/3 "}) {
    EXPECT_FALSE(path::parse(text));
  }
  EXPECT_TRUE(path(3) < path(3, 0));
  EXPECT_TRUE(path(3, 0, 9) < path(3, 1));
  EXPECT_TRUE(path(3, 0).contains(path(3, 0, 9)));
  EXPECT_FALSE(path(3, 0).contains(path(3)));
  EXPECT_FALSE(path(3, 0).contains(path(3, 1, 9)));
  EXPECT_TRUE(path().contains(path(3)));
}

TEST(Lwm2mValue, Numbers) {
  auto decimal = [](string_view text, unsigned places) {
    return value{lwm2m::kind::plain, 0, 0, text.as_bytes()}.as_decimal(places);
  };
  EXPECT_EQ(got(decimal("21.5", 2)), 2150);
  EXPECT_EQ(got(decimal("-21.5", 0)), -22);
  EXPECT_EQ(got(decimal("21.49", 0)), 21);
  EXPECT_EQ(got(decimal("1.5e3", 0)), 1500);
  EXPECT_EQ(got(decimal("15e-1", 1)), 15);
  EXPECT_EQ(got(decimal("0.0000000004", 9)), 0);
  EXPECT_EQ(got(decimal("0.0000000005", 9)), 1);
  EXPECT_EQ(got(decimal("9.9999999999", 9)), 10000000000);
  EXPECT_EQ(got(decimal("0.00000000000000000000000000001", 9)), 0);
  EXPECT_EQ(got(decimal("3.14159265358979323846264338327950288", 9)), 3141592654);
  EXPECT_EQ(got(decimal("0e1000000000000", 0)), 0);
  EXPECT_EQ(decimal("1e30", 0).error(), error::out_of_range);
  for (const string_view text : {"", "-", ".", "1.2.3", "1e", "e5", "0x10", "1 "}) {
    EXPECT_EQ(decimal(text, 3).error(), error::bad_message);
  }
  EXPECT_EQ(got(value::decimal(2150, 2).as_decimal(0)), 22);
  EXPECT_EQ(got(value::decimal(-2150, 2).as_decimal(1)), -215);
  EXPECT_EQ(value::decimal(2150, 2).as_integer().error(), error::bad_message);
  EXPECT_EQ(got(value::decimal(2100, 2).as_integer()), 21);
  EXPECT_EQ(got(value::integer(7).as_decimal(9)), 7000000000);
  EXPECT_EQ(value::integer((std::numeric_limits<std::int64_t>::max)()).as_decimal(1).error(), error::out_of_range);

  struct example {
    std::int64_t number;
    unsigned places;
    std::uint64_t bits;
  };
  const reloco::array<example, 10> known{{{0, 3, 0},
                                          {1, 0, 0x3FF0000000000000},
                                          {-1, 1, 0xBFB999999999999A}, // -0.1
                                          {2150, 2, 0x4035800000000000},
                                          {1, 9, 0x3E112E0BE826D695}, // 1e-9
                                          {3141592654, 9, 0x400921FB54524550},
                                          {9007199254740993, 0, 0x4340000000000000}, // half way: to the even one
                                          {9007199254740995, 0, 0x4340000000000002},
                                          {(std::numeric_limits<std::int64_t>::max)(), 0, 0x43E0000000000000},
                                          {(std::numeric_limits<std::int64_t>::min)(), 0, 0xC3E0000000000000}}};
  for (const auto &k : known) {
    EXPECT_EQ(value::to_bits(k.number, k.places), k.bits) << k.number << " " << k.places;
  }
  for (const std::int64_t n : {1, -1, 999999999, 123456789, -5, 1000000001}) { // there and back
    for (unsigned places = 0; places <= 9; ++places) {
      EXPECT_EQ(got(value::real_bits(value::to_bits(n, places)).as_decimal(places)), n) << n << " " << places;
    }
  }
  EXPECT_EQ(got(value::real_bits(0x3FE0000000000000).as_decimal(0)), 1); // 0.5
  EXPECT_EQ(got(value::real_bits(1).as_decimal(9)), 0);                  // the smallest there is
  EXPECT_EQ(got(value::real_bits(std::uint64_t{1} << 63U).as_integer()), 0);
  EXPECT_FALSE(value::real_bits(0x7FF0000000000000).as_decimal(0)); // infinity
}

struct record {
  path where;
  reloco::inline_string<32> what;
};
/** @brief What @p in holds, as text, so that it can be compared. */
struct collector {
  reloco::array<record, 24> all{};
  std::size_t size{0};
  coap::code code{coap::code::empty};
};
reloco::inline_string<32> shown(const value &v) {
  reloco::inline_string<32> s;
  if (v.is_missing()) {
    (void)s.try_append("missing");
  } else if (const auto n = v.type == lwm2m::kind::raw
                                ? reloco::result<std::int64_t>(reloco::unexpected(error::bad_message))
                                : v.as_integer()) {
    const lwm2m::detail::value_text t(value::integer(*n));
    (void)s.try_append(t.view());
  } else if (v.type == lwm2m::kind::boolean) {
    (void)s.try_append(v.number != 0 ? "true" : "false");
  } else if (const auto d = v.as_decimal(3); d && v.type != lwm2m::kind::raw) {
    const lwm2m::detail::value_text t(value::decimal(*d, 3));
    (void)s.try_append(t.view());
  } else {
    (void)s.try_append(v.characters());
  }
  return s;
}
collector collect(content_format format, const path &base, bytes in) {
  collector c;
  reloco::array<std::byte, 64> scratch{};
  c.code = lwm2m::read_content(format, base, in, scratch.as_span(), [&c](const path &p, const value &v) noexcept {
    if (c.size < c.all.size()) {
      c.all[c.size].where = p;
      c.all[c.size].what = shown(v);
      ++c.size;
    }
    return coap::code::changed;
  });
  return c;
}

// OMA-TS-LightweightM2M_Core-V1_1, 7.4.3.2: the device object, and a server with two access control objects.
constexpr auto spec_device =
    raw(0xC8, 0x00, 0x14, 0x4F, 0x70, 0x65, 0x6E, 0x20, 0x4D, 0x6F, 0x62, 0x69, 0x6C, 0x65, 0x20, 0x41, 0x6C, 0x6C,
        0x69, 0x61, 0x6E, 0x63, 0x65, 0xC8, 0x01, 0x16, 0x4C, 0x69, 0x67, 0x68, 0x74, 0x77, 0x65, 0x69, 0x67, 0x68,
        0x74, 0x20, 0x4D, 0x32, 0x4D, 0x20, 0x43, 0x6C, 0x69, 0x65, 0x6E, 0x74, 0xC8, 0x02, 0x09, 0x33, 0x34, 0x35,
        0x30, 0x30, 0x30, 0x31, 0x32, 0x33, 0xC3, 0x03, 0x31, 0x2E, 0x30, 0x86, 0x06, 0x41, 0x00, 0x01, 0x41, 0x01,
        0x05, 0x88, 0x07, 0x08, 0x42, 0x00, 0x0E, 0xD8, 0x42, 0x01, 0x13, 0x88, 0x87, 0x08, 0x41, 0x00, 0x7D, 0x42,
        0x01, 0x03, 0x84, 0xC1, 0x09, 0x64, 0xC1, 0x0A, 0x0F, 0x83, 0x0B, 0x41, 0x00, 0x00, 0xC4, 0x0D, 0x51, 0x82,
        0x42, 0x8F, 0xC6, 0x0E, 0x2B, 0x30, 0x32, 0x3A, 0x30, 0x30, 0xC1, 0x10, 0x55);

void add_device(lwm2m::content_writer &w) {
  const path d(3, 0);
  w.add(d / 0, value::text("Open Mobile Alliance"));
  w.add(d / 1, value::text("Lightweight M2M Client"));
  w.add(d / 2, value::text("345000123"));
  w.add(d / 3, value::text("1.0"));
  w.add(d / 6 / 0, value::integer(1));
  w.add(d / 6 / 1, value::integer(5));
  w.add(d / 7 / 0, value::integer(3800));
  w.add(d / 7 / 1, value::integer(5000));
  w.add(d / 8 / 0, value::integer(125));
  w.add(d / 8 / 1, value::integer(900));
  w.add(d / 9, value::integer(100));
  w.add(d / 10, value::integer(15));
  w.add(d / 11 / 0, value::integer(0));
  w.add(d / 13, value::time(1367491215));
  w.add(d / 14, value::text("+02:00"));
  w.add(d / 16, value::text("U"));
}

TEST(Lwm2mContent, TlvOfTheSpecification) {
  reloco::array<std::byte, 256> room{};
  lwm2m::content_writer w(room.as_span(), content_format::lwm2m_tlv, path(3, 0));
  add_device(w);
  const auto n = w.finish();
  ASSERT_TRUE(n);
  EXPECT_TRUE(same(bytes(room.as_span().first(*n)), bytes(spec_device.as_span())));

  // the same as an object with one instance: "08 00 79", and what it had
  lwm2m::content_writer whole(room.as_span(), content_format::lwm2m_tlv, path(3));
  add_device(whole);
  const auto m = whole.finish();
  ASSERT_TRUE(m);
  EXPECT_EQ(*m, 3 + spec_device.size());
  EXPECT_TRUE(same(bytes(room.as_span().first(3)), bytes(raw(0x08, 0x00, 0x79).as_span())));
  EXPECT_TRUE(same(bytes(room.as_span().subspan(3, spec_device.size())), bytes(spec_device.as_span())));

  const collector c = collect(content_format::lwm2m_tlv, path(3), room.as_span().first(*m));
  EXPECT_EQ(c.code, coap::code::changed);
  ASSERT_EQ(c.size, 16U);
  EXPECT_TRUE(c.all[4].where == path(3, 0, 6, 0));
  EXPECT_TRUE(c.all[15].where == path(3, 0, 16));
  EXPECT_EQ(string_view(c.all[1].what), "Lightweight M2M Client");

  // 7.4.3.2, example C: links, in two instances of object 65
  constexpr auto links = raw(0x88, 0x00, 0x0C, 0x44, 0x00, 0x00, 0x42, 0x00, 0x00, 0x44, 0x01, 0x00, 0x42, 0x00, 0x01,
                             0xC8, 0x01, 0x0D, 0x38, 0x36, 0x31, 0x33, 0x38, 0x30, 0x30, 0x37, 0x35, 0x35, 0x35, 0x30,
                             0x30, 0xC4, 0x02, 0x12, 0x34, 0x56, 0x78);
  lwm2m::content_writer l(room.as_span(), content_format::lwm2m_tlv, path(65, 0));
  l.add(path(65, 0, 0, 0), value::link(66, 0));
  l.add(path(65, 0, 0, 1), value::link(66, 1));
  l.add(path(65, 0, 1), value::text("8613800755500"));
  l.add(path(65, 0, 2), value::integer(0x12345678));
  const auto k = l.finish();
  ASSERT_TRUE(k);
  EXPECT_TRUE(same(bytes(room.as_span().first(*k)), bytes(links.as_span())));
}

TEST(Lwm2mContent, TlvOfOneResource) {
  reloco::array<std::byte, 64> room{};
  auto write = [&room](const path &base, const path &at, const value &v) -> bytes {
    lwm2m::content_writer w(room.as_span(), content_format::lwm2m_tlv, base);
    w.add(at, v);
    const std::size_t n = w.finish().value_or(0);
    return room.as_span().first(n);
  };
  EXPECT_TRUE(same(write(path(3, 0, 9), path(3, 0, 9), value::integer(-1)), bytes(raw(0xC1, 9, 0xFF).as_span())));
  EXPECT_TRUE(
      same(write(path(3, 0, 6), path(3, 0, 6, 1), value::integer(5)), bytes(raw(0x83, 6, 0x41, 1, 5).as_span())));
  EXPECT_TRUE(same(write(path(3, 0, 6, 1), path(3, 0, 6, 1), value::integer(5)), bytes(raw(0x41, 1, 5).as_span())));
  EXPECT_TRUE(same(write(path(3303, 0, 5700), path(3303, 0, 5700), value::decimal(2150, 2)),
                   bytes(raw(0xE8, 0x16, 0x44, 8, 0x40, 0x35, 0x80, 0, 0, 0, 0, 0).as_span())));
  EXPECT_TRUE(same(write(path(1, 0, 6), path(1, 0, 6), value::boolean(true)), bytes(raw(0xC1, 6, 1).as_span())));
}

TEST(Lwm2mContent, TlvThatIsWrong) {
  auto code = [](const path &base, bytes in) { return collect(content_format::lwm2m_tlv, base, in).code; };
  for (std::size_t n = 1; n < spec_device.size(); ++n) { // cut anywhere: never read beyond, and good only between two
    (void)code(path(3, 0), spec_device.as_span().first(n));
  }
  EXPECT_EQ(code(path(3, 0), raw(0xC8).as_span()), coap::code::bad_request);
  EXPECT_EQ(code(path(3, 0), raw(0xC2, 1, 2).as_span()), coap::code::bad_request);
  EXPECT_EQ(code(path(3, 0), raw(0x01, 1, 2).as_span()), coap::code::bad_request);          // an instance in one
  EXPECT_EQ(code(path(3, 0), raw(0x83, 6, 0xC1, 0, 1).as_span()), coap::code::bad_request); // a resource in one
  EXPECT_EQ(code(path(3, 0), raw(0xE0, 0xFF, 0xFF).as_span()), coap::code::bad_request);
  EXPECT_EQ(code(path(), raw(0xC0, 1).as_span()), coap::code::bad_request);
}

TEST(Lwm2mContent, SenmlJson) {
  reloco::array<std::byte, 512> room{};
  lwm2m::content_writer w(room.as_span(), content_format::senml_json, path(3, 0));
  w.add(path(3, 0, 0), value::text("Pumps \"Ltd\""));
  w.add(path(3, 0, 6, 1), value::integer(5));
  w.add(path(3, 0, 9), value::decimal(-2150, 2));
  w.add(path(3, 0, 10), value::boolean(true));
  w.add(path(3, 0, 11), value::link(66, 1));
  const auto blob = raw(0xFB, 0xFF, 0x00, 0x01);
  w.add(path(3, 0, 12), value::opaque(blob.as_span()));
  w.add(path(3, 0, 13), value::real_bits(0x4035800000000000));
  const auto n = w.finish();
  ASSERT_TRUE(n);
  const bytes all = room.as_span().first(*n);
  EXPECT_EQ(string_view(all.as_chars()),
            R"([{"bn":"/3/0/","n":"0","vs":"Pumps \"Ltd\""},{"n":"6/1","v":5},{"n":"9","v":-21.50},)"
            R"({"n":"10","vb":true},{"n":"11","vlo":"66:1"},{"n":"12","vd":"-_8AAQ"},{"n":"13","v":21.5}])");
  const collector c = collect(content_format::senml_json, path(3, 0), all);
  EXPECT_EQ(c.code, coap::code::changed);
  ASSERT_EQ(c.size, 7U);
  EXPECT_EQ(string_view(c.all[0].what), "Pumps \"Ltd\"");
  EXPECT_TRUE(c.all[1].where == path(3, 0, 6, 1));
  EXPECT_EQ(string_view(c.all[2].what), "-21.500");
  EXPECT_EQ(string_view(c.all[3].what), "true");
  EXPECT_EQ(string_view(c.all[4].what), "66:1");
  EXPECT_EQ(string_view(c.all[5].what), string_view(bytes(blob.as_span()).as_chars()));

  lwm2m::content_writer one(room.as_span(), content_format::senml_json, path(3, 0, 9));
  one.add(path(3, 0, 9), value::integer(95));
  const std::size_t size = got(one.finish());
  EXPECT_EQ(string_view(room.as_span().first(size).as_chars()), R"([{"bn":"/3/0/9","v":95}])");

  auto read = [](string_view text) { return collect(content_format::senml_json, path(3, 0), text.as_bytes()); };
  const collector names = read(R"([{"n":"/3/0/0"},{"bn":"/1/","n":"0/1"},{"n":"0/2","u":"Cel","t":5}])"); // a query
  EXPECT_EQ(names.code, coap::code::changed);
  ASSERT_EQ(names.size, 3U);
  EXPECT_TRUE(names.all[2].where == path(1, 0, 2));
  EXPECT_EQ(string_view(names.all[2].what), "missing");
  for (const string_view bad :
       {"", "[", "{}", "[1]", R"([{"n":"/3/0/0","v":"1"}])", R"([{"n":"x","v":1}])", R"([{"n":"/3/0/0","v":1})",
        R"([{"n":"/3/0/0","v":1}]])", R"([{"n":"/3/0/0","new_":1}])", R"([{"n":"/3/0/0","vd":"%"}])",
        R"([{"n":"/3/0/0/0/0/0/0/0/0/0/0/0/0/0/0/0/0","v":1}])", R"([{"n":"/3/0/0","vb":0}])"}) {
    EXPECT_EQ(read(bad).code, coap::code::bad_request);
  }
}

TEST(Lwm2mContent, SenmlJsonBytes) { // Wakaama sends the last two
  const auto blob = raw(0xFB, 0xFF, 0x00, 0x01);
  for (const string_view text :
       {string_view(R"([{"n":"/3/0/12","vd":"-_8AAQ"}])"), string_view(R"([{"n":"/3/0/12","vd":"-_8AAQ=="}])"),
        string_view(R"([{"n":"/3/0/12","vd":"+/8AAQ"}])"), string_view(R"([{"n":"/3/0/12","vd":"+/8AAQ=="}])")}) {
    const collector c = collect(content_format::senml_json, path(3, 0), text.as_bytes());
    EXPECT_EQ(c.code, coap::code::changed);
    ASSERT_EQ(c.size, 1U);
    EXPECT_EQ(string_view(c.all[0].what), string_view(bytes(blob.as_span()).as_chars()));
  }
  const string_view both = R"([{"n":"/3/0/12","vd":"-/8AAQ"}])";
  EXPECT_EQ(collect(content_format::senml_json, path(3, 0), both.as_bytes()).code, coap::code::bad_request);
}

TEST(Lwm2mContent, SenmlCbor) {
  // [{-2: "/3/0/", 0: "0", 3: "Pumps"}, {0: "9", 2: 95}, {0: "13", 2: 21.5}, {0: "10", 4: true}, ...]
  reloco::array<std::byte, 256> room{};
  lwm2m::content_writer w(room.as_span(), content_format::senml_cbor, path(3, 0));
  w.add(path(3, 0, 0), value::text("Pumps"));
  w.add(path(3, 0, 9), value::integer(95));
  w.add(path(3, 0, 10), value::boolean(true));
  w.add(path(3, 0, 11), value::link(66, 1));
  w.add(path(3, 0, 13), value::decimal(215, 1));
  const auto n = w.finish();
  ASSERT_TRUE(n);
  const bytes all = room.as_span().first(*n);
  EXPECT_TRUE(same(all, bytes(raw(0x85, 0xA3, 0x21, 0x65, '/', '3', '/', '0', '/', 0x00, 0x61, '0', 0x03, 0x65, 'P',
                                  'u', 'm', 'p', 's', 0xA2, 0x00, 0x61, '9', 0x02, 0x18, 95, 0xA2, 0x00, 0x62, '1', '0',
                                  0x04, 0xF5, 0xA2, 0x00, 0x62, '1', '1', 0x63, 'v', 'l', 'o', 0x64, '6', '6', ':', '1',
                                  0xA2, 0x00, 0x62, '1', '3', 0x02, 0xF9, 0x4D, 0x60)
                                  .as_span())));
  const collector c = collect(content_format::senml_cbor, path(3, 0), all);
  EXPECT_EQ(c.code, coap::code::changed);
  ASSERT_EQ(c.size, 5U);
  EXPECT_EQ(string_view(c.all[1].what), "95");
  EXPECT_EQ(string_view(c.all[3].what), "66:1");
  EXPECT_EQ(string_view(c.all[4].what), "21.500");
  for (std::size_t cut = 0; cut < all.size(); ++cut) {
    EXPECT_NE(collect(content_format::senml_cbor, path(3, 0), all.first(cut)).code, coap::code::changed);
  }
}

TEST(Lwm2mContent, OneValue) {
  reloco::array<std::byte, 64> room{};
  auto write = [&room](content_format f, const value &v) -> reloco::result<bytes> {
    lwm2m::content_writer w(room.as_span(), f, path(3, 0, 1));
    w.add(path(3, 0, 1), v);
    const auto n = w.finish();
    return n ? reloco::result<bytes>(bytes(room.as_span().first(*n))) : reloco::unexpected(n.error());
  };
  auto text = [&write](const value &v) { return string_view(got(write(content_format::text, v)).as_chars()); };
  EXPECT_EQ(text(value::integer(-7)), "-7");
  EXPECT_EQ(text(value::integer((std::numeric_limits<std::int64_t>::min)())), "-9223372036854775808");
  EXPECT_EQ(text(value::decimal(-5, 2)), "-0.05");
  EXPECT_EQ(text(value::decimal(2150, 2)), "21.50");
  EXPECT_EQ(text(value::boolean(false)), "0");
  EXPECT_EQ(text(value::link(3, 65535)), "3:65535");
  EXPECT_EQ(text(value::real_bits(0x4035800000000000)), "21.5");
  const auto blob = raw(1, 2, 3);
  EXPECT_EQ(write(content_format::text, value::opaque(blob.as_span())).error(), error::unsupported_operation);
  EXPECT_EQ(write(content_format::octet_stream, value::integer(1)).error(), error::unsupported_operation);
  EXPECT_EQ(got(write(content_format::octet_stream, value::opaque(blob.as_span()))).size(), 3U);
  EXPECT_TRUE(same(got(write(content_format::cbor, value::time(1))), bytes(raw(0xC1, 1).as_span())));
  EXPECT_EQ(collect(content_format::cbor, path(3, 0, 1), raw(0xC1, 1).as_span()).size, 1U);
  EXPECT_EQ(collect(content_format::cbor, path(3, 0, 1), raw(0xC2, 1).as_span()).code, coap::code::bad_request);
  EXPECT_EQ(collect(content_format::cbor, path(3, 0, 1), raw(1, 1).as_span()).code, coap::code::bad_request);
  EXPECT_EQ(collect(content_format::text, path(3, 0), raw('1').as_span()).code, coap::code::bad_request);
  EXPECT_EQ(collect(content_format::xml, path(3, 0, 1), raw('1').as_span()).code,
            coap::code::unsupported_content_format);
  const value link{lwm2m::kind::plain, 0, 0, string_view("3:0").as_bytes()};
  EXPECT_TRUE(got(link.as_link()) == path(3, 0));
}

// ---- the client ----

/** @brief A pump: one device object, a server object, a temperature, firmware, and up to three timers (object 9). */
struct pump {
  pump() noexcept { (void)name.try_append("pump"); }
  std::int64_t battery{95};
  std::int64_t temperature{2150};
  std::int64_t lifetime{300};
  reloco::array<bool, 3> timers{};
  reloco::array<std::int64_t, 3> seconds{};
  reloco::inline_string<32> name{};
  int reboots{0};
  int tries{0};
  int sets{0};
  std::size_t firmware{0};
  bool complete{false};
  bool has_server{true};

  [[nodiscard]] bool next(path &p) const noexcept {
    reloco::array<path, 16> all{};
    std::size_t n = 0;
    all[n++] = path(0, 0, 0);
    if (has_server) {
      all[n++] = path(1, 0, 1);
    }
    for (const unsigned r : {0U, 4U}) {
      all[n++] = path(3, 0, r);
    }
    all[n++] = path(3, 0, 6, 0);
    all[n++] = path(3, 0, 6, 1);
    all[n++] = path(3, 0, 9);
    all[n++] = path(5, 0, 0);
    all[n++] = path(9);
    for (unsigned i = 0; i < 3; ++i) {
      if (timers[i]) {
        all[n++] = path(9, i, 1);
      }
    }
    all[n++] = path(3303, 0, 5700);
    return lwm2m::next_of(all.as_span().first(n), p);
  }
  [[nodiscard]] value get(const path &p) const noexcept RELOCO_LIFETIMEBOUND {
    return p == path(0, 0, 0)            ? value::text("coaps://secret")
           : p == path(1, 0, 1)          ? value::integer(lifetime)
           : p == path(3, 0, 0)          ? value::text(name)
           : p == path(3, 0, 6, 0)       ? value::integer(1)
           : p == path(3, 0, 6, 1)       ? value::integer(5)
           : p == path(3, 0, 9)          ? value::integer(battery)
           : p == path(3303, 0, 5700)    ? value::decimal(temperature, 2)
           : p.depth() == 3 && p[0] == 9 ? value::integer(seconds[p[1]])
                                         : value::missing();
  }
  coap::code set(const path &p, const value &v, bool commit) noexcept {
    ++(commit ? sets : tries);
    if (p == path(3, 0, 0)) {
      const auto text = v.as_text();
      if (!text || text->size() > 32) {
        return coap::code::bad_request;
      }
      if (commit) {
        name.clear();
        (void)name.try_append(*text);
      }
      return coap::code::changed;
    }
    const bool timer = p.depth() == 3 && p[0] == 9 && p[2] == 1 && p[1] < 3;
    if (p != path(1, 0, 1) && !timer) {
      return p == path(0, 0, 0) ? coap::code::changed : coap::code::method_not_allowed;
    }
    const auto n = v.as_integer();
    if (!n) {
      return coap::code::bad_request;
    }
    if (commit) {
      (timer ? seconds[p[1]] : lifetime) = *n;
    }
    return coap::code::changed;
  }
  coap::code set_part(const path &p, std::uint64_t offset, bytes part, bool last) noexcept {
    if (p != path(5, 0, 0)) {
      return coap::code::method_not_allowed;
    }
    firmware = static_cast<std::size_t>(offset) + part.size();
    complete = last;
    return coap::code::changed;
  }
  coap::code execute(const path &p, string_view arguments) noexcept {
    if (p != path(3, 0, 4)) {
      return coap::code::method_not_allowed;
    }
    reboots += arguments == "now" ? 10 : 1;
    return coap::code::changed;
  }
  coap::code create(const path &p) noexcept {
    if (p == path(1, 0)) {
      has_server = true;
      return coap::code::changed;
    }
    if (p[0] != 9 || p[1] >= 3) {
      return coap::code::method_not_allowed;
    }
    timers[p[1]] = true;
    return coap::code::changed;
  }
  coap::code remove(const path &p) noexcept {
    if (p.depth() == 0 || p[0] == 1) {
      has_server = false;
    }
    if (p.depth() == 2 && p[0] == 9) {
      timers[p[1]] = false;
    } else if (p.depth() != 0 && p[0] == 3) {
      return coap::code::method_not_allowed;
    }
    return coap::code::changed;
  }
};

/** @brief The server: it says what it wants and looks at what comes back. */
class RELOCO_OWNER Lwm2mClient : public ::testing::Test {
protected:
  static lwm2m::options with_defaults() {
    lwm2m::options o;
    o.endpoint = "urn:dev:pump-1";
    o.lifetime = 300;
    return o;
  }
  /** @brief What the client sends by itself. Its text form is easy to compare. */
  coap::message polled() {
    size = client.poll(out.as_span(), device, now);
    EXPECT_NE(size, 0U);
    return got(coap::message::parse(out.as_span().first(size)));
  }
  bool silent() { return client.poll(out.as_span(), device, now) == 0; }
  void pass(std::uint64_t seconds) { now = now + duration::from_secs(seconds); }

  /** @brief Answers what `polled` gave. */
  void reply(const coap::message &m, coap::code code, string_view location = {}) {
    coap::message_writer w(in.as_span());
    w.begin(coap::type::acknowledgement, code, m.id(), m.token());
    if (!location.empty()) {
      w.add(coap::option::location_path, string_view("rd"));
      w.add(coap::option::location_path, location);
    }
    EXPECT_EQ(client.handle(got(w.finish()), out.as_span(), device, now), 0U);
  }
  void acknowledge(coap::code code, string_view location = {}) {
    const coap::message m = polled();
    reply(m, code, location);
  }
  void enter() {
    acknowledge(coap::code::created, "5a3f");
    ASSERT_EQ(client.state(), lwm2m::state::registered);
  }
  /** @brief Observes, or with 1 no more. */
  coap::message watch(string_view what, std::uint32_t how) {
    ++id;
    writer.begin(coap::type::confirmable, coap::code::get, id, coap::token::of(0x1000U + id));
    writer.observe(how);
    writer.uri_path(what);
    return asked();
  }
  coap::message_writer &ask(coap::code code, string_view to) RELOCO_LIFETIMEBOUND {
    ++id;
    writer.begin(coap::type::confirmable, code, id, coap::token::of(0x1000U + id));
    writer.uri_path(to);
    return writer;
  }
  coap::message asked(string_view payload = {}) { return asked(payload.as_bytes()); }
  coap::message asked(bytes payload) {
    const auto whole = writer.finish(payload);
    EXPECT_TRUE(whole);
    asked_size = whole->size();
    return again();
  }
  /** @brief Writes a part of @p image to the firmware, 256 bytes of it. */
  coap::code put_block(bytes image, std::uint32_t number) {
    coap::block_option b;
    b.number = number;
    b.exponent = 4; // 256
    const std::size_t from = static_cast<std::size_t>(b.offset());
    b.more = number < 3;
    ask(coap::code::put, "5/0/0").content(content_format::octet_stream);
    writer.block1(b);
    return asked(image.subspan(from, b.more ? 256 : image.size() - from)).code();
  }
  /** @brief Sends the last request again. */
  coap::message again() {
    size = client.handle(in.as_span().first(asked_size), out.as_span(), device, now);
    EXPECT_NE(size, 0U);
    const auto m = coap::message::parse(out.as_span().first(size));
    EXPECT_EQ(m->id(), id);
    EXPECT_TRUE(m->token() == coap::token::of(0x1000U + id));
    writer = coap::message_writer(in.as_span());
    return *m;
  }
  static string_view text(const coap::message &m) { return string_view(m.payload().as_chars()); }

  pump device;
  instant now{instant() + duration::from_secs(1000)};
  reloco::array<std::byte, 1200> in{};
  reloco::array<std::byte, 1200> out{};
  reloco::array<std::byte, 2048> work{};
  coap::message_writer writer{in.as_span()};
  std::size_t asked_size{0};
  std::size_t size{0};
  std::uint16_t id{0};
  lwm2m::options options{with_defaults()};
  lwm2m::client<3, 3> client{options, 7, work.as_span()};
};

reloco::inline_string<128> queries(const coap::message &m) {
  reloco::inline_string<128> all;
  coap::option_reader r = m.options();
  for (auto o = r.next(); o && o->has_value(); o = r.next()) {
    if ((*o)->number == coap::option::uri_query) {
      (void)all.try_append(all.empty() ? "" : "&");
      (void)all.try_append((*o)->text());
    }
  }
  return all;
}

TEST_F(Lwm2mClient, RegistersUpdatesAndLeaves) {
  EXPECT_EQ(client.state(), lwm2m::state::registering);
  EXPECT_TRUE(got(client.wake_at()) <= now);
  const coap::message first = polled();
  EXPECT_EQ(first.type(), coap::type::confirmable);
  EXPECT_EQ(first.code(), coap::code::post);
  EXPECT_TRUE(first.path_is("rd"));
  EXPECT_EQ(string_view(queries(first)), "ep=urn:dev:pump-1&lt=300&lwm2m=1.1&b=U");
  EXPECT_TRUE(first.has_format(content_format::link_format));
  EXPECT_EQ(text(first), "</>;rt=\"oma.lwm2m\";ct=112,</1/0>,</3/0>,</5/0>,</9>,</3303/0>");
  EXPECT_TRUE(silent()); // until the answer is late
  reply(first, coap::code::created, "5a3f");
  EXPECT_EQ(client.state(), lwm2m::state::registered);
  EXPECT_EQ(got(client.last_answer()), coap::code::created);
  EXPECT_TRUE(silent());
  EXPECT_TRUE(got(client.wake_at()) == now + duration::from_secs(200));

  pass(200);
  const coap::message update = polled();
  EXPECT_EQ(update.code(), coap::code::post);
  EXPECT_TRUE(update.path_is("rd/5a3f"));
  EXPECT_TRUE(update.payload().empty());
  reply(update, coap::code::changed);
  EXPECT_TRUE(silent());

  device.timers[1] = true;
  client.objects_changed();
  const coap::message list = polled();
  EXPECT_TRUE(list.path_is("rd/5a3f"));
  EXPECT_NE(text(list).find("</9/1>"), string_view::npos);
  reply(list, coap::code::changed);

  pass(200);
  acknowledge(coap::code::not_found); // the server started anew
  EXPECT_EQ(client.state(), lwm2m::state::registering);
  EXPECT_TRUE(polled().path_is("rd"));
  client.restart();
  enter();

  client.stop();
  EXPECT_EQ(client.state(), lwm2m::state::stopping);
  const coap::message bye = polled();
  EXPECT_EQ(bye.code(), coap::code::remove);
  EXPECT_TRUE(bye.path_is("rd/5a3f"));
  reply(bye, coap::code::deleted);
  EXPECT_EQ(client.state(), lwm2m::state::stopped);
  EXPECT_FALSE(client.wake_at());
  EXPECT_TRUE(silent());
}

TEST_F(Lwm2mClient, AnotherLifetime) {
  enter();
  client.set_lifetime(300); // as before
  EXPECT_TRUE(silent());
  client.set_lifetime(150);
  EXPECT_TRUE(got(client.wake_at()) <= now);
  const coap::message update = polled();
  EXPECT_TRUE(update.path_is("rd/5a3f"));
  EXPECT_EQ(string_view(queries(update)), "lt=150");
  EXPECT_TRUE(update.payload().empty());

  device.timers[2] = true; // while the server has not answered yet
  client.objects_changed();
  EXPECT_TRUE(silent());
  reply(update, coap::code::changed);
  const coap::message list = polled();
  EXPECT_NE(text(list).find("</9/2>"), string_view::npos);
  EXPECT_TRUE(string_view(queries(list)).empty());
  reply(list, coap::code::changed);
  EXPECT_TRUE(silent());
  EXPECT_TRUE(got(client.wake_at()) == now + duration::from_secs(75));

  device.timers[2] = false;
  client.objects_changed();
  client.set_lifetime(200);
  const coap::message both = polled();
  EXPECT_EQ(string_view(queries(both)), "lt=200");
  EXPECT_EQ(text(both).find("</9/2>"), string_view::npos);
  EXPECT_FALSE(both.payload().empty());
  reply(both, coap::code::changed);
  EXPECT_TRUE(silent());
}

TEST_F(Lwm2mClient, NobodyAnswers) {
  const std::uint16_t first = polled().id();
  duration waited;
  for (int i = 0; i < 4; ++i) {
    const instant then = got(client.wake_at());
    waited = waited + (then - now);
    now = then;
    EXPECT_EQ(polled().id(), first); // the same message
  }
  EXPECT_GE(waited, duration::from_secs(30)); // 2 + 4 + 8 + 16
  EXPECT_LE(waited, duration::from_secs(45));
  now = got(client.wake_at());
  EXPECT_TRUE(silent());
  EXPECT_EQ(client.state(), lwm2m::state::waiting);
  EXPECT_FALSE(client.last_answer());
  EXPECT_TRUE(got(client.wake_at()) == now + duration::from_secs(60));
  pass(60);
  const coap::message next = polled();
  EXPECT_NE(next.id(), first);
  reply(next, coap::code::forbidden);
  EXPECT_EQ(client.state(), lwm2m::state::waiting);
  EXPECT_EQ(got(client.last_answer()), coap::code::forbidden);
  EXPECT_TRUE(got(client.wake_at()) == now + duration::from_secs(120));
  pass(120);
  enter();
}

/** @brief A server on a bad network: it registers the client, forgets it after its lifetime, and has it reboot now and
 * then. */
struct far_server {
  static constexpr reloco::network_sim::node here = 1;
  std::uint64_t location{0}; // of the last registration
  instant until{};           // when that is forgotten
  std::uint16_t id{0};
  bool waits{false}; // for the answer to `id`
  instant again{};
  int left{0};
  int asked{0};
  int done{0};
  reloco::array<std::byte, 300> room{};

  void send(reloco::network_sim &net, const reloco::result<bytes> &m, instant now) const {
    ASSERT_TRUE(m);
    EXPECT_TRUE(net.send(here, 0, *m, now));
  }
  void take(reloco::network_sim &net, const coap::message &m, instant now) {
    if (m.type() == coap::type::acknowledgement) {
      done += waits && m.id() == id && m.code() == coap::code::changed ? 1 : 0;
      waits = waits && m.id() != id;
      return;
    }
    coap::message_writer w(room.as_span());
    if (m.path_is("rd")) {
      ++location;
      until = now + duration::from_secs(300);
      w.begin(coap::type::acknowledgement, coap::code::created, m.id(), m.token());
      w.add(coap::option::location_path, string_view("rd"));
      w.add(coap::option::location_path, name().view());
    } else {
      reloco::inline_string<32> path;
      (void)path.try_append("rd/");
      (void)path.try_append(name().view());
      const bool is_known = location != 0 && now < until && m.path_is(path);
      until = is_known ? now + duration::from_secs(300) : until;
      w.begin(coap::type::acknowledgement, is_known ? coap::code::changed : coap::code::not_found, m.id(), m.token());
    }
    send(net, w.finish(), now);
  }
  void ask(reloco::network_sim &net, instant now) {
    if (!waits) {
      ++id;
      ++asked;
      waits = true;
      left = 5;
      again = now;
    }
    if (now < again) {
      return;
    }
    waits = left-- != 0;
    again = now + duration::from_secs(4);
    if (waits) {
      coap::message_writer w(room.as_span());
      w.begin(coap::type::confirmable, coap::code::post, id, coap::token::of(0x5000U + id));
      w.uri_path("3/0/4");
      send(net, w.finish(), now);
    }
  }
  [[nodiscard]] reloco::inline_string<16> name() const {
    reloco::inline_string<16> s;
    for (std::uint64_t n = location; n != 0; n /= 10) {
      (void)s.try_push_back(static_cast<char>('0' + n % 10));
    }
    return s;
  }
};

TEST_F(Lwm2mClient, ADayOnABadNetwork) {
  reloco::network_sim net(5);
  ASSERT_TRUE(net.open(2, reloco::default_allocator()));
  reloco::network_conditions c;
  c.lost = 200;
  c.doubled = 200;
  c.jitter = duration::from_secs(3);
  net.set_conditions(c);
  far_server server;
  int good = 0;
  for (std::uint64_t second = 0; second < 86'400; ++second) {
    pass(1);
    if (second % 7200 == 5400) { // for half an hour out of two, there is nothing at all
      net.cut(0, 1);
    } else if (second % 7200 == 0) {
      net.heal();
    }
    while (const auto d = net.receive(0, now, in.as_span())) {
      if (const std::size_t n = client.handle(in.as_span().first(d->size), out.as_span(), device, now)) {
        ASSERT_TRUE(net.send(0, 1, out.as_span().first(n), now));
      }
    }
    while (const auto d = net.receive(1, now, in.as_span())) {
      server.take(net, got(coap::message::parse(in.as_span().first(d->size))), now);
    }
    while (const std::size_t n = client.poll(out.as_span(), device, now)) {
      ASSERT_TRUE(net.send(0, 1, out.as_span().first(n), now));
    }
    if (server.waits || second % 60 == 0) {
      server.ask(net, now);
    }
    ASSERT_LE(device.reboots, server.asked);
    ASSERT_GE(device.reboots, server.done);
    const bool is_known = server.location != 0 && now < server.until;
    good += is_known && client.state() == lwm2m::state::registered ? 1 : 0;
    if (second % 7200 == 5399) { // after an hour and a half of weather that is only bad
      EXPECT_TRUE(is_known) << second;
      EXPECT_EQ(client.state(), lwm2m::state::registered) << second;
    }
  }
  EXPECT_GT(good, 86'400 * 6 / 10);
  EXPECT_GT(server.done, 800);
}

TEST_F(Lwm2mClient, AnAnswerThatComesLater) {
  const coap::message m = polled();
  const coap::token token = m.token();
  const auto ack = coap::empty_message(coap::type::acknowledgement, m.id());
  EXPECT_EQ(client.handle(ack.as_span(), out.as_span(), device, now), 0U);
  pass(20);
  EXPECT_TRUE(silent()); // not sent again
  coap::message_writer w(in.as_span());
  w.begin(coap::type::confirmable, coap::code::created, 99, token);
  w.add(coap::option::location_path, string_view("x"));
  const std::size_t n = client.handle(got(w.finish()), out.as_span(), device, now);
  EXPECT_EQ(got(coap::message::parse(out.as_span().first(n))).type(), coap::type::acknowledgement);
  EXPECT_EQ(client.state(), lwm2m::state::registered);
  w.begin(coap::type::confirmable, coap::code::content, 100, coap::token::of(5)); // nobody asked
  const std::size_t r = client.handle(got(w.finish()), out.as_span(), device, now);
  EXPECT_EQ(got(coap::message::parse(out.as_span().first(r))).type(), coap::type::reset);
}

TEST_F(Lwm2mClient, Reads) {
  enter();
  ask(coap::code::get, "3/0/9");
  coap::message m = asked();
  EXPECT_EQ(m.code(), coap::code::content);
  EXPECT_EQ(m.type(), coap::type::acknowledgement);
  EXPECT_EQ(text(m), "95");
  ask(coap::code::get, "3/0").accept(content_format::senml_json);
  EXPECT_EQ(text(asked()),
            R"([{"bn":"/3/0/","n":"0","vs":"pump"},{"n":"6/0","v":1},{"n":"6/1","v":5},{"n":"9","v":95}])");
  ask(coap::code::get, "3");
  m = asked();
  EXPECT_TRUE(m.has_format(content_format::lwm2m_tlv));
  EXPECT_EQ(collect(content_format::lwm2m_tlv, path(3), m.payload()).size, 4U);
  ask(coap::code::get, "3303/0/5700");
  EXPECT_EQ(text(asked()), "21.50");
  ask(coap::code::get, "9");
  EXPECT_EQ(asked().code(), coap::code::content); // there are none, and that is no mistake
  struct example {
    string_view what;
    coap::code code;
  };
  const reloco::array<example, 8> wrong{{{"3/0/99", coap::code::not_found},
                                         {"3/0/4", coap::code::method_not_allowed},
                                         {"0/0", coap::code::unauthorized},
                                         {"4", coap::code::not_found},
                                         {"x", coap::code::not_found},
                                         {"3/0/6/0/0", coap::code::not_found},
                                         {"65535", coap::code::not_found},
                                         {"3/0/6/7", coap::code::not_found}}};
  for (const auto &w : wrong) {
    ask(coap::code::get, w.what);
    EXPECT_EQ(asked().code(), w.code);
  }
  ask(coap::code::get, "3/0").accept(content_format::text);
  EXPECT_EQ(asked().code(), coap::code::not_acceptable);
}

TEST_F(Lwm2mClient, ReadsInBlocks) {
  enter();
  auto first = [this](std::uint32_t number) {
    ask(coap::code::get, "3/0").accept(content_format::senml_json);
    coap::block_option b;
    b.number = number;
    b.exponent = 1;
    writer.block2(b);
    return asked();
  };
  reloco::inline_string<256> all;
  for (std::uint32_t i = 0;; ++i) {
    const coap::message m = first(i);
    ASSERT_EQ(m.code(), coap::code::content);
    ASSERT_TRUE(m.find(coap::option::etag));
    const auto b = m.find_block(coap::option::block2);
    ASSERT_TRUE(b);
    EXPECT_EQ(b->number, i);
    (void)all.try_append(text(m));
    if (!b->more) {
      break;
    }
    EXPECT_EQ(m.payload().size(), 32U);
  }
  EXPECT_EQ(string_view(all),
            R"([{"bn":"/3/0/","n":"0","vs":"pump"},{"n":"6/0","v":1},{"n":"6/1","v":5},{"n":"9","v":95}])");
  EXPECT_EQ(first(50).code(), coap::code::bad_request);
}

TEST_F(Lwm2mClient, Discovers) {
  enter();
  ask(coap::code::put, "3/0").uri_query("pmin=10&pmax=60");
  EXPECT_EQ(asked().code(), coap::code::changed);
  ask(coap::code::put, "3303/0/5700").uri_query("gt=25.5&st=0.5");
  EXPECT_EQ(asked().code(), coap::code::changed);
  ask(coap::code::get, "3").accept(content_format::link_format);
  EXPECT_EQ(text(asked()), "</3>,</3/0>;pmin=10;pmax=60,</3/0/0>,</3/0/4>,</3/0/6>,</3/0/9>");
  ask(coap::code::get, "3303/0/5700").accept(content_format::link_format);
  EXPECT_EQ(text(asked()), "</3303/0/5700>;gt=25.500000;st=0.500000");
  ask(coap::code::put, "3/0").uri_query("pmin&pmax");
  EXPECT_EQ(asked().code(), coap::code::changed);
  ask(coap::code::get, "3/0").accept(content_format::link_format);
  EXPECT_EQ(text(asked()), "</3/0>,</3/0/0>,</3/0/4>,</3/0/6>,</3/0/9>");
  for (const string_view bad : {"pmin=x", "color=red", "st=-1", "pmin="}) {
    ask(coap::code::put, "3/0/9").uri_query(bad);
    EXPECT_EQ(asked().code(), coap::code::bad_request);
  }
  ask(coap::code::put, "3/0").uri_query("gt=5"); // of an instance
  EXPECT_EQ(asked().code(), coap::code::bad_request);
}

TEST_F(Lwm2mClient, WritesAllOrNothing) {
  enter();
  ask(coap::code::put, "3/0/0").content(content_format::text);
  EXPECT_EQ(asked("new").code(), coap::code::changed);
  EXPECT_EQ(string_view(device.name), "new");
  ask(coap::code::post, "3/0").content(content_format::senml_json);
  EXPECT_EQ(asked(R"([{"bn":"/3/0/","n":"0","vs":"x"},{"n":"9","v":1}])").code(), coap::code::method_not_allowed);
  EXPECT_EQ(string_view(device.name), "new"); // as the battery cannot be set
  ask(coap::code::post, "3/0").content(content_format::senml_json);
  EXPECT_EQ(asked(R"([{"bn":"/1/0/","n":"1","v":5}])").code(), coap::code::bad_request); // elsewhere
  ask(coap::code::put, "1/0/1").content(content_format::lwm2m_tlv);
  EXPECT_EQ(asked(bytes(raw(0xC2, 1, 0x0E, 0x10).as_span())).code(), coap::code::changed);
  EXPECT_EQ(device.lifetime, 3600);
  ask(coap::code::ipatch, "").content(content_format::senml_json);
  EXPECT_EQ(asked(R"([{"n":"/1/0/1","v":60},{"n":"/3/0/0","vs":"both"}])").code(), coap::code::changed);
  EXPECT_EQ(device.lifetime, 60);
  EXPECT_EQ(string_view(device.name), "both");
  ask(coap::code::ipatch, "").content(content_format::senml_json);
  EXPECT_EQ(asked(R"([{"n":"/0/0/0","vs":"mine"}])").code(), coap::code::unauthorized);
  ask(coap::code::fetch, "").content(content_format::senml_json);
  EXPECT_EQ(text(asked(R"([{"n":"/3/0/9"},{"n":"/1"},{"n":"/7/7"}])")),
            R"([{"bn":"/","n":"3/0/9","v":95},{"n":"1/0/1","v":60}])");
  ask(coap::code::fetch, "").content(content_format::senml_json);
  EXPECT_EQ(asked(R"([{"n":"/0"}])").code(), coap::code::unauthorized);
}

TEST_F(Lwm2mClient, DoesNothingTwice) {
  enter();
  ask(coap::code::post, "3/0/4");
  EXPECT_EQ(asked().code(), coap::code::changed);
  EXPECT_EQ(again().code(), coap::code::changed);
  EXPECT_EQ(device.reboots, 1);
  ask(coap::code::post, "3/0/4");
  EXPECT_EQ(asked("now").code(), coap::code::changed);
  EXPECT_EQ(device.reboots, 11);
  ask(coap::code::post, "3/0/9");
  EXPECT_EQ(asked().code(), coap::code::method_not_allowed);
}

TEST_F(Lwm2mClient, CreatesAndRemoves) {
  enter();
  ask(coap::code::post, "9").content(content_format::lwm2m_tlv);
  coap::message m = asked(bytes(raw(0xC1, 1, 30).as_span())); // the device takes the number
  EXPECT_EQ(m.code(), coap::code::created);
  coap::option_reader r = m.options();
  EXPECT_EQ(got(got(r.next())).text(), "9");
  EXPECT_EQ(got(got(r.next())).text(), "0");
  EXPECT_EQ(device.seconds[0], 30);
  ask(coap::code::post, "9").content(content_format::lwm2m_tlv);
  EXPECT_EQ(asked(bytes(raw(0x03, 2, 0xC1, 1, 40).as_span())).code(), coap::code::created); // the server does
  EXPECT_TRUE(device.timers[2]);
  EXPECT_EQ(device.seconds[2], 40);
  ask(coap::code::post, "9").content(content_format::lwm2m_tlv);
  EXPECT_EQ(asked(bytes(raw(0x03, 2, 0xC1, 1, 40).as_span())).code(), coap::code::bad_request); // it is there
  ask(coap::code::post, "9").content(content_format::lwm2m_tlv);
  EXPECT_EQ(asked(bytes(raw(0x03, 1, 0xC1, 5, 40).as_span())).code(), coap::code::method_not_allowed);
  EXPECT_FALSE(device.timers[1]);                              // taken away again
  EXPECT_NE(text(polled()).find("</9/2>"), string_view::npos); // the server is told
  ask(coap::code::remove, "9/2");
  EXPECT_EQ(asked().code(), coap::code::deleted);
  EXPECT_FALSE(device.timers[2]);
  ask(coap::code::remove, "9/2");
  EXPECT_EQ(asked().code(), coap::code::not_found);
  ask(coap::code::remove, "9");
  EXPECT_EQ(asked().code(), coap::code::method_not_allowed);
}

TEST_F(Lwm2mClient, FirmwareInBlocks) {
  enter();
  reloco::array<std::byte, 1000> image{};
  EXPECT_EQ(put_block(image.as_span(), 1), coap::code::request_entity_incomplete);
  EXPECT_EQ(put_block(image.as_span(), 0), coap::code::continue_);
  EXPECT_EQ(put_block(image.as_span(), 1), coap::code::continue_);
  EXPECT_EQ(again().code(), coap::code::continue_); // its answer was lost
  EXPECT_EQ(put_block(image.as_span(), 3), coap::code::request_entity_incomplete);
  EXPECT_EQ(put_block(image.as_span(), 2), coap::code::continue_);
  EXPECT_EQ(put_block(image.as_span(), 3), coap::code::changed);
  EXPECT_TRUE(device.complete);
  EXPECT_EQ(device.firmware, 1000U);
}

TEST_F(Lwm2mClient, Observes) {
  enter();
  EXPECT_EQ(got(watch("3/0/9", 0).find_number(coap::option::observe)), 0U);
  const std::uint16_t about = id;
  EXPECT_TRUE(silent());
  device.battery = 94;
  client.changed(path(3, 0, 9));
  coap::message m = polled();
  EXPECT_EQ(m.type(), coap::type::non_confirmable);
  EXPECT_EQ(m.code(), coap::code::content);
  EXPECT_EQ(got(m.find_number(coap::option::observe)), 1U);
  EXPECT_TRUE(m.token() == coap::token::of(0x1000U + about));
  EXPECT_EQ(text(m), "94");
  EXPECT_TRUE(silent());

  ask(coap::code::put, "3/0/9").uri_query("pmin=10&pmax=60");
  EXPECT_EQ(asked().code(), coap::code::changed);
  pass(3);
  device.battery = 93;
  client.changed(path(3));
  EXPECT_TRUE(silent());
  EXPECT_TRUE(got(client.wake_at()) == now + duration::from_secs(7));
  pass(7);
  EXPECT_EQ(text(polled()), "93");
  pass(59);
  EXPECT_TRUE(silent());
  pass(1);
  EXPECT_EQ(text(polled()), "93"); // nothing new for a minute

  EXPECT_FALSE(watch("3/0/9", 1).find(coap::option::observe));
  client.changed(path(3, 0, 9));
  pass(60);
  EXPECT_TRUE(silent());
}

TEST_F(Lwm2mClient, ObservesWhatMatters) {
  enter();
  EXPECT_TRUE(watch("3303/0/5700", 0).find(coap::option::observe));
  ask(coap::code::put, "3303/0/5700").uri_query("gt=25.5&st=2");
  EXPECT_EQ(asked().code(), coap::code::changed);
  auto becomes = [this](std::int64_t t) {
    device.temperature = t;
    client.changed(path(3303, 0, 5700));
    return client.poll(out.as_span(), device, now) != 0;
  };
  EXPECT_FALSE(becomes(2250));
  EXPECT_TRUE(becomes(2350)); // two more than what was sent last
  EXPECT_FALSE(becomes(2500));
  EXPECT_TRUE(becomes(2551)); // over the line
  EXPECT_FALSE(becomes(2600));
  EXPECT_TRUE(becomes(2549)); // and back
}

TEST_F(Lwm2mClient, AnObserverIsGone) {
  enter();
  EXPECT_TRUE(watch("3/0/9", 0).find(coap::option::observe));
  client.changed(path(3, 0, 9));
  const auto reset = coap::empty_message(coap::type::reset, polled().id());
  EXPECT_EQ(client.handle(reset.as_span(), out.as_span(), device, now), 0U);
  client.changed(path(3, 0, 9));
  EXPECT_TRUE(silent());

  // Once an hour the server has to acknowledge one, or it is over.
  EXPECT_TRUE(watch("3/0/9", 0).find(coap::option::observe));
  pass(200);
  acknowledge(coap::code::changed);
  pass(3600);
  acknowledge(coap::code::changed); // an update
  client.changed(path(3, 0, 9));
  coap::message m = polled();
  EXPECT_EQ(m.type(), coap::type::confirmable);
  const auto ack = coap::empty_message(coap::type::acknowledgement, m.id());
  EXPECT_EQ(client.handle(ack.as_span(), out.as_span(), device, now), 0U);
  client.changed(path(3, 0, 9));
  EXPECT_EQ(polled().type(), coap::type::non_confirmable);
}

TEST_F(Lwm2mClient, MoreObserversThanPlaces) {
  enter();
  for (const string_view what : {"3/0/9", "3/0/0", "1/0/1"}) {
    EXPECT_TRUE(watch(what, 0).find(coap::option::observe));
  }
  const coap::message m = watch("3303/0/5700", 0);
  EXPECT_EQ(m.code(), coap::code::content);
  EXPECT_FALSE(m.find(coap::option::observe)); // read, but not observed
}

TEST(Lwm2mBootstrap, WritesTheServer) {
  lwm2m::options o;
  o.endpoint = "pump";
  o.bootstrap = true;
  reloco::array<std::byte, 512> work{};
  reloco::array<std::byte, 512> in{};
  reloco::array<std::byte, 512> out{};
  lwm2m::client<> client(o, 1, work.as_span());
  pump device;
  const instant now = instant() + duration::from_secs(5);
  const auto n = client.poll(out.as_span(), device, now);
  const auto m = coap::message::parse(out.as_span().first(n));
  ASSERT_TRUE(m);
  EXPECT_TRUE(m->path_is("bs"));
  EXPECT_EQ(string_view(queries(*m)), "ep=pump&pct=112");
  coap::message_writer w(in.as_span());
  w.begin(coap::type::acknowledgement, coap::code::changed, m->id(), m->token());
  EXPECT_EQ(client.handle(got(w.finish()), out.as_span(), device, now), 0U);
  std::uint16_t id = 0;
  auto send = [&w, &out, &id, now](auto &to_client, pump &of, coap::code code, string_view to, bytes payload) {
    w.begin(coap::type::confirmable, code, ++id, coap::token::of(1));
    w.uri_path(to);
    if (!payload.empty()) {
      w.content(content_format::lwm2m_tlv);
    }
    const std::size_t size = to_client.handle(got(w.finish(payload)), out.as_span(), of, now);
    return got(coap::message::parse(out.as_span().first(size))).code();
  };
  EXPECT_EQ(send(client, device, coap::code::remove, "", {}), coap::code::deleted);
  EXPECT_FALSE(device.has_server);
  EXPECT_EQ(send(client, device, coap::code::put, "0/0", raw(0xC1, 0, 'x').as_span()), coap::code::changed);
  EXPECT_EQ(send(client, device, coap::code::put, "1/0", raw(0xC1, 1, 90).as_span()),
            coap::code::changed); // made for that
  EXPECT_TRUE(device.has_server);
  EXPECT_EQ(device.lifetime, 90);
  EXPECT_EQ(client.state(), lwm2m::state::bootstrapping);
  EXPECT_EQ(send(client, device, coap::code::post, "bs", {}), coap::code::changed);
  EXPECT_EQ(client.state(), lwm2m::state::bootstrapped);
  EXPECT_EQ(send(client, device, coap::code::put, "0/0", raw(0xC1, 0, 'y').as_span()), coap::code::unauthorized);
  EXPECT_FALSE(client.wake_at());
}

} // namespace
