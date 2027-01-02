// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_short.cpp
 * @brief The short names of reloco/test_short_names.hpp are those of test.hpp.
 */

#include <reloco/optional.hpp>
#include <reloco/test_short_names.hpp>

RELOCO_TEST(short_names, are_the_checks) {
  CHECK(true);
  CHECK_EQ(1, 1);
  CHECK_NE(1, 2);
  CHECK_LT(1, 2);
  CHECK_LE(1, 1);
  CHECK_GT(2, 1);
  CHECK_GE(2, 2);
  CHECK_OK(reloco::optional<int>(1));
  CHECK_ERROR(reloco::result<int>(reloco::unexpected(reloco::error::io_error)), reloco::error::io_error);
  CHECK_RANGE_EQ(reloco::string_view("ab"), reloco::string_view("ab"));
}

RELOCO_TEST(short_names, are_the_requirements) {
  REQUIRE(true);
  REQUIRE_EQ(1, 1);
  REQUIRE_NE(1, 2);
  REQUIRE_LT(1, 2);
  REQUIRE_LE(1, 1);
  REQUIRE_GT(2, 1);
  REQUIRE_GE(2, 2);
  REQUIRE_OK(reloco::optional<int>(1));
  REQUIRE_ERROR(reloco::result<int>(reloco::unexpected(reloco::error::io_error)), reloco::error::io_error);
  REQUIRE_VALUE(const int one, reloco::optional<int>(1));
  CHECK_EQ(one, 1);
}
