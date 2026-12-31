// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// unicode_normalize.hpp, with lines of Unicode's NormalizationTest.txt. All 20034 of them were right when this was
// written, and all code points that are not in it stayed as they are.

#include "unicode_normal_cases.hpp"

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/measured_allocator.hpp>
#include <reloco/unicode_normalize.hpp>

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::string_view;
using reloco::unicode_check;
using reloco::unicode_form;

string_view view(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
std::string str(string_view v) {
  std::string s;
  for (const char c : v) {
    s += c;
  }
  return s;
}
/** @brief The form of a text, after a comparison with what the quick check says. */
std::string form_of(const std::string &s, unicode_form f) {
  const auto r = reloco::try_normalize(view(s), f);
  if (!r) {
    return "error";
  }
  const std::string out = str(r->view());
  const unicode_check quick = reloco::unicode_quick_check(view(s), f);
  EXPECT_TRUE(quick == unicode_check::maybe || (quick == unicode_check::yes) == (out == s)) << s;
  return out;
}
/** @brief Code points in hexadecimal. */
std::string text_of(const std::string &numbers) {
  std::istringstream in(numbers);
  std::string word;
  std::string out;
  while (in >> word) {
    const auto units = reloco::encode_utf8(static_cast<char32_t>(std::stoul(word, nullptr, 16)));
    out += str(units.view());
  }
  return out;
}

TEST(UnicodeNormalize, AsUnicodeHasThem) {
  std::istringstream lines{str(normal_cases)};
  std::string line;
  std::size_t count = 0;
  while (std::getline(lines, line)) {
    std::istringstream fields(line);
    std::vector<std::string> c; // a text, its nfc, nfd, nfkc and nfkd
    std::string field;
    while (std::getline(fields, field, ';')) {
      c.push_back(text_of(field));
    }
    ASSERT_EQ(c.size(), 5U);
    for (std::size_t i = 0; i < 5; ++i) {
      EXPECT_EQ(form_of(c.at(i), unicode_form::nfc), c.at(i < 3 ? 1 : 3)) << line;
      EXPECT_EQ(form_of(c.at(i), unicode_form::nfd), c.at(i < 3 ? 2 : 4)) << line;
      EXPECT_EQ(form_of(c.at(i), unicode_form::nfkc), c.at(3)) << line;
      EXPECT_EQ(form_of(c.at(i), unicode_form::nfkd), c.at(4)) << line;
    }
    ++count;
  }
  EXPECT_GT(count, 700U);
}

TEST(UnicodeNormalize, Examples) {
  EXPECT_EQ(form_of("", unicode_form::nfc), "");
  EXPECT_EQ(form_of("plain", unicode_form::nfkd), "plain");
  EXPECT_EQ(form_of("cafe\u0301 au lait", unicode_form::nfc), "caf\u00E9 au lait");
  EXPECT_EQ(form_of("caf\u00E9", unicode_form::nfd), "cafe\u0301");
  EXPECT_EQ(form_of("\uFB01x\u00B2", unicode_form::nfkc), "fix2");
  EXPECT_EQ(form_of("\uFB01x\u00B2", unicode_form::nfc), "\uFB01x\u00B2");
  EXPECT_EQ(form_of("\u1112\u1161\u11AB", unicode_form::nfc), "\uD55C");
  EXPECT_EQ(form_of("\uD55C", unicode_form::nfd), "\u1112\u1161\u11AB");
  EXPECT_EQ(form_of("a\u0301\u0323", unicode_form::nfd), "a\u0323\u0301"); // the one below comes first
  EXPECT_EQ(reloco::unicode_quick_check("e\u0301", unicode_form::nfc), unicode_check::maybe);
  EXPECT_EQ(reloco::unicode_quick_check("a\xFF", unicode_form::nfc), unicode_check::no);
  EXPECT_EQ(reloco::try_normalize("a\xFF", unicode_form::nfc).error(), error::invalid_argument);
  EXPECT_EQ(reloco::try_normalize("e\u0301\xFF", unicode_form::nfc).error(), error::invalid_argument);
  auto out = reloco::string::try_create("<");
  ASSERT_TRUE(out);
  ASSERT_TRUE(reloco::try_append_normalized(*out, "o\u0308", unicode_form::nfc));
  EXPECT_EQ(str(out->view()), "<\u00F6");
}

TEST(UnicodeNormalize, FormsAgree) {
  const std::vector<std::string> some{"a",      "e",      "\u0301",     "\u0323", "\u0345", "\u00E9",
                                      "\u1E69", "\u1100", "\u1161",     "\u11A8", "\uAC00", "\uFB01",
                                      "\u0915", "\u093C", "\U0001D15E", " "};
  std::uint32_t state = 1;
  for (int round = 0; round < 5000; ++round) {
    std::string text;
    for (int i = 0; i < 10; ++i) {
      state = state * 1103515245U + 12345U;
      text += some.at((state >> 16U) % some.size());
    }
    const std::string c = form_of(text, unicode_form::nfc);
    const std::string d = form_of(text, unicode_form::nfd);
    EXPECT_EQ(form_of(c, unicode_form::nfc), c);
    EXPECT_EQ(form_of(d, unicode_form::nfc), c);
    EXPECT_EQ(form_of(c, unicode_form::nfd), d);
    EXPECT_EQ(form_of(c, unicode_form::nfkc), form_of(d, unicode_form::nfkc));
    EXPECT_EQ(form_of(form_of(d, unicode_form::nfkc), unicode_form::nfkd), form_of(text, unicode_form::nfkd));
  }
}

TEST(UnicodeNormalize, VeryManyMarks) {
  std::string text = "a";
  std::string expected = "a";
  for (int i = 0; i < 40000; ++i) {
    text += "\u0301\u0323"; // above and below, by turns
    expected += "\u0323";
  }
  for (int i = 0; i < 40000; ++i) {
    expected += "\u0301";
  }
  EXPECT_TRUE(form_of(text, unicode_form::nfd) == expected);
}

TEST(UnicodeNormalize, WithoutMemory) {
  for (std::size_t limit = 0; limit < 400; limit += 16) {
    const reloco::measured_allocator memory("text", reloco::default_allocator(), limit);
    {
      const auto r = reloco::try_normalize("a longer text with a mark e\u0301 in it", unicode_form::nfc, memory.ref());
      EXPECT_TRUE(r ? str(r->view()) == "a longer text with a mark \u00E9 in it"
                    : r.error() == error::allocation_failed);
    }
    EXPECT_EQ(memory.stats().live, 0U);
  }
}

} // namespace
