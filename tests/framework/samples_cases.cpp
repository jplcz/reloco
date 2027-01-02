// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file samples_cases.cpp
 * @brief Tests with rows, types and fixtures that fail on purpose, each in another way. See samples.cpp.
 */

#include <reloco/array.hpp>
#include <reloco/string_view.hpp>
#include <reloco/test_cases.hpp>
#include <reloco/vector.hpp>

#include <utility>

namespace {

using reloco::error;
using reloco::result;
using reloco::string_view;

/** Rows with a name. */
struct named_row {
  string_view name;
  int value;
};
constexpr reloco::array<named_row, 3> named_rows{{{"zero", 0}, {"one \"quoted\"", 1}, {"two", 2}}};

/** Rows that print themselves. */
constexpr reloco::array<int, 2> numbers{{7, 8}};

/** Rows of which nothing can be said but their number. */
struct silent_row {
  int value;
};
constexpr reloco::array<silent_row, 1> silent_rows{{{3}}};

const reloco::array<int, 0> no_rows{};

/** Cannot be made. */
struct no_disk {
  static result<no_disk> make(const reloco::test::context &) noexcept { return reloco::unexpected(error::io_error); }
};
/** Says itself why not. */
struct fails_inside {
  explicit fails_inside(const reloco::test::context &t) noexcept { RELOCO_REQUIRE_EQ(1, 2); }
};
struct skips_inside {
  explicit skips_inside(const reloco::test::context &t) noexcept { t.skip("no such device"); }
};
struct five {
  int value{5};
};

} // namespace

RELOCO_TEST_EACH(rows, named, named_rows) { RELOCO_CHECK_EQ(row.value, 0); }

RELOCO_TEST_EACH(rows, plain, numbers) { RELOCO_CHECK_LT(row, 8); }

RELOCO_TEST_EACH(rows, silent, silent_rows) { RELOCO_CHECK_EQ(row.value, 4); }

RELOCO_TEST_EACH(rows, none, no_rows) { RELOCO_CHECK_EQ(row, 0); }

RELOCO_TEST_TYPES(types, with_commas, int, std::pair<int, int>, unsigned char) { RELOCO_CHECK_EQ(sizeof(T), 0); }

RELOCO_TEST_WITH(no_disk, fixtures, cannot_be_made) { RELOCO_CHECK(false, "nobody gets here"); }

RELOCO_TEST_WITH(fails_inside, fixtures, fails_inside) { RELOCO_CHECK(false, "nobody gets here"); }

RELOCO_TEST_WITH(skips_inside, fixtures, skips_inside) { RELOCO_CHECK(false, "nobody gets here"); }

RELOCO_TEST_WITH(five, fixtures, is_seen) { RELOCO_CHECK_EQ(f.value, 6); }

RELOCO_TEST_EVERY_FAULT_EACH(every_row, with_a_fault, numbers) { RELOCO_REQUIRE_OK(t.faults().step("a step")); }

RELOCO_TEST_EACH(crash, of_a_row, numbers) {
  const reloco::vector<int> none(t.allocator());
  RELOCO_CHECK_EQ(row, 7);
  RELOCO_CHECK_EQ(none[0], 0);
}
