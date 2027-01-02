// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_short_names.hpp
 * @brief The checks of test.hpp without `RELOCO_` in front: `CHECK_EQ(a, b)`, `REQUIRE_OK(r)`.
 *
 * For a file with tests in which nothing else has these names, never for a header. Each one is another name for the
 * whole macro, so a failure prints the arguments as they are in the source.
 */

#pragma once

#include "test.hpp"

#define CHECK RELOCO_CHECK
#define CHECK_EQ RELOCO_CHECK_EQ
#define CHECK_NE RELOCO_CHECK_NE
#define CHECK_LT RELOCO_CHECK_LT
#define CHECK_LE RELOCO_CHECK_LE
#define CHECK_GT RELOCO_CHECK_GT
#define CHECK_GE RELOCO_CHECK_GE
#define CHECK_OK RELOCO_CHECK_OK
#define CHECK_ERROR RELOCO_CHECK_ERROR
#define CHECK_RANGE_EQ RELOCO_CHECK_RANGE_EQ

#define REQUIRE RELOCO_REQUIRE
#define REQUIRE_EQ RELOCO_REQUIRE_EQ
#define REQUIRE_NE RELOCO_REQUIRE_NE
#define REQUIRE_LT RELOCO_REQUIRE_LT
#define REQUIRE_LE RELOCO_REQUIRE_LE
#define REQUIRE_GT RELOCO_REQUIRE_GT
#define REQUIRE_GE RELOCO_REQUIRE_GE
#define REQUIRE_OK RELOCO_REQUIRE_OK
#define REQUIRE_ERROR RELOCO_REQUIRE_ERROR
#define REQUIRE_VALUE RELOCO_REQUIRE_VALUE
