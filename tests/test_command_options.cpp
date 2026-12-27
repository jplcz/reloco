// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// command_options.hpp

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/command_options.hpp>

#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco::result;
using reloco::string_view;

std::string str(string_view s) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    return std::string(s.begin(), s.end());
  }
}

/** The value of @p r, which has one. */
template <typename T> T get(result<T> r) {
  EXPECT_TRUE(r);
  return std::move(*r);
}

constexpr reloco::array<reloco::command_option, 4> options{{{"--rows", "-r", "N", "How many rows to show\n(24)"},
                                                            {"--verbose", "-v", "", "Say more"},
                                                            {"--output-file", "", "FILE", "Where to"},
                                                            {"--help", "-h", "", "Show this text"}}};

struct given {
  explicit given(std::initializer_list<const char *> all) {
    for (const char *w : all) {
      words.emplace_back(w);
    }
    for (std::string &w : words) {
      pointers.push_back(w.data());
    }
    RELOCO_UNSAFE("words and pointers live as long as this") {
      line = reloco::command_line(static_cast<int>(pointers.size()), pointers.data());
    }
  }
  [[nodiscard]] reloco::command_options options_of() const { return {line, options.as_span()}; }
  std::vector<std::string> words{};
  std::vector<char *> pointers{};
  reloco::command_line line{};
  test_pinned pinned{};
};

TEST(CommandOptionsTest, Looks) {
  const given g{"prog", "-r", "5", "one", "-v", "--output-file=a=b", "-v", "--", "--help", "-x"};
  const auto o = g.options_of();
  EXPECT_FALSE(o.problem().has_value());
  EXPECT_EQ(get(o.integer_of<int>("--rows")), 5);
  EXPECT_EQ(get(o.integer_of<int>("-r")), 5);
  EXPECT_EQ(o.count("--verbose"), 2U);
  EXPECT_EQ(o.value_of("--output-file"), string_view("a=b"));
  EXPECT_FALSE(o.has("--help")); // a word after --
  EXPECT_EQ(o.positional(0), string_view("one"));
  EXPECT_EQ(o.positional(1), string_view("--help"));
  EXPECT_EQ(o.positional(2), string_view("-x"));
  EXPECT_FALSE(o.positional(3).has_value());
  EXPECT_EQ(o.integer_of<int>("--output-file").error(), error::invalid_argument);

  const given none{"prog"};
  EXPECT_EQ(none.options_of().integer_of<int>("--rows").error(), error::not_found);
  const given negative{"prog", "--rows", "-5", "--rows=7"};
  EXPECT_EQ(get(negative.options_of().integer_of<int>("--rows")), -5);
}

TEST(CommandOptionsTest, Mistakes) {
  const auto message = [](std::initializer_list<const char *> words) -> std::string {
    const given g(words);
    const auto wrong = g.options_of().problem();
    return wrong.has_value() ? str(get(wrong->try_message()).view()) : "";
  };
  EXPECT_EQ(message({"p", "--colour"}), "unknown option --colour");
  EXPECT_EQ(message({"p", "-rv"}), "unknown option -rv");
  EXPECT_EQ(message({"p", "--colour=red", "-r"}), "unknown option --colour=red");
  EXPECT_EQ(message({"p", "a", "-r"}), "missing value for -r");
  EXPECT_EQ(message({"p", "--verbose=1"}), "no value expected in --verbose=1");
  EXPECT_EQ(message({"p", "--rows="}), "");
  EXPECT_EQ(message({"p", "-"}), ""); // a word: standard input
  EXPECT_EQ(message({}), "");
}

TEST(CommandOptionsTest, Help) {
  const given g{"/usr/bin/prog"};
  EXPECT_EQ(str(get(g.options_of().try_help("[options] <file>", "Shows a table.")).view()),
            R"(Usage: prog [options] <file>

Shows a table.

Options:
  -r, --rows N            How many rows to show
                          (24)
  -v, --verbose           Say more
      --output-file FILE  Where to
  -h, --help              Show this text
)");
}

TEST(CommandOptionsDeathTest, NotDeclared) {
  const given g{"prog"};
  EXPECT_DEATH((void)g.options_of().has("--other"), "");
}

} // namespace
