// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

static_assert(!std::is_constructible_v<reloco::string_view, std::string &&>,
              "reloco::string_view must reject temporary owning strings");

TEST(StringViewTest, InteroperatesWithStandardStringViews) {
  const std::string storage = "interop";
  const std::string_view standard = storage;
  const reloco::string_view custom = standard;
  const std::string_view roundtrip = custom;

  EXPECT_EQ(custom, "interop");
  EXPECT_EQ(roundtrip, standard);
  EXPECT_EQ(reloco::string_view(storage), custom);
  EXPECT_EQ(std::hash<reloco::string_view>{}(custom), std::hash<std::string_view>{}(standard));
}

TEST(StringViewTest, ProvidesCheckedOperations) {
  reloco::string_view view = "value";

  ASSERT_TRUE(view.try_front().has_value());
  EXPECT_EQ(view.try_front().value(), 'v');
  ASSERT_TRUE(view.try_substr(1, 3).has_value());
  EXPECT_EQ(view.try_substr(1, 3).value(), "alu");
  EXPECT_FALSE(view.try_at(view.size()).has_value());
}

TEST(StringViewTest, ProvidesExplicitlyUnsafeAccessors) {
  reloco::string_view view = "value";

  RELOCO_UNSAFE("the view is not empty (it views a non-empty literal), so front exists") {
    EXPECT_EQ(view.unsafe_front(), 'v');
    EXPECT_EQ(view.unsafe_back(), 'e');
    EXPECT_EQ(view.unsafe_substr(1, 3), "alu");
    EXPECT_EQ(view.unsafe_data(), view.data());
  }
}

TEST(StringViewSpanInteropTest, ConvertsBothWays) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    reloco::string_view sv("hello");
    reloco::span<const char> sp = sv; // implicit string_view -> span
    ASSERT_EQ(sp.size(), 5u);
    EXPECT_EQ(sp[1], 'e');
    reloco::string_view back = sp; // implicit span -> string_view
    EXPECT_EQ(back, sv);

    char buf[] = {'a', 'b'};
    reloco::string_view from_mut = reloco::span<char>(buf, 2);
    EXPECT_EQ(from_mut, reloco::string_view("ab"));

    const unsigned char raw[] = {'h', 'i'};
    auto text = reloco::string_view::from_bytes(reloco::span<const unsigned char>(raw, 2));
    EXPECT_EQ(text, reloco::string_view("hi"));
    EXPECT_EQ(sv.as_bytes().size(), 5u);
    const auto u8 = sv.as_uint8();
    EXPECT_EQ(u8[0], static_cast<unsigned char>('h'));
  }
}

TEST(StringViewRustTest, ReverseMatchesAndTerminators) {
  const reloco::string_view text("a-b-c-");
  std::vector<std::size_t> at;
  for (const auto m : text.rmatch_indices('-'))
    at.push_back(m.first);
  EXPECT_EQ(at, (std::vector<std::size_t>{5, 3, 1}));
  int count = 0;
  for (const reloco::string_view m : reloco::string_view("aaa").rmatches("aa")) {
    EXPECT_EQ(m, "aa");
    ++count;
  }
  EXPECT_EQ(count, 1);
  std::vector<std::string> pieces;
  for (const reloco::string_view p : text.rsplit_terminator('-'))
    pieces.emplace_back(p.data(), p.size());
  EXPECT_EQ(pieces, (std::vector<std::string>{"c", "b", "a"}));
  pieces.clear();
  for (const reloco::string_view p : reloco::string_view("A..B..").rsplit_terminator('.'))
    pieces.emplace_back(p.data(), p.size());
  EXPECT_EQ(pieces, (std::vector<std::string>{"", "B", "", "A"}));
  pieces.clear();
  for (const reloco::string_view p : reloco::string_view(" x  y ").split_ascii_whitespace())
    pieces.emplace_back(p.data(), p.size());
  EXPECT_EQ(pieces, (std::vector<std::string>{"x", "y"}));
  EXPECT_EQ(reloco::string_view("\v x \f").trim_ascii(), "\v x");
}

TEST(StringViewRustTest, CharBoundariesIndicesUtf16Escape) {
  const reloco::string_view text("a\xC3\xA9\xF0\x9F\x98\x80"); // "aé😀"
  EXPECT_EQ(text.floor_char_boundary(2), 1u);
  EXPECT_EQ(text.ceil_char_boundary(2), 3u);
  EXPECT_EQ(text.ceil_char_boundary(99), text.size());
  std::vector<std::size_t> starts;
  for (const auto ci : text.char_indices())
    starts.push_back(ci.first);
  EXPECT_EQ(starts, (std::vector<std::size_t>{0, 1, 3}));
  std::vector<char16_t> units;
  for (const char16_t u : text.encode_utf16())
    units.push_back(u);
  EXPECT_EQ(units, (std::vector<char16_t>{u'a', 0x00E9, 0xD83D, 0xDE00}));
  std::string escaped;
  for (const char c : reloco::string_view("\t'\xC3\xA9").escape_default())
    escaped += c;
  EXPECT_EQ(escaped, "\\t\\'\\u{e9}");
  escaped.clear();
  for (const char c : reloco::string_view("a").escape_unicode())
    escaped += c;
  EXPECT_EQ(escaped, "\\u{61}");
}
