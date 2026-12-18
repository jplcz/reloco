// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/utf.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace {

// "aé€😀": 1-, 2-, 3- and 4-byte UTF-8; one BMP unit each but two units (a surrogate pair) for the emoji.
const reloco::string_view kUtf8("a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
const reloco::array<char16_t, 5> kUtf16{u'a', 0x00E9, 0x20AC, 0xD83D, 0xDE00};

reloco::span<const char16_t> utf16_ref() { return kUtf16.as_span(); }

template <typename T> std::size_t value_or_max(const reloco::result<T> &r) {
  EXPECT_TRUE(r.has_value());
  return r.has_value() ? *r : ~std::size_t{0};
}

} // namespace

TEST(UtfTest, EncodeAndDecodeSingleCodePoints) {
  RELOCO_UNSAFE("test code: pointers and iterators passed come from the same live container") {
    const auto emoji = reloco::encode_utf8(U'\U0001F600'); // view() borrows it, so it must be an lvalue
    EXPECT_EQ(std::string("\xF0\x9F\x98\x80"), std::string(emoji.view().data(), 4));
    EXPECT_EQ(1u, reloco::encode_utf8(U'a').length);
    EXPECT_EQ(0u, reloco::encode_utf8(char32_t{0xD800}).length);
    EXPECT_EQ(0u, reloco::encode_utf8(char32_t{0x110000}).length);
    const auto pair = reloco::encode_utf16(U'\U0001F600');
    ASSERT_EQ(2u, pair.length);
    EXPECT_EQ(char16_t{0xD83D}, pair.units[0]);
    EXPECT_EQ(char16_t{0xDE00}, pair.units[1]);

    const auto d = reloco::decode_utf16(utf16_ref(), 3);
    EXPECT_TRUE(d.valid);
    EXPECT_EQ(2u, d.length);
    EXPECT_EQ(U'\U0001F600', d.code_point);
    const auto e = reloco::decode_utf8(kUtf8, 1);
    EXPECT_EQ(U'\u00e9', e.code_point);
    EXPECT_EQ(2u, e.length);
  }
}

TEST(UtfTest, Utf8ToUtf16RoundTrip) {
  RELOCO_UNSAFE("test code: pointers and iterators passed come from the same live container") {
    const reloco::string_view in(kUtf8);
    EXPECT_EQ(5u, value_or_max(reloco::utf8_to_utf16_length(in)));
    reloco::array<char16_t, 5> wide{};
    EXPECT_EQ(5u, value_or_max(reloco::utf8_to_utf16(in, wide.as_span())));
    for (std::size_t i = 0; i < 5; ++i)
      EXPECT_EQ(kUtf16[i], wide[i]);

    EXPECT_EQ(10u, value_or_max(reloco::utf16_to_utf8_length(utf16_ref())));
    reloco::array<char, 10> narrow{};
    EXPECT_EQ(10u, value_or_max(reloco::utf16_to_utf8(utf16_ref(), narrow.as_span())));
    EXPECT_EQ(std::string(kUtf8.data(), kUtf8.size()), std::string(narrow.data(), 10));
  }
}

TEST(UtfTest, TooSmallBufferIsOutOfBounds) {
  reloco::array<char16_t, 4> wide{};
  const auto r = reloco::utf8_to_utf16(kUtf8, wide.as_span()); // emoji needs 2 more
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(reloco::error::out_of_bounds, r.error());
  reloco::array<char, 9> narrow{};
  const auto s = reloco::utf16_to_utf8(utf16_ref(), narrow.as_span());
  ASSERT_FALSE(s.has_value());
  EXPECT_EQ(reloco::error::out_of_bounds, s.error());
}

TEST(UtfTest, MalformedInputStrictFailsReplaceSubstitutes) {
  RELOCO_UNSAFE("test code: pointers and iterators passed come from the same live container") {
    const reloco::array<char16_t, 4> lone{u'x', 0xD800, u'y', 0xDC00};
    const reloco::span<const char16_t> units = lone.as_span();
    EXPECT_FALSE(reloco::is_valid_utf16(units));
    EXPECT_TRUE(reloco::is_valid_utf16(utf16_ref()));
    const auto strict = reloco::utf16_to_utf8_length(units);
    ASSERT_FALSE(strict.has_value());
    EXPECT_EQ(reloco::error::invalid_argument, strict.error());

    reloco::array<char, 16> out{};
    const std::size_t n = value_or_max(reloco::utf16_to_utf8(units, out.as_span(), reloco::utf_errors::replace));
    EXPECT_EQ(std::string("x\xEF\xBF\xBDy\xEF\xBF\xBD"), std::string(out.data(), n));

    const reloco::string_view bad("a\xFF"
                                  "b\xC3");
    EXPECT_FALSE(reloco::utf8_to_utf16_length(bad).has_value());
    EXPECT_EQ(4u, value_or_max(reloco::utf8_to_utf16_length(bad, reloco::utf_errors::replace)));
  }
}

TEST(UtfTest, Utf16CharsIteratesCodePoints) {
  std::vector<char32_t> cps;
  for (const char32_t cp : reloco::utf16_chars(utf16_ref()))
    cps.push_back(cp);
  EXPECT_EQ((std::vector<char32_t>{U'a', U'\u00e9', U'\u20ac', U'\U0001F600'}), cps);
}

TEST(UtfTest, AcceptsUint16AndSixteenBitWcharUnits) {
  RELOCO_UNSAFE("test code: pointers and iterators passed come from the same live container") {
    const reloco::array<std::uint16_t, 3> raw{0x0041, 0xD83D, 0xDE00};
    reloco::array<char, 8> out{};
    const std::size_t n = value_or_max(reloco::utf16_to_utf8(raw.as_span(), out.as_span()));
    EXPECT_EQ(std::string("A\xF0\x9F\x98\x80"), std::string(out.data(), n));

    reloco::array<std::uint16_t, 3> back{};
    EXPECT_EQ(3u, value_or_max(reloco::utf8_to_utf16(reloco::string_view("A\xF0\x9F\x98\x80"), back.as_span())));
    EXPECT_EQ(raw[1], back[1]);
    static_assert(reloco::is_utf16_unit_v<char16_t>);
    static_assert(reloco::is_utf16_unit_v<const std::uint16_t>);
    static_assert(reloco::is_utf16_unit_v<wchar_t> == (sizeof(wchar_t) == 2));
    static_assert(!reloco::is_utf16_unit_v<char>);
  }
}
