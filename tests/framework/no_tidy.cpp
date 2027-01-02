// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file no_tidy.cpp
 * @brief Code that compiles and that reloco-tidy has to report, see TIDY of reloco_test_must_not_compile in
 * cmake/RelocoTest.cmake.
 */

#include <reloco/span.hpp>
#include <reloco/test_compile.hpp>
#include <reloco/vector.hpp>

int first_after_growing(reloco::vector<int> &v) noexcept {
  const reloco::span<const int> all(v);
#if RELOCO_CASE(grows_what_is_borrowed) // error: while it is borrowed
  (void)v.try_push_back(1);
#endif
  return all[0];
}
