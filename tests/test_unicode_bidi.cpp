// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// unicode_bidi.hpp, with cases of Unicode's BidiCharacterTest.txt. All 91707 of them were right when this was written,
// and all 770241 of BidiTest.txt, which has every sequence of up to four classes.

#include "unicode_bidi_cases.hpp"

#include <gtest/gtest.h>

#include <reloco/measured_allocator.hpp>
#include <reloco/unicode_bidi.hpp>

#include <algorithm>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace {

using reloco::bidi_direction;
using reloco::bidi_paragraph;
using reloco::error;
using reloco::string_view;

string_view view(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
std::string str(string_view v) {
  std::string s;
  for (const char c : v) {
    s += c;
  }
  return s;
}
/** @brief A line as it is shown. */
std::string shown(const std::string &text, bidi_direction direction = bidi_direction::automatic) {
  const auto p = bidi_paragraph::try_create(view(text), direction);
  reloco::string out;
  return p && p->try_visual_line(out, 0, p->size()) ? str(out.view()) : "error";
}

TEST(UnicodeBidi, AsUnicodeHasThem) {
  std::istringstream lines{str(bidi_cases)};
  std::string line;
  std::size_t count = 0;
  while (std::getline(lines, line)) {
    std::istringstream fields(line);
    std::string points;
    std::string direction;
    std::string base;
    std::string levels;
    std::string order;
    std::getline(fields, points, ';');
    std::getline(fields, direction, ';');
    std::getline(fields, base, ';');
    std::getline(fields, levels, ';');
    std::getline(fields, order, ';');

    std::string text;
    std::vector<std::size_t> starts;
    std::istringstream numbers(points);
    std::string word;
    while (numbers >> word) {
      starts.push_back(text.size());
      const auto units = reloco::encode_utf8(static_cast<char32_t>(std::stoul(word, nullptr, 16)));
      text += str(units.view());
    }
    const auto p = bidi_paragraph::try_create(view(text), static_cast<bidi_direction>(std::stoi(direction)));
    ASSERT_TRUE(p);
    ASSERT_EQ(p->size(), text.size());
    EXPECT_EQ(std::to_string(p->level()), base) << line;
    const auto runs = p->try_line(0, p->size());
    ASSERT_TRUE(runs);

    std::vector<std::string> expected;
    std::istringstream words(levels);
    while (words >> word) {
      expected.push_back(word);
    }
    ASSERT_EQ(expected.size(), starts.size());
    std::string got;
    for (const reloco::bidi_run &r : *runs) {
      std::vector<std::size_t> inside;
      for (std::size_t i = 0; i < starts.size(); ++i) {
        if (expected.at(i) != "x" && starts.at(i) >= r.position && starts.at(i) - r.position < r.size) {
          EXPECT_EQ(std::to_string(r.level), expected.at(i)) << line;
          inside.push_back(i);
        }
      }
      if (r.is_right_to_left()) {
        std::reverse(inside.begin(), inside.end());
      }
      for (const std::size_t i : inside) {
        got += (got.empty() ? "" : " ") + std::to_string(i);
      }
    }
    EXPECT_EQ(got, order) << line;
    ++count;
  }
  EXPECT_GT(count, 300U);
}

TEST(UnicodeBidi, Shown) {
  EXPECT_EQ(shown(""), "");
  EXPECT_EQ(shown("plain (text)"), "plain (text)");
  EXPECT_EQ(shown("say \u05D0\u05D1\u05D2 12"), "say 12 \u05D2\u05D1\u05D0");
  EXPECT_EQ(shown("\u05D0\u05D1 (ok) 12"), "12 (ok) \u05D1\u05D0");
  EXPECT_EQ(shown("\u05D0(\u05D1)"), "(\u05D1)\u05D0");         // the brackets are turned round
  EXPECT_EQ(shown("\u05D0\u05B8\u05D1"), "\u05D1\u05D0\u05B8"); // a mark stays on its letter
  EXPECT_EQ(shown("a \u05D0", bidi_direction::right_to_left), "\u05D0 a");
  EXPECT_EQ(shown("a\xFF\u05D0"), "a\xFF\u05D0");
  EXPECT_EQ(reloco::bidi_mirrored(U'<'), U'>');
  EXPECT_FALSE(reloco::bidi_mirrored(U'a'));
}

TEST(UnicodeBidi, ParagraphsAndLines) {
  const std::string text = "one\r\n\u05D0 b";
  const auto first = bidi_paragraph::try_create(view(text));
  ASSERT_TRUE(first);
  EXPECT_EQ(first->size(), 5U);
  EXPECT_TRUE(first->is_plain());
  const auto second = bidi_paragraph::try_create(view(text).substr(first->size()));
  ASSERT_TRUE(second);
  EXPECT_EQ(second->level(), 1U);
  EXPECT_FALSE(second->is_plain());
  EXPECT_EQ(str(second->text()), "\u05D0 b");
  EXPECT_EQ(second->levels().size(), 4U);
  // The space goes to the other side if the line ends after it.
  const auto runs = second->try_line(0, 3);
  ASSERT_TRUE(runs);
  EXPECT_EQ(runs->size(), 1U);
  EXPECT_EQ(second->try_line(2, 5).error(), error::out_of_range);
  EXPECT_EQ(second->try_line(2, 1).error(), error::out_of_range);
  const auto nothing = second->try_line(1, 1);
  EXPECT_TRUE(nothing && nothing->empty());
}

/** @brief So many of a piece, all of which has to be looked at in no time. */
void expect_quick(const std::string &piece, const std::string &rest) {
  std::string text;
  while (text.size() < 1000000) {
    text += piece;
  }
  text += rest;
  const auto p = bidi_paragraph::try_create(view(text));
  ASSERT_TRUE(p);
  EXPECT_EQ(p->size(), text.size());
  EXPECT_TRUE(p->try_line(0, p->size()));
}
TEST(UnicodeBidi, LongAndNested) {
  expect_quick("\u2068", "\u05D0");        // isolates that go as what is in them, each in the one before
  expect_quick("\u2068\u2069", "\u05D0");  // and one after the other
  expect_quick("(", ")");                  // brackets that are never closed
  expect_quick("()[a(\u05D0)]", "\u05D0"); // and those that are
  expect_quick("\u202B", "a");             // too deep
  expect_quick("$", "1");                  // signs before a number
  expect_quick("\u05D0 1 a ", "");         // many runs
}

TEST(UnicodeBidi, WithoutMemory) {
  bool worked = false;
  for (std::size_t limit = 0; limit < 6000; limit += 100) {
    const reloco::measured_allocator memory("text", reloco::default_allocator(), limit);
    {
      const auto p = bidi_paragraph::try_create("a (\u05D0) 1", bidi_direction::automatic, memory.ref());
      worked = p.has_value();
      EXPECT_TRUE(p || p.error() == error::allocation_failed);
    }
    EXPECT_EQ(memory.stats().live, 0U);
  }
  EXPECT_TRUE(worked);
}

} // namespace
