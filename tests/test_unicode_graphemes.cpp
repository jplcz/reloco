// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// unicode_graphemes.hpp, with the cases of Unicode's GraphemeBreakTest.txt, forwards and backwards.

#include "unicode_grapheme_cases.hpp"

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/unicode_graphemes.hpp>

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace {

using reloco::string_view;

string_view view(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
std::string str(string_view v) {
  std::string s;
  for (const char c : v) {
    s += c;
  }
  return s;
}
/** @brief The characters, each in brackets. */
std::string parts(string_view text) {
  std::string s;
  for (const string_view g : reloco::graphemes(text)) {
    s += "[" + str(g) + "]";
  }
  return s;
}
/** @brief The same, from the end. */
std::string parts_backwards(string_view text) {
  std::string s;
  for (std::size_t end = text.size(); end != 0;) {
    const std::size_t from = reloco::previous_grapheme(text, end);
    if (from >= end) {
      return "it does not move";
    }
    s = "[" + str(text.substr(from, end - from)) + "]" + s;
    end = from;
  }
  return s;
}

TEST(UnicodeGraphemes, AsUnicodeHasThem) {
  std::istringstream lines{std::string(grapheme_cases)};
  std::string line;
  std::size_t count = 0;
  while (std::getline(lines, line)) {
    std::string text;
    std::string expected;
    std::size_t at = 0;
    while (at + 1 < line.size()) {
      std::size_t used = 0;
      const auto cp = static_cast<char32_t>(std::stoul(line.substr(at + 1), &used, 16));
      const auto units = reloco::encode_utf8(cp);
      if (line.at(at) == '/') {
        expected += str(expected.empty() ? string_view("[") : string_view("]["));
      }
      text += str(units.view());
      expected += str(units.view());
      at += 1 + used;
    }
    expected += "]";
    EXPECT_EQ(parts(view(text)), expected) << line;
    EXPECT_EQ(parts_backwards(view(text)), expected) << line;
    ++count;
  }
  EXPECT_GT(count, 700U);
}

TEST(UnicodeGraphemes, Examples) {
  EXPECT_EQ(parts(""), "");
  EXPECT_EQ(parts("e\u0301a\r\n"), "[e\u0301][a][\r\n]");
  EXPECT_EQ(parts("\U0001F1F5\U0001F1F1\U0001F1E9\U0001F1EA\U0001F1EB"),
            "[\U0001F1F5\U0001F1F1][\U0001F1E9\U0001F1EA][\U0001F1EB]"); // two flags and a half
  EXPECT_EQ(parts("\U0001F469\u200D\U0001F469\u200D\U0001F467!"), "[\U0001F469\u200D\U0001F469\u200D\U0001F467][!]");
  EXPECT_EQ(parts("\u0915\u094D\u0937\u0940"), "[\u0915\u094D\u0937\u0940]"); // kshi
  EXPECT_EQ(parts("a\xFF\xE2\x82z"), "[a][\xFF][\xE2][\x82][z]");             // not valid
  EXPECT_EQ(reloco::grapheme_count("e\u0301\U0001F1F5\U0001F1F1!"), 3U);
  EXPECT_EQ(reloco::next_grapheme("ab", 2), 2U);
  EXPECT_EQ(reloco::previous_grapheme("ab", 0), 0U);
  EXPECT_EQ(reloco::previous_grapheme("ab", 9), 1U);
  static_assert(reloco::grapheme_count("abc") == 3);
}

TEST(UnicodeGraphemes, Columns) {
  EXPECT_EQ(reloco::text_columns("abc"), 3U);
  EXPECT_EQ(reloco::text_columns("e\u0301"), 1U);
  EXPECT_EQ(reloco::text_columns("\u4F60\u597D"), 4U);             // ni hao
  EXPECT_EQ(reloco::text_columns("\uD55C\u1112\u1161\u11AB"), 4U); // the same syllable in two ways
  EXPECT_EQ(reloco::text_columns("\U0001F1F5\U0001F1F1"), 2U);
  EXPECT_EQ(reloco::text_columns("\u2764"), 1U);       // a heart as text,
  EXPECT_EQ(reloco::text_columns("\u2764\uFE0F"), 2U); // and as an emoji
  EXPECT_EQ(reloco::text_columns("\U0001F469\u200D\U0001F469\u200D\U0001F467"), 2U);
  EXPECT_EQ(reloco::code_point_columns(0x7F), 0U);
  EXPECT_EQ(reloco::code_point_columns(0x10FFFF), 1U);
  EXPECT_EQ(reloco::code_point_columns(0x7FFFFFFF), 1U);
  EXPECT_EQ(str(reloco::first_columns("a\u4F60\u597D", 4)), "a\u4F60");
  EXPECT_EQ(str(reloco::first_columns("e\u0301e\u0301", 1)), "e\u0301");
  EXPECT_EQ(str(reloco::first_columns("ab", 0)), "");
  EXPECT_EQ(str(reloco::first_columns("ab", 9)), "ab");
}

TEST(UnicodeGraphemes, BackwardsAsForwards) {
  // Code points that have rules, and bytes that are not valid, in any order.
  const std::vector<std::string> some{"a",      "\r",         "\n",     "\u0301", "\u200D", "\U0001F1F5", "\u0600",
                                      "\u0903", "\u1100",     "\u1161", "\u11A8", "\uAC00", "\uAC01",     "\u0915",
                                      "\u094D", "\U0001F469", "\u093C", "\xE2",   "\x82",   "\xF0\x9F"};
  std::uint32_t state = 1;
  for (int round = 0; round < 20000; ++round) {
    std::string text;
    for (int i = 0; i < 8; ++i) {
      state = state * 1103515245U + 12345U;
      text += some.at((state >> 16U) % some.size());
    }
    ASSERT_EQ(parts_backwards(view(text)), parts(view(text)));
  }
}

} // namespace
