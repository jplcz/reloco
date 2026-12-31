// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// text_search.hpp and suffix_array.hpp, against searches that try every place.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/random.hpp>
#include <reloco/suffix_array.hpp>
#include <reloco/text_search.hpp>

#include <algorithm>
#include <string>
#include <tuple>
#include <vector>

namespace {

using reloco::error;
using reloco::pattern_match;
using reloco::string_view;

std::string letters(reloco::xoshiro256ss &random, std::size_t size, unsigned kinds) {
  std::string s;
  for (std::size_t i = 0; i < size; ++i) {
    s.push_back(static_cast<char>('a' + random.next() % kinds));
  }
  return s;
}

static_assert(reloco::substring_finder("abcabd").find("abcabcabd") == 3);
static_assert(reloco::substring_finder("x").find("abc") == string_view::npos);
static_assert(reloco::substring_finder("aa").count("aaaaa") == 2);

TEST(TextSearch, OneText) {
  const reloco::substring_finder none("");
  EXPECT_EQ(none.find("abc", 3), 3U);
  EXPECT_EQ(none.find("abc", 4), string_view::npos);
  EXPECT_EQ(none.count("abc"), 0U);
  const reloco::substring_finder high("\xFF\x80");
  EXPECT_EQ(high.find("\x80\xFF\xFF\x80"), 2U);
  EXPECT_FALSE(high.is_in("\xFF"));

  reloco::xoshiro256ss random(1);
  for (int i = 0; i < 60000; ++i) {
    const unsigned kinds = 1 + static_cast<unsigned>(random.next() % 3);
    const std::size_t size = random.next() % 60;
    const std::size_t size_of_what = 1 + random.next() % 12;
    std::string text = letters(random, size, kinds);
    std::string what = letters(random, size_of_what, kinds);
    if (random.next() % 2 != 0) { // one that repeats itself
      const std::string more = what.substr(0, random.next() % (what.size() + 1));
      const std::string half = what + more;
      what = half + half;
      text.insert(random.next() % (text.size() + 1), what);
    }
    const std::size_t from = random.next() % (text.size() + 1);
    const std::size_t expected = text.find(what, from);
    ASSERT_EQ(reloco::substring_finder(what).find(text, from), expected) << text << " " << what << " " << from;
  }
}

using found = std::tuple<std::uint64_t, std::uint64_t, std::uint32_t>;
struct keeper {
  std::vector<found> got{};
  void operator()(const pattern_match &m) noexcept { got.emplace_back(m.end, m.begin, m.pattern); }
};

TEST(TextSearch, ManyTexts) {
  reloco::xoshiro256ss random(2);
  reloco::pattern_storage<200> memory;
  for (int i = 0; i < 20000; ++i) {
    const unsigned kinds = 1 + static_cast<unsigned>(random.next() % 3);
    std::vector<std::string> words;
    for (std::size_t n = 1 + random.next() % 8; n != 0; --n) {
      const std::size_t size = 1 + random.next() % 6;
      const std::string w = letters(random, size, kinds);
      if (std::find(words.begin(), words.end(), w) == words.end()) {
        words.push_back(w);
      }
    }
    const std::vector<string_view> views(words.begin(), words.end());
    const auto set = reloco::pattern_set::try_create(views, memory.rooms());
    ASSERT_TRUE(set);
    const std::size_t size = random.next() % 50;
    const std::string text = letters(random, size, kinds);

    std::vector<found> expected; // by their ends, the longer ones first
    for (std::uint32_t w = 0; w < words.size(); ++w) {
      const std::string &word = words.at(w);
      for (std::size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1)) {
        expected.emplace_back(at + word.size(), at, w);
      }
    }
    std::sort(expected.begin(), expected.end());
    keeper all;
    set->search(text, all);
    ASSERT_EQ(all.got, expected);

    keeper pieces;
    reloco::pattern_scanner scan(*set);
    for (std::size_t at = 0; at < text.size();) {
      const std::size_t n = std::min<std::size_t>(1 + random.next() % 7, text.size() - at);
      scan.feed(string_view(text).substr(at, n), pieces);
      at += n;
    }
    ASSERT_EQ(pieces.got, expected);
    ASSERT_EQ(scan.size(), text.size());
    ASSERT_LE(scan.pending(), text.size());

    const std::size_t from = random.next() % (text.size() + 1);
    reloco::optional<found> first;
    for (const auto &[end, begin, w] : expected) {
      if (begin >= from &&
          (!first || begin < std::get<1>(*first) || (begin == std::get<1>(*first) && end > std::get<0>(*first)))) {
        first = found(end, begin, w);
      }
    }
    const auto m = set->find(text, from);
    ASSERT_EQ(m.has_value(), first.has_value());
    if (m) {
      ASSERT_EQ(found(m->end, m->begin, m->pattern), *first);
    }
  }
}

TEST(TextSearch, ManyTextsAsTheyAreGiven) {
  reloco::pattern_storage<32> memory;
  constexpr reloco::array<string_view, 3> words{{"Error", "fatal", "out of memory"}};
  const auto set = reloco::pattern_set::try_create(words.as_span(), memory.rooms(), reloco::letter_case::ignored);
  ASSERT_TRUE(set);
  EXPECT_EQ(set->size(), 24U);
  EXPECT_TRUE(set->is_any_in("a FATAL one"));
  EXPECT_FALSE(set->is_any_in("err or"));
  const auto m = set->find("kernel: Out Of Memory: ERROR");
  ASSERT_TRUE(m);
  EXPECT_EQ(m->pattern, 2U);
  EXPECT_EQ(m->begin, 8U);

  reloco::pattern_storage<8> small;
  EXPECT_EQ(reloco::pattern_set::try_create(words.as_span(), small.rooms()).error(), error::capacity_exceeded);
  constexpr reloco::array<string_view, 2> twice{{"ab", "AB"}};
  EXPECT_TRUE(reloco::pattern_set::try_create(twice.as_span(), small.rooms()));
  EXPECT_EQ(reloco::pattern_set::try_create(twice.as_span(), small.rooms(), reloco::letter_case::ignored).error(),
            error::already_exists);
  constexpr reloco::array<string_view, 1> empty{{""}};
  EXPECT_EQ(reloco::pattern_set::try_create(empty.as_span(), small.rooms()).error(), error::invalid_argument);
  const auto nothing = reloco::pattern_set::try_create({}, small.rooms());
  ASSERT_TRUE(nothing);
  EXPECT_FALSE(nothing->is_any_in("abc"));
}

TEST(SuffixArray, IsTheOrderOfAllSuffixes) {
  reloco::xoshiro256ss random(3);
  std::vector<std::uint32_t> order(400);
  std::vector<std::uint32_t> memory(1200);
  for (int i = 0; i < 4000; ++i) {
    const std::string text =
        letters(random, random.next() % (i % 50 == 0 ? 400 : 40), 1 + static_cast<unsigned>(random.next() % 4));
    const auto index = reloco::suffix_array::try_create(text, order, memory);
    ASSERT_TRUE(index);
    ASSERT_EQ(index->order().size(), text.size());
    std::size_t longest = 0;
    for (std::size_t k = 1; k < text.size(); ++k) {
      const std::string a = text.substr(index->order()[k - 1]);
      const std::string b = text.substr(index->order()[k]);
      ASSERT_LT(a, b);
      std::size_t same = 0;
      while (same < a.size() && a.at(same) == b.at(same)) {
        ++same;
      }
      longest = std::max(longest, same);
    }
    const auto repeat = index->longest_repeat(memory);
    ASSERT_TRUE(repeat);
    ASSERT_EQ(repeat->size(), longest);

    const std::size_t size_of_what = random.next() % 4;
    const std::string what = letters(random, size_of_what, 4);
    std::vector<std::size_t> expected;
    for (std::size_t at = text.find(what); at != std::string::npos && at < text.size(); at = text.find(what, at + 1)) {
      expected.push_back(at);
    }
    const auto places = index->find(what);
    std::vector<std::size_t> got(places.begin(), places.end());
    std::sort(got.begin(), got.end());
    ASSERT_EQ(got, expected);
  }
  EXPECT_EQ(reloco::suffix_array::try_create("banana", reloco::span<std::uint32_t>(order).first(5), memory).error(),
            error::capacity_exceeded);
  const auto banana = reloco::suffix_array::try_create("banana", order, memory);
  EXPECT_EQ(banana->longest_repeat(memory).value_or(""), "ana");
}

} // namespace
