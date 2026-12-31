// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// text_diff.hpp, against the slow table of the longest common part, and against patches of `diff -u`.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/random.hpp>
#include <reloco/text_diff.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace {

using reloco::diff_change;
using reloco::error;
using reloco::span;
using reloco::string_view;

struct text_out {
  std::string all{};
  void operator()(string_view s) noexcept {
    for (const char c : s) {
      all.push_back(c);
    }
  }
};
/** @brief The lines of @p text, in @p room. */
span<const string_view> split(const std::string &text, std::vector<string_view> &room RELOCO_LIFETIMEBOUND) {
  room.resize(text.size() + 1);
  const auto l = reloco::split_lines(text, room);
  EXPECT_TRUE(l);
  return l ? *l : span<const string_view>();
}

std::string letters(reloco::xoshiro256ss &random, std::size_t size, unsigned kinds, bool in_lines) {
  std::string s;
  for (std::size_t i = 0; i < size; ++i) {
    s.push_back(static_cast<char>('a' + random.next() % kinds));
    if (in_lines && (i + 1 < size || random.next() % 2 != 0)) {
      s.push_back('\n');
    }
  }
  return s;
}
span<const char> chars(const std::string &s RELOCO_LIFETIMEBOUND) { return span<const char>(s); }
std::size_t common(const std::string &a, const std::string &b) {
  std::vector<std::vector<std::size_t>> t(a.size() + 1, std::vector<std::size_t>(b.size() + 1));
  for (std::size_t i = 1; i <= a.size(); ++i) {
    for (std::size_t k = 1; k <= b.size(); ++k) {
      t.at(i).at(k) =
          a.at(i - 1) == b.at(k - 1) ? t.at(i - 1).at(k - 1) + 1 : std::max(t.at(i - 1).at(k), t.at(i).at(k - 1));
    }
  }
  return t.at(a.size()).at(b.size());
}

TEST(TextDiff, FewestChanges) {
  reloco::xoshiro256ss random(1);
  std::vector<std::uint32_t> memory(2000);
  std::vector<diff_change> room(100);
  for (int i = 0; i < 30000; ++i) {
    const std::size_t size_a = random.next() % 24;
    const std::size_t size_b = random.next() % 24;
    const unsigned kinds = 1 + static_cast<unsigned>(random.next() % 5);
    const std::string a = letters(random, size_a, kinds, false);
    const std::string b = letters(random, size_b, kinds, false);
    const auto changes = reloco::diff(chars(a), chars(b), memory, room);
    ASSERT_TRUE(changes);
    std::string made;
    std::size_t at = 0;
    std::size_t touched = 0;
    bool first = true;
    for (const diff_change &c : *changes) {
      ASSERT_TRUE(c.old_begin <= c.old_end && c.new_begin <= c.new_end);
      ASSERT_TRUE(first ? c.old_begin >= at : c.old_begin > at);
      made += a.substr(at, c.old_begin - at);
      ASSERT_EQ(made.size(), c.new_begin);
      made += b.substr(c.new_begin, c.new_end - c.new_begin);
      touched += c.old_end - c.old_begin;
      touched += c.new_end - c.new_begin;
      at = c.old_end;
      first = false;
    }
    made += a.substr(at);
    ASSERT_EQ(made, b);
    ASSERT_EQ(touched, a.size() + b.size() - 2 * common(a, b)) << a << " " << b;
  }
}

TEST(TextDiff, LongOnes) {
  reloco::xoshiro256ss random(2);
  const std::string a = letters(random, 5000, 4, false);
  std::string b = a;
  for (int i = 0; i < 300; ++i) {
    const std::size_t at = random.next() % b.size();
    b.erase(at, 1 + random.next() % 5);
    b.insert(at, 1 + random.next() % 5, static_cast<char>('a' + random.next() % 4));
  }
  std::vector<std::uint32_t> memory(reloco::diff_memory_for(a.size(), b.size()));
  std::vector<diff_change> room(5000);
  const span<const char> old_text = chars(a);
  const span<const char> new_text = chars(b);
  const auto changes = reloco::diff(old_text, new_text, memory, room);
  ASSERT_TRUE(changes);
  EXPECT_EQ(reloco::diff(old_text, new_text, memory, span<diff_change>(room).first(10)).error(),
            error::capacity_exceeded);
  EXPECT_EQ(reloco::diff(old_text, new_text, span<std::uint32_t>(memory).first(100), room).error(),
            error::capacity_exceeded);
  const std::string other = letters(random, 3000, 26, false);
  EXPECT_TRUE(reloco::diff(old_text, chars(other), memory, room)); // nothing in common
}

TEST(TextDiff, PatchesThereAndBack) {
  reloco::xoshiro256ss random(3);
  std::vector<std::uint32_t> memory(2000);
  std::vector<diff_change> room(100);
  for (int i = 0; i < 20000; ++i) {
    const std::size_t size_a = random.next() % 30;
    const std::size_t size_b = random.next() % 6;
    const std::size_t from = random.next() % (size_a + 1);
    const std::string a = letters(random, size_a, 5, true);
    std::string b = a;
    b.replace(std::min(from * 2, b.size()), 2 * (random.next() % 4), letters(random, size_b, 5, true));
    std::vector<string_view> old_room;
    const span<const string_view> old_lines = split(a, old_room);
    std::vector<string_view> new_room;
    const span<const string_view> new_lines = split(b, new_room);
    const auto changes = reloco::diff(old_lines, new_lines, memory, room);
    ASSERT_TRUE(changes);
    text_out patch;
    reloco::write_unified(old_lines, new_lines, *changes, random.next() % 4, patch);
    text_out made;
    ASSERT_TRUE(reloco::apply_unified(old_lines, patch.all, made)) << patch.all;
    ASSERT_EQ(made.all, b) << patch.all;
    text_out again;
    ASSERT_TRUE(reloco::apply_unified(new_lines, patch.all, again, reloco::patch_direction::back));
    ASSERT_EQ(again.all, a) << patch.all;
  }
}

TEST(TextDiff, AsDiffWritesIt) {
  const std::string a = "one\ntwo\nthree\nfour\nfive\nsix\nseven\neight\nnine\nten\neleven\ntwelve";
  const std::string b = "one\n2\nthree\nfour\nfive\nsix\nseven\neight\nnine\nten\neleven\ntwelve\nthirteen\n";
  const std::string expected = "@@ -1,5 +1,5 @@\n one\n-two\n+2\n three\n four\n five\n"
                               "@@ -9,4 +9,5 @@\n nine\n ten\n eleven\n-twelve\n\\ No newline at end of file\n"
                               "+twelve\n+thirteen\n";
  std::vector<string_view> old_room;
  const span<const string_view> old_lines = split(a, old_room);
  std::vector<string_view> new_room;
  const span<const string_view> new_lines = split(b, new_room);
  std::vector<std::uint32_t> memory(400);
  std::vector<diff_change> room(10);
  const auto changes = reloco::diff(old_lines, new_lines, memory, room);
  ASSERT_TRUE(changes);
  text_out patch;
  reloco::write_unified(old_lines, new_lines, *changes, 3, patch);
  EXPECT_EQ(patch.all, expected);

  const std::string moved = "zero\n0.1\n0.2\n" + a; // it is three lines further down
  std::vector<string_view> moved_room;
  const span<const string_view> moved_lines = split(moved, moved_room);
  const std::string named = "--- a\n+++ b\n" + expected;
  text_out made;
  ASSERT_TRUE(reloco::apply_unified(moved_lines, named, made));
  EXPECT_EQ(made.all, "zero\n0.1\n0.2\n" + b);

  text_out none;
  EXPECT_EQ(reloco::apply_unified(new_lines, expected, none).error(), error::not_found);
  for (const string_view bad :
       {"@@ -1 +1\n", "@@ -1 +1 @@\n one\n+x\n", "@@ -1,2 +1,2 @@\n one\n", "@@ -0,1 +1 @@\n one\n",
        "@@ -1 +1 @@\n*one\n", "@@ -99999999999 +1 @@\n one\n", "@@ -1 +1 @@\n one"}) {
    EXPECT_EQ(reloco::apply_unified(old_lines, bad, none).error(), error::bad_message) << bad.size();
  }
}

std::uint32_t slowly(const std::string &a, const std::string &b) {
  std::vector<std::vector<std::uint32_t>> t(a.size() + 1, std::vector<std::uint32_t>(b.size() + 1));
  for (std::size_t i = 0; i <= a.size(); ++i) {
    for (std::size_t k = 0; k <= b.size(); ++k) {
      t.at(i).at(k) = i == 0   ? static_cast<std::uint32_t>(k)
                      : k == 0 ? static_cast<std::uint32_t>(i)
                               : std::min({t.at(i - 1).at(k) + 1, t.at(i).at(k - 1) + 1,
                                           t.at(i - 1).at(k - 1) + (a.at(i - 1) == b.at(k - 1) ? 0U : 1U)});
    }
  }
  return t.at(a.size()).at(b.size());
}

TEST(TextDiff, EditDistance) {
  reloco::xoshiro256ss random(4);
  reloco::array<std::uint32_t, 16> memory{};
  EXPECT_EQ(reloco::edit_distance("kitten", "sitting", memory.as_span()).value_or(0), 3U);
  for (int i = 0; i < 40000; ++i) {
    const std::size_t size_a = random.next() % 16;
    const std::size_t size_b = random.next() % 16;
    const std::string a = letters(random, size_a, 3, false);
    const std::string b = letters(random, size_b, 3, false);
    const std::uint32_t expected = slowly(a, b);
    const std::uint32_t limit = static_cast<std::uint32_t>(random.next() % 10);
    ASSERT_EQ(reloco::edit_distance(a, b, memory.as_span()).value_or(99), expected);
    ASSERT_EQ(reloco::edit_distance(a, b, memory.as_span(), limit).value_or(99), std::min(expected, limit + 1));
  }
  EXPECT_EQ(reloco::edit_distance("abcd", "efgh", memory.as_span().first(3)).error(), error::capacity_exceeded);

  constexpr reloco::array<string_view, 4> known{{"commit", "status", "stash", "start"}};
  EXPECT_EQ(reloco::closest("stauts", known.as_span(), memory.as_span()).value_or(9), 1U);
  EXPECT_EQ(reloco::closest("stsh", known.as_span(), memory.as_span()).value_or(9), 2U);
  EXPECT_FALSE(reloco::closest("push", known.as_span(), memory.as_span()));
}

} // namespace
