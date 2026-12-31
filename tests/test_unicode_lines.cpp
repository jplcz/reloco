// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// unicode_lines.hpp, with cases of Unicode's LineBreakTest.txt. All 19338 of them were right when this was written;
// here are the long ones, which come from real text, and some of the others.

#include "unicode_line_cases.hpp"

#include <gtest/gtest.h>

#include <reloco/unicode_graphemes.hpp>
#include <reloco/unicode_lines.hpp>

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
/** @brief The text with | where a line may end, and || where it must. */
std::string breaks(string_view text) {
  std::string s;
  std::size_t from = 0;
  reloco::line_breaker b(text);
  while (const auto at = b.next()) {
    s += str(text.substr(from, at->position - from)) + (at->mandatory ? "||" : "|");
    from = at->position;
  }
  return s;
}
/** @brief The lines, each in brackets. */
std::string wrapped(string_view text, std::size_t columns) {
  std::string s;
  for (const string_view line : reloco::wrapped_lines(text, columns)) {
    s += "[" + str(line) + "]";
  }
  return s;
}

TEST(UnicodeLines, AsUnicodeHasThem) {
  std::istringstream lines{str(line_cases)};
  std::string line;
  std::size_t count = 0;
  while (std::getline(lines, line)) {
    std::string text;
    std::vector<std::size_t> expected;
    std::size_t at = 0;
    while (at + 1 < line.size()) {
      if (line.at(at) == '/') {
        expected.push_back(text.size());
      }
      std::size_t used = 0;
      const auto units = reloco::encode_utf8(static_cast<char32_t>(std::stoul(line.substr(at + 1), &used, 16)));
      text += str(units.view());
      at += 1 + used;
    }
    expected.push_back(text.size());
    std::vector<std::size_t> got;
    reloco::line_breaker b(view(text));
    while (const auto next = b.next()) {
      got.push_back(next->position);
    }
    EXPECT_EQ(got, expected) << line;
    ++count;
  }
  EXPECT_GT(count, 1000U);
}

TEST(UnicodeLines, Examples) {
  EXPECT_EQ(breaks(""), "");
  EXPECT_EQ(breaks("one two-three\nfour\r\n"), "one |two-|three\n||four\r\n||");
  EXPECT_EQ(breaks("(1,234.50 EUR) 50% -3"), "(1,234.50 |EUR) |50% |-3|");
  EXPECT_EQ(breaks("\u4F60\u597D\u3002\u4F60"), "\u4F60|\u597D\u3002|\u4F60|");
  EXPECT_EQ(breaks("a\u00A0b"), "a\u00A0b|");
  EXPECT_EQ(breaks("a\xFFz"), "a\xFFz|");
}

TEST(UnicodeLines, Wraps) {
  EXPECT_EQ(wrapped("", 10), "");
  EXPECT_EQ(wrapped("the quick brown fox", 10), "[the quick][brown fox]");
  EXPECT_EQ(wrapped("the quick  brown fox", 9), "[the quick][brown fox]"); // spaces at the end do not count
  EXPECT_EQ(wrapped("a\n\nb\n", 10), "[a][][b]");
  EXPECT_EQ(wrapped("one incomprehensibilities two", 8), "[one][incompre][hensibil][ities][two]");
  EXPECT_EQ(wrapped("\u4F60\u597D\u4F60", 5), "[\u4F60\u597D][\u4F60]");
  EXPECT_EQ(wrapped("\u4F60\u597D", 1), "[\u4F60][\u597D]"); // too wide, but there has to be something
  EXPECT_EQ(wrapped("\u4F60\n\u597D ", 1), "[\u4F60][\u597D]");
  EXPECT_EQ(wrapped("ab", 0), "[a][b]");
  EXPECT_EQ(wrapped("   x", 2), "[][x]");
  EXPECT_EQ(wrapped("ab   \u0301", 3), "[ab][ \u0301]"); // a mark stays on its space
  std::size_t at = 0;
  const reloco::wrapped_lines lines("one two", 4);
  for (auto i = lines.begin(); i != lines.end(); ++i) {
    at = i.position();
  }
  EXPECT_EQ(at, 4U);
}

TEST(UnicodeLines, NothingIsLost) {
  const std::vector<std::string> some{"a",      " ",    "-",    ",",      "\n",     "\u0301",    "\u4F60",
                                      "\u200D", "(",    ")",    "\u201C", "\u201D", "7",         "\u00A0",
                                      ".",      "word", "\xFF", "\u05D0", "$",      "\U0001F1F5"};
  std::uint32_t state = 1;
  auto below = [&state](std::size_t n) noexcept {
    state = state * 1103515245U + 12345U;
    return static_cast<std::size_t>(state >> 16U) % n;
  };
  const auto solid = [](const std::string &s) {
    std::string out;
    for (const char c : s) {
      if (c != ' ' && c != '\n') {
        out += c;
      }
    }
    return out;
  };
  for (int round = 0; round < 5000; ++round) {
    std::string text;
    for (int i = 0; i < 20; ++i) {
      text += some.at(below(some.size()));
    }
    const std::size_t columns = below(12);
    std::string all;
    for (const string_view line : reloco::wrapped_lines(view(text), columns)) {
      EXPECT_TRUE(reloco::text_columns(line) <= columns || reloco::grapheme_count(line) == 1) << text << "|" << columns;
      all += str(line);
    }
    ASSERT_EQ(solid(all), solid(text));
  }
}

TEST(UnicodeLines, LongTextWithoutPlacesToBreak) {
  const std::string text(300000, 'x'); // takes for ever if each line looks at all of it
  std::size_t lines = 0;
  for (const string_view line : reloco::wrapped_lines(view(text), 10)) {
    lines += line.size() == 10 ? 1U : 0U;
  }
  EXPECT_EQ(lines, 30000U);
}

} // namespace
