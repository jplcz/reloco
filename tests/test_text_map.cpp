// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// text_map.hpp: by hand, and against std::map with keys that have much in common.

#include <gtest/gtest.h>

#include <reloco/measured_allocator.hpp>
#include <reloco/text_map.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco::string_view;
using reloco::text_map;

std::string str(string_view v) {
  std::string s;
  for (const char c : v) {
    s += c;
  }
  return s;
}
string_view view(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }

/** @brief The value of a key, or -1. */
int at(const text_map<int> &m, string_view key) {
  const auto v = m.find(key);
  return v ? *v : -1;
}
/** @brief The keys of a range, each in brackets. */
template <typename Range> std::string keys(const Range &r) {
  std::string s;
  for (const auto e : r) {
    s += "[" + str(e.key) + "]";
  }
  return s;
}
/** @brief The numbers of @p list are its places. */
text_map<int> map_of(const std::vector<std::string> &list) {
  text_map<int> m;
  int n = 0;
  for (const std::string &k : list) {
    EXPECT_TRUE(m.try_insert(view(k), n++));
  }
  return m;
}

TEST(TextMap, FindsInOrder) {
  text_map<int> m = map_of({"show version", "show", "exit", "show interfaces", "", "set"});
  EXPECT_EQ(m.size(), 6U);
  EXPECT_EQ(keys(m), "[][exit][set][show][show interfaces][show version]");
  EXPECT_EQ(at(m, "show"), 1);
  EXPECT_EQ(at(m, ""), 4);
  EXPECT_FALSE(m.find("sho").has_value());
  EXPECT_FALSE(m.find("show ").has_value());
  EXPECT_FALSE(m.find("show versions").has_value());
  EXPECT_FALSE(m.contains("zzz"));
  EXPECT_EQ(m.try_insert("set", 9).error(), error::already_exists);
  EXPECT_EQ(at(m, "set"), 5);
  ASSERT_TRUE(m.try_assign("set", 9));
  ASSERT_TRUE(m.try_assign("sett", 10));
  EXPECT_EQ(at(m, "set"), 9);
  *m.find_mut("sett") += 1;
  EXPECT_EQ(at(m, "sett"), 11);
  EXPECT_FALSE(m.find_mut("nothing").has_value());
  m.for_each_mut([](string_view k, int &v) noexcept { v = static_cast<int>(k.size()); });
  EXPECT_EQ(at(m, "exit"), 4);
  EXPECT_EQ(str(m.first()->key) + "/" + str(m.last()->key), "/show version");
}

TEST(TextMap, Ranges) {
  const text_map<int> m = map_of({"a", "ab", "abc", "abd", "b", "ba", "c"});
  EXPECT_EQ(keys(m.with_prefix("ab")), "[ab][abc][abd]");
  EXPECT_EQ(keys(m.with_prefix("")), keys(m));
  EXPECT_EQ(keys(m.with_prefix("abc")), "[abc]");
  EXPECT_EQ(keys(m.with_prefix("c")), "[c]");
  EXPECT_TRUE(m.with_prefix("abcd").empty());
  EXPECT_TRUE(m.with_prefix("x").empty());
  EXPECT_EQ(keys(m.from("abcd")), "[abd][b][ba][c]");
  EXPECT_EQ(keys(m.from("abd")), "[abd][b][ba][c]");
  EXPECT_TRUE(m.from("ca").empty());
  EXPECT_EQ(keys(m.between("ab", "b")), "[ab][abc][abd]");
  EXPECT_TRUE(m.between("b", "ab").empty());
  EXPECT_TRUE(m.between("b", "b").empty());
}

TEST(TextMap, Completion) {
  const text_map<int> m = map_of({"interface", "interrupt", "internal", "show", "i\xC3\xB3"});
  EXPECT_EQ(str(m.completion("in").value_or("?")), "inter");
  EXPECT_EQ(str(m.completion("inter").value_or("?")), "inter");
  EXPECT_EQ(str(m.completion("interr").value_or("?")), "interrupt");
  EXPECT_EQ(str(m.completion("s").value_or("?")), "show");
  EXPECT_EQ(str(m.completion("").value_or("?")), "");
  EXPECT_FALSE(m.completion("x").has_value());
  EXPECT_FALSE(m.completion("shows").has_value());
}

TEST(TextMap, LongestPrefix) {
  const text_map<int> m = map_of({"/", "/api", "/api/users/", "/static/"});
  const auto found = [&m](string_view text) {
    const auto e = m.longest_prefix(text);
    return e ? str(e->key) : "-";
  };
  EXPECT_EQ(found("/api/users/7"), "/api/users/");
  EXPECT_EQ(found("/api/users"), "/api");
  EXPECT_EQ(found("/api"), "/api");
  EXPECT_EQ(found("/apx"), "/");
  EXPECT_EQ(found("/static"), "/");
  EXPECT_EQ(found("x"), "-");
  EXPECT_EQ(found(""), "-");
  std::string all;
  m.for_each_prefix("/api/users/7", [&all](const auto &e) noexcept { all += str(e.key) + " "; });
  EXPECT_EQ(all, "/ /api /api/users/ ");
}

TEST(TextMap, AnyBytes) {
  const std::string zero("\0", 1);
  const std::string zeros("\0\0", 2);
  const text_map<int> m = map_of({zeros, "\xFF", zero, "", "\x7F", "\x80"});
  EXPECT_EQ(keys(m), "[][" + zero + "][" + zeros + "][\x7F][\x80][\xFF]");
  EXPECT_EQ(at(m, view(zero)), 2);
}

TEST(TextMap, RemovesAndUsesAgain) {
  text_map<int> m = map_of({"a", "ab", "abc", "abd", "b"});
  EXPECT_FALSE(m.erase("abx"));
  EXPECT_FALSE(m.erase(""));
  EXPECT_EQ(m.take("ab").value_or(-1), 1);
  EXPECT_FALSE(m.take("ab").has_value());
  EXPECT_EQ(keys(m), "[a][abc][abd][b]");
  EXPECT_EQ(m.erase_prefix("ab"), 2U);
  EXPECT_EQ(m.erase_prefix("ab"), 0U);
  EXPECT_TRUE(m.erase("a") && m.erase("b"));
  EXPECT_TRUE(m.empty() && !m.first() && !m.last());
  EXPECT_EQ(keys(m), "");
  EXPECT_FALSE(m.erase("b") || m.contains("") || m.longest_prefix("b").has_value());
  ASSERT_TRUE(m.try_insert("again", 1));
  EXPECT_EQ(keys(m), "[again]");
  EXPECT_EQ(m.erase_prefix(""), 1U);
  ASSERT_TRUE(m.try_insert("c", 1));
  text_map<int> other(std::move(m));
  EXPECT_EQ(keys(other), "[c]");
  m = map_of({"x"});
  EXPECT_EQ(keys(m), "[x]");
  auto copy = other.try_clone();
  ASSERT_TRUE(copy);
  EXPECT_TRUE(other.erase("c"));
  EXPECT_EQ(keys(*copy), "[c]");
  other.clear();
  EXPECT_TRUE(other.empty());
}

/** @brief Numbers that are the same each time. */
std::size_t below(std::uint32_t &state, std::size_t n) {
  state ^= state << 13U;
  state ^= state >> 17U;
  state ^= state << 5U;
  return static_cast<std::size_t>(state) % n;
}
/** @brief A short key of few letters, some of which differ in one half of the byte only. */
std::string random_key(std::uint32_t &state) {
  constexpr string_view letters("ab\x61\x10q\xFF\0\x01", 8);
  std::string k;
  for (std::size_t n = below(state, 9); n != 0; --n) {
    const std::size_t few = below(state, 8) + 1; // so that the first ones are more frequent
    k += letters[below(state, few)];
  }
  return k;
}
std::string keys_of(const std::map<std::string, int> &m, const std::string &from, const std::string &prefix) {
  std::string s;
  for (const auto &[k, v] : m) {
    if (k >= from && k.compare(0, prefix.size(), prefix) == 0) {
      s += "[" + k + "]";
    }
  }
  return s;
}

TEST(TextMap, AsAnOrderedMap) {
  for (std::uint32_t seed = 1; seed < 40; ++seed) {
    std::uint32_t state = seed;
    text_map<int> m;
    std::map<std::string, int> model;
    const std::size_t adds = 2 + seed % 5; // of 8
    for (int step = 0; step < 600; ++step) {
      const std::string k = random_key(state);
      if (below(state, 8) < adds) {
        const bool fresh = model.emplace(k, step).second;
        EXPECT_EQ(m.try_insert(view(k), step).has_value(), fresh);
      } else {
        EXPECT_EQ(m.erase(view(k)), model.erase(k) != 0);
      }
      ASSERT_EQ(m.size(), model.size());
      const std::string q = random_key(state);
      ASSERT_EQ(at(m, view(q)), model.count(q) != 0 ? model.at(q) : -1);
      std::string longest = "-";
      for (std::size_t n = 0; n <= q.size(); ++n) {
        longest = model.count(q.substr(0, n)) != 0 ? q.substr(0, n) : longest;
      }
      const auto best = m.longest_prefix(view(q));
      ASSERT_EQ(best ? str(best->key) : "-", longest);
      if (step % 8 == 0) {
        ASSERT_EQ(keys(m), keys_of(model, "", ""));
        ASSERT_EQ(keys(m.from(view(q))), keys_of(model, q, ""));
        ASSERT_EQ(keys(m.with_prefix(view(q))), keys_of(model, "", q));
      }
    }
  }
}

TEST(TextMap, WithoutMemoryNothingChanges) {
  const std::vector<std::string> list{"a long key that is not stored in place 1",
                                      "a long key that is not stored in place 2",
                                      "a long key",
                                      "b",
                                      "ba",
                                      "bb",
                                      "bc",
                                      "bd",
                                      "be"};
  std::size_t failures = 0;
  for (std::size_t limit = 0; limit < 6000; limit += 40) {
    const reloco::measured_allocator memory("text_map", reloco::default_allocator(), limit);
    {
      text_map<int> m(memory.ref());
      std::map<std::string, int> model;
      for (const std::string &k : list) {
        if (const auto r = m.try_insert(view(k), 1); r) {
          model.emplace(k, 1);
        } else {
          EXPECT_EQ(r.error(), error::allocation_failed);
          ++failures;
        }
        ASSERT_EQ(keys(m), keys_of(model, "", ""));
      }
    }
    EXPECT_EQ(memory.stats().live, 0U);
  }
  EXPECT_GT(failures, 0U);
}

TEST(TextMap, EraseIf) {
  reloco::text_map<int> m(reloco::default_allocator());
  for (int i = 0; i < 1000; ++i) {
    const std::string key = std::to_string(i);
    ASSERT_TRUE(m.try_insert(reloco::string_view(key.data(), key.size()), i));
  }
  EXPECT_EQ(m.erase_if([](reloco::string_view key, const int &v) noexcept { return key.size() == 2 || v % 3 == 0; }),
            394U);
  EXPECT_EQ(m.size(), 606U);
  for (const auto e : m) {
    EXPECT_TRUE(e.key.size() != 2 && e.value % 3 != 0);
  }
  EXPECT_EQ(m.erase_if([](reloco::string_view, const int &) noexcept { return true; }), 606U);
  EXPECT_TRUE(m.empty());
  ASSERT_TRUE(m.try_insert("1", 1));
  EXPECT_TRUE(m.contains("1"));
}

} // namespace
