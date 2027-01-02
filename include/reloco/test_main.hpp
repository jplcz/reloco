// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file test_main.hpp
 * @brief A program of tests: `RELOCO_TEST_MAIN()` in one of its files is its `main`.
 *
 * @code
 * my_tests                                       all tests
 * my_tests --list                                only their names
 * my_tests --only "vector.*" --except "*.slow_*"  some of them
 * my_tests --part 2/8                            the second of eight parts, to run them at the same time
 * my_tests --repeat 100 --shuffle --seed 42
 * @endcode
 *
 * It gives 0 if all is well, 1 after a failure, and 2 if nothing ran or the command line is wrong. With CMake,
 * `reloco_discover_tests(my_tests)` makes a CTest of each test (docs/testing.md).
 */

#include "detail/compat.hpp"

#if RELOCO_HAS_STDIO

#include "allocator.hpp"
#include "command_line.hpp"
#include "default_allocator.hpp"
#include "lifetime.hpp"
#include "test_runner.hpp"

namespace reloco::test {

/** @brief Does what the command line says, with the standard output, and returns what `main` should. Memory for the
 * tests comes from @p memory. */
[[nodiscard]] RELOCO_EXPORT RELOCO_API int run_program(const command_line &line, allocator_ref memory) noexcept;

/** @brief The same with the output and the memory of @p defaults, and what else is set there, unless the command line
 * says otherwise. The output has to print each line at once, as a test may end the program. */
[[nodiscard]] RELOCO_EXPORT RELOCO_API int run_program(const command_line &line, const run_options &defaults) noexcept;

} // namespace reloco::test

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "test_main.ipp"
#endif

/** @brief The `main` of a program of tests. Its memory is that of `reloco::default_allocator()`. */
#define RELOCO_TEST_MAIN()                                                                                             \
  int main(int argc, char **argv) {                                                                                    \
    RELOCO_UNSAFE("the arguments of main") {                                                                           \
      return ::reloco::test::run_program(::reloco::command_line(argc, argv), ::reloco::default_allocator());           \
    }                                                                                                                  \
  }                                                                                                                    \
  static_assert(true, "a semicolon follows")

#endif
