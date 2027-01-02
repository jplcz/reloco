// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file samples_compile.cpp
 * @brief Cases for reloco_test_must_not_compile that fail on purpose: CMakeLists.txt says what their tests have to say.
 */

#include <reloco/test_compile.hpp>

int main() {
#if RELOCO_CASE(is_right) // error: anything
  return 0;
#elif RELOCO_CASE(says_something_else) // error: seven dwarfs | this is not it
  return "seven dwarfs";
#elif RELOCO_CASE(one_of_two)          // error: another compiler | a_name_that_is_not_there
  return a_name_that_is_not_there;
#endif
}
