// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file twin_2.cpp
 * @brief One of two tests with the same name in two files, which the runner has to notice.
 */

#include <reloco/test.hpp>

RELOCO_TEST(twins, same) { RELOCO_CHECK_EQ(2, 2); }
