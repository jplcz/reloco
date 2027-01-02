// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file samples.cpp
 * @brief Tests that fail on purpose, one for each way to do so. check_samples.cmake compares all they print with
 * samples.txt, also the numbers of the lines: a change here needs `--update`, see there.
 */

#include <reloco/array.hpp>
#include <reloco/optional.hpp>
#include <reloco/test.hpp>
#include <reloco/vector.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace {

using reloco::error;

enum class colour : unsigned char { red, green };

/** Has no text of its own. */
struct secret {
  std::int64_t number;
  std::int64_t more;
  friend bool operator==(const secret &a, const secret &b) noexcept { return a.number == b.number; }
};
/** Has one, see below. */
struct named {
  int number;
  friend bool operator==(const named &a, const named &b) noexcept { return a.number == b.number; }
};

reloco::result<int> late() noexcept { return reloco::unexpected(error::timed_out); }
reloco::result<int> three() noexcept { return 3; }

} // namespace

template <> struct reloco::test::show<named> {
  static void write(const output &out, const named &value) noexcept {
    out.text("number ");
    out.number(static_cast<std::int64_t>(value.number));
  }
};

RELOCO_TEST(numbers, all_comparisons) {
  RELOCO_CHECK_EQ(1, 2);
  RELOCO_CHECK_NE(3U, 3);
  RELOCO_CHECK_LT(3, -1);
  RELOCO_CHECK_LT(4U, -1);
  RELOCO_CHECK_LE(5, 4);
  RELOCO_CHECK_GT(-1, 4294967295U);
  RELOCO_CHECK_GE(6, 7);
  RELOCO_CHECK_EQ(std::int64_t{-9223372036854775807} - 1, 18446744073709551615U);
}

RELOCO_TEST(values, as_text) {
  RELOCO_CHECK_EQ(true, false);
  RELOCO_CHECK_EQ('a', '\n');
  RELOCO_CHECK_EQ(colour::red, colour::green);
  RELOCO_CHECK_EQ((secret{1, 2}), (secret{2, 2}));
  RELOCO_CHECK_EQ(named{1}, named{2});
  RELOCO_CHECK_EQ(error::io_error, error::timed_out);
  RELOCO_CHECK_EQ(reloco::optional<int>(), reloco::optional<int>(4));
  RELOCO_CHECK_EQ(std::byte{7}, std::byte{255});
  RELOCO_CHECK_EQ(std::pair(1, 'x'), std::pair(2, 'x'));
  RELOCO_CHECK_EQ(static_cast<const int *>(nullptr), nullptr, "is right, so this is not printed");
}

RELOCO_TEST(texts, short_and_long) {
  RELOCO_CHECK_EQ("a\tb\x01", "a\"c\\");
  RELOCO_CHECK_EQ("one\ntwo\nthree\nfour\n", "one\nthree\nfour\nfive");
  RELOCO_CHECK_EQ("one, two", "one, 2"); // a comma in a text ends no argument
  RELOCO_CHECK_EQ("\", one", "\", 1");   // nor does one behind a quote in it
  RELOCO_CHECK_LT("b", "a");
}

RELOCO_TEST(ranges, the_first_difference) {
  const reloco::array<int, 3> a{{1, 2, 3}};
  const reloco::array<int, 2> b{{1, 2}};
  const reloco::array<int, 2> c{{1, 9}};
  RELOCO_CHECK_RANGE_EQ(a, b);
  RELOCO_CHECK_RANGE_EQ(b, a);
  RELOCO_CHECK_RANGE_EQ(b, c);
  reloco::vector<int> many(t.allocator());
  RELOCO_REQUIRE_OK(many.try_resize(40));
  RELOCO_CHECK_EQ(many, b);
}

RELOCO_TEST(results, which_error) {
  RELOCO_CHECK(late());
  RELOCO_CHECK_OK(late(), "the clock says", 12, '!');
  RELOCO_CHECK_OK(reloco::optional<int>());
  RELOCO_CHECK_ERROR(late(), error::bad_message);
  RELOCO_CHECK_ERROR(three(), error::bad_message);
  RELOCO_CHECK_ERROR(late(), error::timed_out);
}

RELOCO_TEST(requirements, end_the_test) {
  RELOCO_REQUIRE_VALUE(const int three_of_them, three());
  RELOCO_CHECK_EQ(three_of_them, 4);
  RELOCO_REQUIRE_VALUE(const int never, late());
  RELOCO_CHECK_EQ(never, 1, "nobody gets here");
}

RELOCO_TEST(requirements, by_a_condition) {
  const bool sunny = false;
  RELOCO_REQUIRE(sunny, "and it rains");
  RELOCO_CHECK(false, "nobody gets here");
}

RELOCO_TEST(requirements, by_a_word) { RELOCO_FAIL("the case", 7, "cannot happen"); }

RELOCO_TEST_RESULT(results, an_error_is_returned) {
  RELOCO_ASSIGN_OR_RETURN(const int ok, three());
  RELOCO_CHECK_EQ(ok, 3);
  RELOCO_ASSIGN_OR_RETURN(const int bad, late());
  RELOCO_CHECK_EQ(bad, 3, "nobody gets here");
  return {};
}

RELOCO_TEST(memory, is_not_freed) {
  // The block stays reachable, so the sanitizers have nothing to say.
  RELOCO_UNSAFE("a block is kept on purpose; it is in use until the program ends") {
    static std::atomic<void *> kept{nullptr};
    const auto block = t.allocator().allocate(10, 1);
    RELOCO_REQUIRE(block);
    kept.store(block->ptr);
    RELOCO_CHECK_NE(kept.load(), nullptr);
  }
}

RELOCO_TEST(skips, this_one) { t.skip("needs the moon"); }

RELOCO_TEST(good, passes) { RELOCO_CHECK_EQ(1, 1); }

RELOCO_TEST(crash, an_assertion) {
  const reloco::vector<int> none(t.allocator());
  RELOCO_CHECK_EQ(none[3], 0);
}
