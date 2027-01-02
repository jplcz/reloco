// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file test_process.hpp
 * @brief Tests of what ends a program, such as an assertion that fails; and a process for each test.
 *
 * @code
 * RELOCO_TEST(ring, has_an_end) {
 *   reloco::vector<int> v(t.allocator());
 *   RELOCO_CHECK_STOPS("out of bounds", v[3]);
 * }
 * @endcode
 *
 * An assertion does not return. So the program starts itself again, in a process of its own, runs this test as far as
 * this line, and does only there what stops it. That works with threads, too, and on Windows. The program needs
 * `RELOCO_TEST_MAIN()`, or calls `run_program` itself. See docs/testing.md.
 */

#include "detail/compat.hpp"

#if RELOCO_HAS_STDIO

#include "allocator.hpp"
#include "expected.hpp"
#include "function_ref.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "test.hpp"
#include "test_runner.hpp"

#include <cstdint>

/** @brief `1` where a program of tests can start itself again. */
#if defined(_WIN32) || (RELOCO_HAS_POSIX_OS && (defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__)))
#define RELOCO_TEST_HAS_PROCESSES 1
#else
#define RELOCO_TEST_HAS_PROCESSES 0
#endif

namespace reloco::test::detail {

/** @brief What a process said, and how it ended. */
struct RELOCO_OWNER child_end {
  string said;                     ///< To its standard output and for its errors.
  optional<std::int64_t> code{};   ///< What it returned; on Windows also a crash has a code.
  optional<std::int64_t> signal{}; ///< What ended it, if it did not return.
  bool too_slow{false};            ///< It was ended, as it took too long.
};

/** @brief Starts this program again with these arguments, and waits until it ends, or for @p seconds.
 * `unsupported_operation` without RELOCO_TEST_HAS_PROCESSES. */
[[nodiscard]] RELOCO_EXPORT RELOCO_API result<child_end> run_again(span<const string> arguments, std::uint32_t seconds,
                                                                   allocator_ref memory RELOCO_LIFETIMEBOUND) noexcept;

/** @brief Whether @p statement ends the program, and @p text is in what it says then. */
RELOCO_EXPORT RELOCO_API bool check_stops(const context &t, place where, string_view text,
                                          function_ref<void()> statement) noexcept;

/** @brief Runs one test in a process of its own, for `--each-alone`. */
[[nodiscard]] RELOCO_EXPORT RELOCO_API outcome run_alone(const test_case &test, optional<std::size_t> row,
                                                         const run_options &options, const output &out) noexcept;

} // namespace reloco::test::detail

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "test_process.ipp"
#endif

/**
 * @def RELOCO_CHECK_STOPS(text, ...)
 * @brief The expression has to end the program, as a failed assertion does, and @p text has to be in what the program
 * prints then. It is a failure if it returns, or if the program ends and says something else. Gives a `bool`.
 *
 * It runs in another process, so nothing that it changes is seen here. What stands before it in the test runs there
 * again. Use it on the thread of the test.
 */
#define RELOCO_CHECK_STOPS(text, ...)                                                                                  \
  [&](const auto &reloco_statement) noexcept {                                                                         \
    return ::reloco::test::detail::check_stops(t, {__FILE__, __LINE__, #__VA_ARGS__}, text, reloco_statement);         \
  }([&]() noexcept { static_cast<void>(__VA_ARGS__); })

#endif
