// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/command_line.hpp>
#include <reloco/lifetime.hpp>

#include <cstdint>

namespace {

using reloco::command_line;
using reloco::error;
using reloco::string_view;

// A command line as main would get it; the strings are literals, so they last as long as the program.
template <std::size_t N> command_line make(reloco::array<char *, N> &argv) {
  command_line out;
  RELOCO_UNSAFE("argv holds N literals that outlive every use") { out = command_line(static_cast<int>(N), argv.data()); }
  return out;
}

char *word(const char *s RELOCO_LIFETIMEBOUND) {
  RELOCO_UNSAFE("tests only read these literals") { return const_cast<char *>(s); }
}

TEST(CommandLine, AnEmptyOneHasNoWords) {
  const command_line c;
  EXPECT_TRUE(c.empty());
  EXPECT_EQ(c.program(), string_view());
  EXPECT_FALSE(c.at(0));
  EXPECT_FALSE(c.has("--x"));
  EXPECT_FALSE(c.positional(0));
}

TEST(CommandLine, WordsAreViewedInOrder) {
  reloco::array<char *, 3> argv{{word("prog"), word("a"), word("b")}};
  const command_line c = make(argv);
  ASSERT_EQ(c.size(), 3U);
  EXPECT_EQ(c.program(), "prog");
  EXPECT_EQ(c[1], "a");
  EXPECT_EQ(*c.at(2), "b");
  EXPECT_FALSE(c.at(3));
}

TEST(CommandLine, IteratesFromEitherEnd) {
  reloco::array<char *, 3> argv{{word("prog"), word("a"), word("b")}};
  const command_line c = make(argv);
  std::size_t n = 0;
  for (const string_view w : c) {
    EXPECT_EQ(w, c[n]);
    ++n;
  }
  EXPECT_EQ(n, 3U);
  auto last = c.end();
  --last;
  EXPECT_EQ(*last, "b");
}

TEST(CommandLine, FlagsAndTheirValues) {
  reloco::array<char *, 6> argv{{word("prog"), word("--verbose"), word("--rows"), word("12"), word("--cols=80"),
                                 word("--name")}};
  const command_line c = make(argv);
  EXPECT_TRUE(c.has("--verbose"));
  EXPECT_FALSE(c.has("--quiet"));
  EXPECT_EQ(*c.value_of("--rows"), "12");
  EXPECT_EQ(*c.value_of("--cols"), "80");
  EXPECT_FALSE(c.value_of("--name")); // the last word: no value after it
  EXPECT_FALSE(c.value_of("--col"));  // not a prefix match
  EXPECT_EQ(c.integer_of<int>("--rows").value(), 12);
  EXPECT_EQ(c.integer_of<int>("--cols").value(), 80);
  EXPECT_EQ(c.integer_of<int>("--missing").error(), error::not_found);
}

TEST(CommandLine, PositionalWordsSkipFlagsAndTheirValues) {
  reloco::array<char *, 7> argv{{word("prog"), word("--rows"), word("12"), word("dev"), word("-v"), word("--"),
                                 word("--literal")}};
  const command_line c = make(argv);
  EXPECT_EQ(*c.positional(0, {"--rows"}), "dev");
  EXPECT_EQ(*c.positional(1, {"--rows"}), "--literal"); // after `--` flags are words
  EXPECT_FALSE(c.positional(2, {"--rows"}));
  EXPECT_EQ(*c.positional(0), "12"); // not told that --rows takes a value
  EXPECT_FALSE(c.has("--literal"));
}

TEST(CommandLine, IntegersAreChecked) {
  EXPECT_EQ(command_line::parse_integer<std::int8_t>("127").value(), 127);
  EXPECT_EQ(command_line::parse_integer<std::int8_t>("-128").value(), -128);
  EXPECT_EQ(command_line::parse_integer<std::int8_t>("128").error(), error::out_of_range);
  EXPECT_EQ(command_line::parse_integer<std::int8_t>("-129").error(), error::out_of_range);
  EXPECT_EQ(command_line::parse_integer<std::uint8_t>("255").value(), 255);
  EXPECT_EQ(command_line::parse_integer<std::uint8_t>("256").error(), error::out_of_range);
  EXPECT_EQ(command_line::parse_integer<std::uint8_t>("-1").error(), error::invalid_argument);
  EXPECT_EQ(command_line::parse_integer<int>("").error(), error::invalid_argument);
  EXPECT_EQ(command_line::parse_integer<int>("-").error(), error::invalid_argument);
  EXPECT_EQ(command_line::parse_integer<int>("1x").error(), error::invalid_argument);
  EXPECT_EQ(command_line::parse_integer<std::int64_t>("-9223372036854775808").value(), INT64_MIN);
  EXPECT_EQ(command_line::parse_integer<std::uint64_t>("18446744073709551615").value(), UINT64_MAX);
  EXPECT_EQ(command_line::parse_integer<std::uint64_t>("18446744073709551616").error(), error::out_of_range);
}

} // namespace
