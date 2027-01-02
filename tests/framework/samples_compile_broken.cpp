// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file samples_compile_broken.cpp
 * @brief A file for reloco_test_must_not_compile that is wrong without any case, which its first test has to find.
 */

#include <reloco/test_compile.hpp>

int main() {
#if RELOCO_CASE(one) // error: a_name_that_is_not_there
#endif
  return a_name_that_is_not_there;
}
