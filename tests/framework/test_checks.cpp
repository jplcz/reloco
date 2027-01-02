// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_checks.cpp
 * @brief Checks that hold, written with reloco/test.hpp itself. Those that fail are in samples.cpp.
 */

#include <reloco/array.hpp>
#include <reloco/command_line.hpp>
#include <reloco/optional.hpp>
#include <reloco/scope.hpp>
#include <reloco/string.hpp>
#include <reloco/test.hpp>
#include <reloco/test_main.hpp>
#include <reloco/vector.hpp>

#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

namespace {

/** Helps several tests. */
void fill(const reloco::test::context &t, reloco::vector<int> &v, int count) noexcept {
  for (int i = 0; i < count; ++i) {
    RELOCO_REQUIRE_OK(v.try_push_back(i));
  }
}

/** Counts how often it is read. */
struct reader {
  int &reads;
  int operator()() noexcept { return ++reads; }
};

/** A type that only `bag_printer` knows, and the printer. */
struct bag {};
struct bag_printer : reloco::test::basic_printer<bag_printer> {
  template <typename T> static void print(const reloco::test::output &out, const T &value) noexcept {
    if constexpr (std::is_same_v<T, bag>) {
      out.text("a bag");
    } else {
      basic_printer<bag_printer>::print(out, value);
    }
  }
};

} // namespace

/** What is inside of a value comes back to the printer that was asked. */
RELOCO_TEST(printers, print_what_is_inside) {
  reloco::string said(t.allocator());
  auto keep = [&said, &t](reloco::string_view s) noexcept { RELOCO_CHECK_OK(said.try_append(s)); };
  const reloco::test::output out(keep);
  using inside = std::pair<reloco::optional<bag>, reloco::result<bag>>;
  bag_printer::print(out, reloco::array<inside, 1>{{inside(bag(), bag())}});
  out.text(" and ");
  reloco::test::plain_printer::print(out, reloco::optional<bag>(bag()));
  RELOCO_CHECK_EQ(said, "[(a bag, a bag)] and (1 bytes)");
}

/** All that a program of tests says goes to the output that it was given. */
RELOCO_TEST(program, writes_where_it_is_told) {
  reloco::string said(t.allocator());
  auto keep = [&said, &t](reloco::string_view s) noexcept { RELOCO_CHECK_OK(said.try_append(s)); };
  reloco::array<char, 6> name{{'t', 'e', 's', 't', 's', '\0'}};
  reloco::array<char, 9> part{{'-', '-', 'p', 'a', 'r', 't', '=', '3', '\0'}};
  reloco::array<char *, 2> words{{name.data(), part.data()}};
  reloco::command_line line;
  RELOCO_UNSAFE("the words end with a zero, and are there longer than the line") {
    line = reloco::command_line(2, words.data());
  }
  RELOCO_CHECK_EQ(reloco::test::run_program(line, reloco::test::run_options(keep, t.allocator())), 2);
  RELOCO_CHECK_EQ(said, "--part needs two numbers such as 2/8\n");
}

RELOCO_TEST(numbers, are_compared_by_value) {
  constexpr auto most = std::numeric_limits<std::uint64_t>::max();
  constexpr auto least = std::numeric_limits<std::int64_t>::min();
  RELOCO_CHECK_NE(-1, most);
  RELOCO_CHECK_NE(-1, std::uint32_t{0xFFFFFFFFU});
  RELOCO_CHECK_LT(-1, 0U);
  RELOCO_CHECK_LT(least, most);
  RELOCO_CHECK_GT(most, least);
  RELOCO_CHECK_GT(0U, -1);
  RELOCO_CHECK_LE(-1, 0U);
  RELOCO_CHECK_LE(0U, 0);
  RELOCO_CHECK_GE(0U, -1);
  RELOCO_CHECK_EQ(std::int8_t{5}, std::uint64_t{5});
  RELOCO_CHECK_EQ('a', 97);
}

RELOCO_TEST(texts, are_compared_by_their_characters) {
  const reloco::array<char, 3> room{{'a', 'b', 'c'}};
  const reloco::string_view view(room.as_span());
  RELOCO_CHECK_EQ(view, "abc");
  RELOCO_CHECK_EQ("abc", view);
  RELOCO_CHECK_NE(view, "abd");
  RELOCO_CHECK_LT("ab", view);
  RELOCO_REQUIRE_VALUE(const reloco::string owned, reloco::string::try_allocate(t.allocator(), view));
  RELOCO_CHECK_EQ(owned, view);
  RELOCO_CHECK_EQ(owned, "abc");
}

RELOCO_TEST(ranges, of_other_types_can_be_equal) {
  reloco::vector<int> v(t.allocator());
  fill(t, v, 3);
  const reloco::array<std::uint64_t, 3> same{{0, 1, 2}};
  RELOCO_CHECK_RANGE_EQ(v, same);
  RELOCO_CHECK_EQ(v, same);
  RELOCO_CHECK_EQ(v, v);
  const reloco::array<std::uint64_t, 2> shorter{{0, 1}};
  RELOCO_CHECK_NE(v, shorter);
  RELOCO_CHECK_NE(shorter, v);
}

RELOCO_TEST(checks, calculate_each_argument_once) {
  int reads = 0;
  reader read{reads};
  RELOCO_CHECK_EQ(read(), 1);
  RELOCO_CHECK(read() == 2);
  RELOCO_REQUIRE_EQ(read(), 3);
  RELOCO_CHECK_EQ(reads, 3);
}

RELOCO_TEST(checks, give_a_bool) {
  RELOCO_CHECK(RELOCO_CHECK_EQ(1, 1));
  RELOCO_CHECK(RELOCO_CHECK_OK(reloco::result<void>()));
}

RELOCO_TEST(requirements, move_the_value_out) {
  RELOCO_REQUIRE_VALUE(auto three, reloco::result<int>(3));
  RELOCO_CHECK_EQ(three, 3);
  RELOCO_REQUIRE_VALUE(auto four, reloco::optional<int>(4));
  RELOCO_CHECK_EQ(four, 4);
  int place = 5;
  RELOCO_REQUIRE_VALUE(int &here, reloco::result<int &>(place));
  here = 6;
  RELOCO_CHECK_EQ(place, 6);
}

RELOCO_TEST_RESULT(requirements, pass_errors_on) {
  reloco::vector<int> v(t.allocator());
  RELOCO_RETURN_IF_ERROR(v.try_push_back(1));
  RELOCO_ASSIGN_OR_RETURN(const int &first, v.try_at(0));
  RELOCO_CHECK_EQ(first, 1);
  return {};
}

RELOCO_TEST(memory, is_counted) {
  {
    reloco::vector<int> v(t.allocator());
    fill(t, v, 100);
    RELOCO_CHECK_GT(t.memory().blocks, 0);
    RELOCO_CHECK_GE(t.memory().live, 400);
  }
  RELOCO_CHECK_EQ(t.memory().blocks, 0);
}

RELOCO_TEST(threads, share_the_test) {
  const auto done = reloco::scope([&t](reloco::thread_scope &threads) noexcept {
    for (int i = 0; i < 4; ++i) {
      auto started = threads.spawn([&t]() noexcept {
        reloco::vector<int> v(t.allocator());
        fill(t, v, 1000);
        for (int k = 0; k < 1000; ++k) {
          RELOCO_CHECK_EQ(v[static_cast<std::size_t>(k)], k);
        }
      });
      RELOCO_CHECK_OK(started);
    }
  });
  RELOCO_CHECK_OK(done);
}
