// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// csv.hpp and ini.hpp.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/csv.hpp>
#include <reloco/ini.hpp>

#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::string_view;
std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
using table = std::vector<std::vector<std::string>>;

table read(string_view text, reloco::csv_options options = {}) {
  table out;
  std::vector<std::string> cells;
  reloco::csv_reader r(text, options);
  for (;;) {
    const auto row = r.next();
    if (!row) {
      EXPECT_EQ(row.error(), error::bad_message);
      out.push_back({"bad at " + std::to_string(r.line())});
      return out;
    }
    if (!row->has_value()) {
      return out;
    }
    cells.clear();
    auto fields = (*row)->fields();
    while (const auto f = fields.next()) {
      reloco::array<char, 64> room{};
      const auto t = f->text(room.as_span());
      EXPECT_TRUE(t);
      cells.push_back(t ? str(*t) : "");
    }
    EXPECT_EQ((*row)->size(), cells.size());
    out.push_back(cells);
  }
}

TEST(Csv, Rows) {
  EXPECT_EQ(read("a,b\r\n1,2\r\n"), (table{{"a", "b"}, {"1", "2"}}));
  EXPECT_EQ(read("a,b\n1,2"), (table{{"a", "b"}, {"1", "2"}}));
  EXPECT_EQ(read("a\r1\r"), (table{{"a"}, {"1"}}));
  EXPECT_EQ(read("\xEF\xBB\xBF"
                 "a,\n,\n\n\r\n b , c\n"),
            (table{{"a", ""}, {"", ""}, {" b ", " c"}}));
  EXPECT_EQ(read(""), table{});
  EXPECT_EQ(read("\n\n"), table{});
  EXPECT_EQ(read("1;2,5\t", {';'}), (table{{"1", "2,5\t"}}));
}

TEST(Csv, Quotes) {
  EXPECT_EQ(read("\"a,b\",\"x\ny\",\"\"\n\"\"\"\",\"say \"\"hi\"\"\"\n"),
            (table{{"a,b", "x\ny", ""}, {"\"", "say \"hi\""}}));
  EXPECT_EQ(read("\"a\""), (table{{"a"}}));
  EXPECT_EQ(read("a\n\"x\ny\r\nz\"\nb\"c\n"), (table{{"a"}, {"x\ny\r\nz"}, {"bad at 5"}}));
  EXPECT_EQ(read("a,\"b"), (table{{"bad at 1"}}));
  EXPECT_EQ(read("\"a\"b"), (table{{"bad at 1"}}));
  EXPECT_EQ(read("\"a\"\"\n\n"), (table{{"bad at 1"}}));
}

TEST(Csv, FieldsOfARow) {
  reloco::csv_reader r("x,\"a\"\"b\",");
  const auto row = r.next();
  ASSERT_TRUE(row && row->has_value());
  const auto f = (*row)->at(1);
  ASSERT_TRUE(f.has_value());
  EXPECT_TRUE(f->quoted());
  EXPECT_EQ(f->raw(), "a\"\"b");
  reloco::array<char, 2> small{};
  EXPECT_EQ(f->text(small.as_span()).error(), error::capacity_exceeded);
  EXPECT_FALSE((*row)->at(0)->quoted());
  EXPECT_EQ((*row)->at(2)->raw(), "");
  EXPECT_FALSE((*row)->at(3).has_value());
  EXPECT_FALSE((*row)->at(9).has_value());
}

std::vector<std::string> entries(string_view text, reloco::ini_options options = {}) {
  std::vector<std::string> out;
  reloco::ini_reader r(text, options);
  for (;;) {
    const auto e = r.next();
    if (!e) {
      out.push_back("bad at " + std::to_string(r.line()));
      continue;
    }
    if (!e->has_value()) {
      return out;
    }
    out.push_back(str((*e)->section) + "/" + str((*e)->key) + ((*e)->has_value ? "=" + str((*e)->value) : ""));
  }
}

TEST(Ini, Entries) {
  EXPECT_EQ(entries("a=1\r\n; no\n # no\n[ s 1 ]\n b c = \" x \" \nd=\n[t]\ne=a=b;c\ne = \"\nf=\"\""),
            (std::vector<std::string>{"/a=1", "s 1/b c= x ", "s 1/d=", "t/e=a=b;c", "t/e=\"", "t/f="}));
  EXPECT_EQ(entries("a\n[b\n=1\nc=2"), (std::vector<std::string>{"bad at 1", "bad at 2", "bad at 3", "/c=2"}));
  EXPECT_EQ(entries("a\n[s]\nb c", {true}), (std::vector<std::string>{"/a", "s/b c"}));
  EXPECT_TRUE(entries("").empty());
}

TEST(Ini, Find) {
  constexpr string_view text = "x=0\n[a]\nx=1\n[b]\nx=2\n[a]\nx=3\n";
  const auto found = [text](string_view section, string_view key) {
    const auto v = reloco::ini_find(text, section, key);
    return v ? str(*v) : std::string("none");
  };
  EXPECT_EQ(found("a", "x"), "3");
  EXPECT_EQ(found("", "x"), "0");
  EXPECT_EQ(found("b", "x"), "2");
  EXPECT_EQ(reloco::ini_find(text, "b", "X").error(), error::not_found);
  EXPECT_EQ(reloco::ini_find("x=1\ny", "", "x").error(), error::bad_message);
}

} // namespace
