// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file no_compile.cpp
 * @brief Code that the compiler has to refuse: mistakes in tests with reloco/test.hpp, and two in code with reloco.
 * Each case is a CTest, see reloco_test_must_not_compile in cmake/RelocoTest.cmake.
 */

#include <reloco/test.hpp>
#include <reloco/test_compile.hpp>
#include <reloco/test_process.hpp>
#include <reloco/unique_ptr.hpp>

#include <utility>

namespace {

/** Something that cannot be compared. */
struct no_equal {
  int value;
};

RELOCO_TEST(no_compile, all) {
  const no_equal a{1};
  RELOCO_CHECK(a.value == 1);
  const auto p = reloco::unique_ptr<int>::try_allocate(t.allocator(), 1);
  RELOCO_CHECK(p);
#if RELOCO_CASE(compares_what_has_no_equal) // error: invalid operands | no match for | binary '=='
  RELOCO_CHECK_EQ(a, a);
#endif
#if RELOCO_CASE(checks_what_is_no_bool) // error: no_equal
  RELOCO_CHECK(a);
#endif
#if RELOCO_CASE(copies_what_has_one_owner) // error: deleted | delete
  const auto q = *p;
#endif
#if RELOCO_CASE(copies_the_context) // error: deleted | delete
  const auto another = t;
#endif
#if RELOCO_CASE(stops_without_a_text) // error: RELOCO_CHECK_STOPS | expected | syntax error | argument
  RELOCO_CHECK_STOPS();
#endif
}

} // namespace
