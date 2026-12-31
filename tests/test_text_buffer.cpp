// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// text_buffer.hpp, against a std::string.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/random.hpp>
#include <reloco/text_buffer.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::string_view;
using reloco::text_buffer;

std::string all_of(const text_buffer &b) {
  std::string s;
  b.for_each_part(0, b.size(), [&s](string_view part) noexcept {
    for (const char c : part) {
      s.push_back(c);
    }
  });
  return s;
}
std::string letters(reloco::xoshiro256ss &random, std::size_t size) {
  std::string s;
  for (std::size_t i = 0; i < size; ++i) {
    const std::uint64_t r = random.next() % 8;
    s.push_back(r == 0 ? '\n' : static_cast<char>('a' + r));
  }
  return s;
}
void is_the_same(const text_buffer &b, const std::string &expected) {
  ASSERT_EQ(b.size(), expected.size());
  ASSERT_EQ(all_of(b), expected);
  std::size_t line = 0;
  std::size_t begin = 0;
  for (std::size_t i = 0; i <= expected.size(); ++i) {
    ASSERT_EQ(b.line_of(i), line);
    if (i == expected.size() || expected.at(i) == '\n') {
      const auto l = b.line(line);
      ASSERT_TRUE(l);
      ASSERT_EQ(l->begin, begin);
      ASSERT_EQ(l->end, i);
      begin = i + 1;
      ++line;
    }
  }
  ASSERT_EQ(b.lines(), line);
  ASSERT_EQ(b.line(line).error(), error::out_of_range);
}

TEST(TextBuffer, AsAString) {
  reloco::xoshiro256ss random(1);
  for (const std::size_t size : {0U, 1U, 300U, 4096U, 9000U}) {
    const std::string original = letters(random, size);
    std::string expected = original;
    auto made = text_buffer::try_create(original);
    ASSERT_TRUE(made);
    text_buffer &b = *made;
    is_the_same(b, expected);
    for (int i = 0; i < 3000; ++i) {
      const std::size_t begin = random.next() % (expected.size() + 1);
      const std::size_t length = random.next() % 4 == 0 ? random.next() % 40 : 0;
      const std::size_t end = std::min(begin + length, expected.size());
      const std::size_t more = i % 1000 == 999 ? 10000 : random.next() % 9;
      const std::string text = letters(random, more);
      ASSERT_TRUE(b.try_replace(begin, end, text));
      expected = expected.substr(0, begin) + text + expected.substr(end);
      ASSERT_EQ(b.size(), expected.size());
      const std::size_t at = random.next() % (expected.size() + 1);
      reloco::array<char, 30> part{};
      const std::size_t n = b.copy(at, part.as_span());
      ASSERT_EQ(n, std::min<std::size_t>(30, expected.size() - at));
      for (std::size_t k = 0; k < n; ++k) {
        ASSERT_EQ(part[k], expected.at(at + k));
      }
      ASSERT_EQ(b.part_at(at).empty(), at == expected.size());
      if (i % 300 == 0) {
        is_the_same(b, expected);
      }
    }
    is_the_same(b, expected);
    ASSERT_TRUE(b.try_erase(0, b.size()));
    is_the_same(b, "");
    ASSERT_TRUE(b.try_insert(0, "a\nb"));
    is_the_same(b, "a\nb");
  }
}

TEST(TextBuffer, Typing) {
  auto made = text_buffer::try_create("begin end");
  ASSERT_TRUE(made);
  std::string typed;
  for (std::size_t i = 0; i < 10000; ++i) {
    const string_view key = i % 50 == 0 ? "\n" : "x";
    ASSERT_TRUE(made->try_insert(6 + i, key));
    typed.push_back(key[0]);
  }
  is_the_same(*made, "begin " + typed + "end");
  std::size_t parts = 0;
  made->for_each_part(0, made->size(), [&parts](string_view) noexcept { ++parts; });
  EXPECT_LE(parts, 5U);
}

TEST(TextBuffer, WhatIsNotThere) {
  auto made = text_buffer::try_create("abc");
  ASSERT_TRUE(made);
  EXPECT_EQ(made->try_insert(4, "x").error(), error::out_of_range);
  EXPECT_EQ(made->try_erase(2, 1).error(), error::out_of_range);
  EXPECT_EQ(made->try_erase(2, 4).error(), error::out_of_range);
  EXPECT_TRUE(made->part_at(3).empty());
  is_the_same(*made, "abc");
}

} // namespace
