// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// glob.hpp and regex.hpp.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/glob.hpp>
#include <reloco/regex.hpp>

#include <cstdint>
#include <regex>
#include <string>

namespace {

using reloco::error;
using reloco::glob_match;
using reloco::glob_match_path;
using reloco::regex;
using reloco::regex_of;
using reloco::string_view;

void add(std::string &to, string_view more) {
  for (const char c : more) {
    to += c;
  }
}

TEST(Glob, Names) {
  static_assert(glob_match("*.log", "a.log"));
  EXPECT_TRUE(glob_match("", ""));
  EXPECT_FALSE(glob_match("", "a"));
  EXPECT_TRUE(glob_match("*", ""));
  EXPECT_TRUE(glob_match("***", "abc"));
  EXPECT_TRUE(glob_match("a*b*c", "aXbXbXc"));
  EXPECT_FALSE(glob_match("a*b*c", "aXbXbX"));
  EXPECT_TRUE(glob_match("log-[0-9]?", "log-1x"));
  EXPECT_FALSE(glob_match("log-[0-9]?", "log-x1"));
  EXPECT_TRUE(glob_match("[!a-c]", "d"));
  EXPECT_FALSE(glob_match("[^a-c]", "b"));
  EXPECT_TRUE(glob_match("[]]", "]"));
  EXPECT_TRUE(glob_match("[!]]", "x"));
  EXPECT_TRUE(glob_match("[a-]", "-"));
  EXPECT_TRUE(glob_match("[\\]]", "]"));
  EXPECT_FALSE(glob_match("[a", "a"));
  EXPECT_FALSE(glob_match("a\\", "a\\"));
  EXPECT_TRUE(glob_match("\\*", "*"));
  EXPECT_FALSE(glob_match("\\*", "x"));
  EXPECT_TRUE(glob_match("a*", "a/b"));
  EXPECT_TRUE(glob_match("READ*", "readme", {true}));
  EXPECT_TRUE(glob_match("[a-c]", "B", {true}));
  EXPECT_FALSE(glob_match("READ*", "readme"));
}
TEST(Glob, Paths) {
  EXPECT_TRUE(glob_match_path("src/*.hpp", "src/a.hpp"));
  EXPECT_FALSE(glob_match_path("src/*.hpp", "src/x/a.hpp"));
  EXPECT_FALSE(glob_match_path("src?a", "src/a"));
  EXPECT_FALSE(glob_match_path("src[/]a", "src/a"));
  EXPECT_TRUE(glob_match_path("src/**.hpp", "src/x/y/a.hpp"));
  EXPECT_TRUE(glob_match_path("src/**/a.hpp", "src/a.hpp"));
  EXPECT_TRUE(glob_match_path("src/**/a.hpp", "src/x/y/a.hpp"));
  EXPECT_FALSE(glob_match_path("src/**/a.hpp", "src/xa.hpp"));
  EXPECT_TRUE(glob_match_path("**/a", "a"));
  EXPECT_TRUE(glob_match_path("**/b/*/d", "a/b/b/c/d"));
  EXPECT_FALSE(glob_match_path("**/b/*/d", "a/b/b/c/e/d"));
  EXPECT_TRUE(glob_match_path("**", "a/b"));
  EXPECT_TRUE(glob_match_path("a/**", "a/b/c"));
}
TEST(Glob, DoesNotTakeForever) {
  std::string pattern;
  for (int i = 0; i < 100; ++i) {
    pattern += "a*";
  }
  pattern += "b";
  const std::string text(5000, 'a');
  EXPECT_FALSE(glob_match(pattern, text));
}

/** All ways to match, tried one after the other. */
// NOLINTNEXTLINE(misc-no-recursion): as deep as its short patterns are long
bool slow(string_view p, string_view t, bool path) {
  if (p.empty()) {
    return t.empty();
  }
  if (p[0] == '*') {
    const bool two = p.size() > 1 && p[1] == '*';
    std::size_t n = 0;
    while (n < p.size() && p[n] == '*') {
      ++n;
    }
    const string_view rest = p.substr(n);
    for (std::size_t i = 0; i <= t.size(); ++i) {
      if (slow(rest, t.substr(i), path)) {
        return true;
      }
      if (i < t.size() && t[i] == '/' && path && !two) {
        break;
      }
    }
    return false;
  }
  return !t.empty() && (p[0] == '?' ? !(path && t[0] == '/') : p[0] == t[0]) && slow(p.substr(1), t.substr(1), path);
}
TEST(Glob, ComparedWithTryingAll) {
  std::uint32_t seed = 1;
  auto random = [&seed](std::uint32_t n) {
    seed = seed * 1664525U + 1013904223U;
    return (seed >> 16U) % n;
  };
  auto make = [&](string_view letters, std::uint32_t most) {
    std::string s;
    for (std::uint32_t n = random(most + 1); n != 0; --n) {
      s += letters[random(static_cast<std::uint32_t>(letters.size()))];
    }
    return s;
  };
  int matched = 0;
  for (int i = 0; i < 60000; ++i) {
    const std::string p = make("ab/**?", 7);
    const std::string t = make("ab/", 8);
    EXPECT_EQ(glob_match(p, t), slow(p, t, false)) << p << " " << t;
    if (p.find("**/") == std::string::npos) { // which has a meaning of its own
      EXPECT_EQ(glob_match_path(p, t), slow(p, t, true)) << p << " " << t;
    }
    matched += glob_match(p, t) ? 1 : 0;
  }
  EXPECT_GT(matched, 1000);
}

bool all(string_view expression, string_view text) {
  const auto r = regex<200, 16>::compile(expression);
  EXPECT_TRUE(r) << expression.size();
  return r && r->matches(text);
}
/** The place of the first match, such as "2-5". */
std::string first(string_view expression, string_view text, reloco::regex_options options = {}) {
  const auto r = regex<200, 16>::compile(expression, options);
  if (!r) {
    return "error";
  }
  regex<200, 16>::memory m;
  const auto f = r->find(text, m);
  EXPECT_EQ(f.has_value(), r->contains(text));
  return f.has_value() ? std::to_string(f->begin) + "-" + std::to_string(f->end) : "none";
}

TEST(Regex, Matches) {
  EXPECT_TRUE(all("", ""));
  EXPECT_FALSE(all("", "a"));
  EXPECT_TRUE(all("abc", "abc"));
  EXPECT_FALSE(all("abc", "abcd"));
  EXPECT_TRUE(all("a|b|cd", "cd"));
  EXPECT_FALSE(all("a|b|cd", "c"));
  EXPECT_TRUE(all("a|", ""));
  EXPECT_TRUE(all("x(a|(b|c)d)*y", "xacdbday"));
  EXPECT_TRUE(all("(a*)*", "aaa"));
  EXPECT_TRUE(all("(a*)+b", "b"));
  EXPECT_TRUE(all("(a|b?)+c", "abbac"));
  EXPECT_TRUE(all("a{3}", "aaa"));
  EXPECT_FALSE(all("a{3}", "aa"));
  EXPECT_TRUE(all("(ab){2,}", "ababab"));
  EXPECT_FALSE(all("(ab){2,}", "ab"));
  EXPECT_TRUE(all("(a|bc){1,3}", "abca"));
  EXPECT_FALSE(all("(a|bc){1,3}", "aaaa"));
  EXPECT_TRUE(all("ba{0}c", "bc"));
  EXPECT_TRUE(all("[a-c\\d_-]+", "a-1_c"));
  EXPECT_TRUE(all("[]x]+", "x]"));
  EXPECT_TRUE(all("[^\\s]\\S\\s", "ab "));
  EXPECT_FALSE(all(".", "\n"));
  EXPECT_TRUE(all("\\x41\\.\\t", "A.\t"));
  EXPECT_TRUE(all("(?:ab)?", ""));
  EXPECT_TRUE(all("\\bab\\b", "ab"));
  EXPECT_FALSE(all("a\\bb", "ab"));
  EXPECT_TRUE(all("a\\Bb", "ab"));
  EXPECT_TRUE(all("^^a$$", "a"));
}
TEST(Regex, Finds) {
  EXPECT_EQ(first("b+", "aabbbab"), "2-5");
  EXPECT_EQ(first("abcd|c", "abcd"), "0-4");
  EXPECT_EQ(first("abce|c", "abcd"), "2-3");
  EXPECT_EQ(first("a|ab|abc", "xabc"), "1-4"); // the longest
  EXPECT_EQ(first("x*", "aaa"), "0-0");
  EXPECT_EQ(first("x", "aaa"), "none");
  EXPECT_EQ(first("^b", "ab"), "none");
  EXPECT_EQ(first("a$", "aa"), "1-2");
  EXPECT_EQ(first("\\bis\\b", "this is"), "5-7");
  EXPECT_EQ(first("ERR[a-z]+", "an Error", {true}), "3-8");
  const regex<64> number("[0-9]+");
  regex<64>::memory m;
  const string_view text = "10, 200";
  const auto second = number.find(text, m, 2);
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(text.substr(second->begin, second->size()), "200");
}
TEST(Regex, WhatIsWrong) {
  for (const char *e : {"(", ")", "a)", "*", "a**", "(*a)", "[", "[a", "[b-a]", "a{", "a{x}", "a{2,1}", "\\", "\\q",
                        "\\x4", "(?a)", "a{,2}", "^*", "[\\"}) {
    EXPECT_EQ(regex<64>::compile(e).error(), error::bad_message) << e;
  }
  EXPECT_EQ(regex<64>::compile("a{100}").error(), error::capacity_exceeded);
  EXPECT_EQ(regex<64>::compile("a{99999999999999999999}").error(), error::capacity_exceeded);
  EXPECT_EQ((regex<64, 1>::compile("\\d\\s").error()), error::capacity_exceeded);
  EXPECT_TRUE((regex<64, 1>::compile("\\d[0-9]")));
  EXPECT_EQ(regex<64>::compile("((((((((a))))))))").error(), error::capacity_exceeded);
  EXPECT_EQ(regex<3>::compile("abc").error(), error::capacity_exceeded);
  EXPECT_TRUE(regex<4>::compile("abc"));
}
TEST(Regex, ByTheCompiler) {
  constexpr auto version = regex_of<32>("v?[0-9]+(\\.[0-9]+){2}");
  static_assert(version.matches("v1.20.3"));
  static_assert(!version.matches("1.2"));
  static_assert(version.contains("is 1.2.3!"));
  EXPECT_LE(version.size(), 32U);
}
TEST(Regex, DoesNotTakeForever) {
  const std::string text(20000, 'a');
  EXPECT_FALSE(all("(a*)*b", text));
  EXPECT_FALSE(all("(a|aa)+b", text));
  EXPECT_EQ(first("(a|aa)+", text), "0-20000");
}
TEST(Regex, ComparedWithStd) {
  std::uint32_t seed = 7;
  auto random = [&seed](std::uint32_t n) {
    seed = seed * 1664525U + 1013904223U;
    return (seed >> 16U) % n;
  };
  const reloco::array<string_view, 10> parts{"a",    "b",    "c", "(a|b)",   "(ab|c)",
                                             "[ab]", "[^a]", ".", "(a|bc|)", "(b(a|c)*)"};
  const reloco::array<string_view, 9> times{"", "", "", "*", "+", "?", "{2}", "{1,2}", "{0,2}"};
  int found = 0;
  for (int i = 0; i < 3000; ++i) {
    std::string e;
    std::string same; // for std::regex: POSIX has no empty alternatives, and libc++ refuses them
    for (std::uint32_t n = random(4) + 1; n != 0; --n) {
      const string_view part = parts[random(10)];
      const string_view more = times[random(9)];
      const string_view next = n > 1 && random(5) == 0 ? "|" : "";
      add(e, part);
      add(e, more);
      add(e, next);
      add(same, part == "(a|bc|)" ? string_view("((a|bc)?)") : part);
      add(same, more);
      add(same, next);
    }
    std::string t;
    for (std::uint32_t n = random(9); n != 0; --n) {
      t += string_view("abc")[random(3)];
    }
    const std::regex other(same, std::regex::extended);
    // The first and longest by trying all parts: libstdc++ does not always find the longest.
    std::string where = "none";
    for (std::size_t from = 0; from <= t.size() && where == "none"; ++from) {
      for (std::size_t to = t.size() + 1; to-- > from && where == "none";) {
        if (std::regex_match(t.substr(from, to - from), other)) {
          where = std::to_string(from) + "-" + std::to_string(to);
        }
      }
    }
    EXPECT_EQ(first(e, t), where) << e << " in " << t;
    EXPECT_EQ(all(e, t), std::regex_match(t, other)) << e << " in " << t;
    found += where != "none" ? 1 : 0;
  }
  EXPECT_GT(found, 1000);
}

TEST(Regex, CharactersOfUtf8) {
  // What repeats is all of a character, not its last byte.
  constexpr auto letters = reloco::regex_of<16>("\u00E9{2}\u4F60?");
  static_assert(letters.matches("\u00E9\u00E9"));
  EXPECT_TRUE(letters.matches("\u00E9\u00E9\u4F60"));
  EXPECT_FALSE(letters.matches("\u00E9"));
  EXPECT_FALSE(letters.matches("\u00E9\u00E9\xE4\xBD"));

  reloco::regex_options utf8;
  utf8.utf8 = true;
  const auto three = reloco::regex_of<16>(".{3}", utf8);
  EXPECT_TRUE(three.matches("a\u00E9\U0001F432"));
  EXPECT_FALSE(three.matches("\U0001F432"));
  EXPECT_FALSE(three.matches("a\nb"));
  const auto others = reloco::regex_of<16>("[^a]\\D\\W\\S", utf8);
  EXPECT_TRUE(others.matches("\u4F60\u4F60\u4F60\u4F60"));
  EXPECT_FALSE(others.matches("a\u4F60\u4F60\u4F60"));
  EXPECT_FALSE(others.matches("\u4F60\u4F60\u4F60"));
  EXPECT_FALSE(reloco::regex<16>::compile("[\u00E9]", utf8));
  reloco::regex<16>::memory memory;
  const auto found = three.find("\n\u4F60\u4F60\u4F60\u4F60", memory);
  ASSERT_TRUE(found);
  EXPECT_EQ(found->begin, 1U);
  EXPECT_EQ(found->size(), 9U);

  auto changed = reloco::regex_of<16>("a");
  EXPECT_TRUE(changed.assign("b+"));
  EXPECT_TRUE(changed.matches("bb"));
  EXPECT_FALSE(changed.assign("("));
  EXPECT_TRUE(changed.matches(""));
  EXPECT_FALSE(changed.matches("bb"));
}

} // namespace
