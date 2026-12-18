// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The RELOCO_ENABLE_FLOAT path of json_stream.hpp and json.hpp. Built as its own executable with the macro
// defined for every translation unit, as the option requires.

#ifndef RELOCO_ENABLE_FLOAT
#error "build this test with RELOCO_ENABLE_FLOAT"
#endif

#include <gtest/gtest.h>
#include <reloco/fixed_point.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/json.hpp>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <string>

using reloco::error;
using reloco::json;

namespace {

std::string str(reloco::string_view s) {
  RELOCO_UNSAFE("test code: pointers and iterators passed come from the same live container") {
    return std::string(s.data(), s.size());
  }
}

std::string dump(const json &j) {
  auto s = j.dump();
  EXPECT_TRUE(s);
  return s ? str(s.value().view()) : std::string();
}

class JsonFloatTest : public ::testing::Test {};

TEST_F(JsonFloatTest, ParsesAndWritesShortestRoundTrip) {
  auto j = json::parse("[1.5, -0.0, 1e300, 0.1, 2.5e-308, 123456789012345678901234567890, 1E2]");
  ASSERT_TRUE(j);
  EXPECT_EQ(dump(j.value()), "[1.5,-0.0,1e+300,0.1,2.5e-308,1.2345678901234568e+29,100.0]");
  EXPECT_DOUBLE_EQ(j.value()[0].get<double>().value(), 1.5);
  EXPECT_EQ(j.value()[6].get<double>().value(), 100.0);
  EXPECT_EQ(json::parse("1e999").error(), error::out_of_range);
  // Integers convert too.
  const json seven(7);
  EXPECT_EQ(seven.get<double>().value(), 7.0);
}

TEST_F(JsonFloatTest, NonFiniteIsNull) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    json a = json::array();
    ASSERT_TRUE(a.try_push_back(json(std::nan(""))));
    ASSERT_TRUE(a.try_push_back(json(HUGE_VAL)));
    ASSERT_TRUE(a.try_push_back(json(2.0)));
    EXPECT_EQ(dump(a), "[null,null,2.0]");
  }
}

TEST_F(JsonFloatTest, LongNumbersUseHeapScratch) {
  const std::string digits = "0." + std::string(200, '1');
  auto j = json::parse(reloco::string_view(digits.data(), digits.size()));
  ASSERT_TRUE(j);
  EXPECT_DOUBLE_EQ(j.value().get<double>().value(), 1.0 / 9.0);
}

TEST_F(JsonFloatTest, RandomDoublesRoundTripThroughTextAndCbor) {
  std::mt19937_64 rng(5);
  for (int i = 0; i < 20000; ++i) {
    std::uint64_t bits = rng();
    if ((bits & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL) {
      continue; // NaN and infinities have no JSON form
    }
    const json v = json::from_float_bits(bits);
    const std::string text = dump(v);
    auto back = json::parse(reloco::string_view(text.data(), text.size()));
    ASSERT_TRUE(back) << text;
    ASSERT_EQ(back.value().float_bits().value(), bits) << text;
    auto cbor = v.to_cbor();
    ASSERT_TRUE(cbor);
    auto again = json::from_cbor(reloco::span<const std::byte>(cbor.value().data(), cbor.value().size()));
    ASSERT_TRUE(again);
    ASSERT_EQ(again.value().float_bits().value(), bits);
  }
}

// The integer-arithmetic formatter used without RELOCO_ENABLE_FLOAT reads back exactly through strtod too.
TEST_F(JsonFloatTest, IntegerFormatterReadsBackThroughTheCLibrary) {
  RELOCO_UNSAFE("test code: casts recover the type the test stored; pointers and iterators passed come from the same "
                "live container") {
    std::mt19937_64 rng(7);
    reloco::array<char, reloco::detail::json_int_float_chars> buf{};
    int formatted = 0;
    for (int i = 0; i < 50000; ++i) {
      std::uint64_t bits = rng();
      const std::uint64_t biased = 1023 - 72 + (rng() % 138); // 2^-72 .. 2^65, past both ends
      bits = (bits & 0x800FFFFFFFFFFFFFULL) | (biased << 52U);
      auto n = reloco::detail::json_format_double_int(bits, buf.as_span());
      const double x = std::fabs(__builtin_bit_cast(double, bits));
      if (x < std::ldexp(1.0, -70) || x > std::ldexp(1.0, 64)) {
        ASSERT_FALSE(n);
        continue;
      }
      ASSERT_TRUE(n);
      ++formatted;
      auto back = json::parse(reloco::string_view(buf.data(), n.value()));
      ASSERT_TRUE(back);
      ASSERT_EQ(back.value().float_bits().value(), bits) << std::string(buf.data(), n.value());
    }
    EXPECT_GT(formatted, 40000);
  }
}

struct sample {
  double ratio = 0;
  float gain = 0;
  reloco::optional<double> limit;
};
RELOCO_JSON_FIELDS(sample, ratio, gain, limit)

TEST_F(JsonFloatTest, ClassSerializationOfFloats) {
  RELOCO_UNSAFE("test code: casts recover the type the test stored") {
    const sample v{0.1, 1.5F, {}};
    reloco::string text;
    ASSERT_TRUE(reloco::write_json(v, text));
    EXPECT_EQ(str(text.view()), R"({"ratio":0.1,"gain":1.5,"limit":null})");

    for (int path = 0; path < 3; ++path) {
      sample back;
      if (path == 0) {
        ASSERT_TRUE(reloco::read_json(R"({"ratio":0.1,"gain":1.5,"limit":3})", back));
        ASSERT_TRUE(back.limit.has_value());
        EXPECT_EQ(__builtin_bit_cast(std::uint64_t, *back.limit), __builtin_bit_cast(std::uint64_t, 3.0));
      } else if (path == 1) {
        reloco::array<std::byte, 64> buf{};
        auto n = reloco::write_cbor(v, buf.as_span());
        ASSERT_TRUE(n);
        ASSERT_TRUE(reloco::read_cbor(buf.as_span().first(n.value()), back));
      } else {
        auto j = json::try_from(v);
        ASSERT_TRUE(j);
        ASSERT_TRUE(j.value().get_to(back));
      }
      EXPECT_EQ(__builtin_bit_cast(std::uint64_t, back.ratio), __builtin_bit_cast(std::uint64_t, 0.1)) << path;
      EXPECT_EQ(__builtin_bit_cast(std::uint32_t, back.gain), __builtin_bit_cast(std::uint32_t, 1.5F)) << path;
    }
    sample bad;
    EXPECT_EQ(reloco::read_json(R"({"ratio":1e999,"gain":1})", bad).error(), error::out_of_range);
  }
}

TEST_F(JsonFloatTest, FixedPointFromParsedFloats) {
  // With floats on, the json value holds 0.1 as a double; fixed_point converts it exactly, without the FPU.
  using q16 = reloco::fixed_point<std::int32_t, 16>;
  const json j = json::parse("[0.1, 2.5, -1e-9]").value();
  reloco::inline_vector<q16, 3> v;
  ASSERT_TRUE(j.get_to(v));
  EXPECT_EQ(v[0].raw(), 6554);
  EXPECT_EQ(v[1].raw(), 163840);
  EXPECT_EQ(v[2].raw(), 0);
}

TEST_F(JsonFloatTest, StreamWritersTakeDoubles) {
  reloco::string out;
  reloco::string_sink sink(out);
  reloco::json_writer w(sink);
  w.begin_array() << 0.5 << -3.0;
  w.end_array();
  ASSERT_TRUE(w.finish());
  EXPECT_EQ(str(out.view()), "[0.5,-3.0]");
}

} // namespace
