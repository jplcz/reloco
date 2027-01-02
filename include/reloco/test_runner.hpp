// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file test_runner.hpp
 * @brief Runs the tests of test.hpp, all or some of them, and says how they ended. Needs no operating system; for a
 * program with a command line see test_main.hpp.
 *
 * @code
 * extern "C" void kernel_main() {
 *   const auto put = [](reloco::string_view s) noexcept { uart.write(s); };
 *   reloco::test::run_options options(put, heap);
 *   options.only = "vector.*,list.*";
 *   power_off(reloco::test::run(options).exit_code());
 * }
 * @endcode
 *
 * Printed are the tests that fail or are skipped, and at the end always one line of the same form:
 * `reloco-test: 12 passed, 0 failed, 1 skipped`. Tests run one after the other, in the order of their files and lines.
 * The constructors of static objects have to run before, as they put the tests into the list.
 */

#include "allocator.hpp"
#include "detail/compat.hpp"
#include "function_ref.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "test.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::test {

/** @brief How a test ended. */
enum class outcome : std::uint8_t { passed, failed, skipped };

/** @brief One test that has ended, for a report such as test_junit.hpp. */
struct RELOCO_POINTER test_report {
  const test_case &test;
  optional<std::size_t> row; ///< From 0 on.
  outcome end;
  string_view said;     ///< All that was printed.
  std::uint64_t millis; ///< How long it took; 0 without a clock.
};

/** @brief Which tests run, and how. */
struct RELOCO_POINTER run_options {
  /**
   * @param put takes the text, as `void(string_view) noexcept`: a named lambda, for example. If tests have threads, it
   * is called by the thread that fails, but never by two at the same time.
   * @param memory what the tests get their memory from, and the runner.
   */
  template <typename Put>
  run_options(Put &put RELOCO_LIFETIMEBOUND RELOCO_REQUIRE_SEND, allocator_ref memory RELOCO_LIFETIMEBOUND) noexcept
      : out(put), allocator(memory) {}

  function_ref<void(string_view)> out; ///< Takes all text, in pieces.
  allocator_ref allocator;             ///< Below that of each test.
  string_view only{};                  ///< Patterns with commas between them, as `vector.*,list.grows`. Empty: all.
  string_view except{};                ///< Those that do not run.
  std::size_t part{1};                 ///< The tests are dealt to so many `parts`, and this one runs, from 1 on.
  std::size_t parts{1};
  std::uint32_t repeat{1}; ///< So often.
  bool shuffle{false};     ///< In an order that `seed` gives. Needs memory for a list.
  std::uint64_t seed{0};
  bool verbose{false};             ///< Also says which one runs, before it does.
  optional<fault_range> fault{};   ///< The only round of a `RELOCO_TEST_EVERY_FAULT`, after the one without a fault.
  optional<std::uint64_t> round{}; ///< The only round of a test with variants, from 1 on, after the one without.
  span<const std::uint64_t> choices{}; ///< The only input of a random test, as a failure of it has printed them.
  std::size_t most_choices{2048};      ///< So many may one random input have. Needs memory for twice as many.
  bool update{false};                  ///< `RELOCO_TEST_FILES` writes its expected answers again.
  child_plan again{};                  ///< For a program that can start itself again.
  /** Runs a test in place of `run`, as `--each-alone` does. */
  optional<function_ref<outcome(const test_case &test, optional<std::size_t> row, const output &out)>> instead{};
  optional<function_ref<void(const test_report &)>> report{}; ///< Is told of each test. Needs memory for its output.
  std::uint64_t most_rounds{4000}; ///< Of one test. If more are needed, so many are chosen by chance, with `seed`.
};

/** @brief How they ended. */
struct summary {
  std::uint32_t passed{0};
  std::uint32_t failed{0};
  std::uint32_t skipped{0};
  bool broken{false}; ///< They could not be run as asked: two have one name, or there is no memory for the list.

  /** @brief Whether at least one ran, and none failed. */
  [[nodiscard]] constexpr bool success() const noexcept { return exit_code() == 0; }
  /** @brief 0 if all is well, 1 after a failure, and 2 if nothing ran: a name that is spelled wrong is no success. */
  [[nodiscard]] constexpr int exit_code() const noexcept {
    return broken || (passed == 0 && failed == 0 && skipped == 0) ? 2 : failed != 0 ? 1 : 0;
  }
};

/**
 * @brief Runs the tests that @p options choose. While they run, a failed `RELOCO_ASSERT` also says in which test it
 * is. A kernel (`RELOCO_KERNEL`) has a handler of its own, which calls `write_running_test` for that. Only one run at a
 * time.
 */
[[nodiscard]] RELOCO_EXPORT RELOCO_API summary run(const run_options &options) noexcept;

/**
 * @brief Runs the random tests (test_random.hpp) that @p options choose once, with the input that @p bytes stand for.
 * True if none failed. A program for a fuzzer needs no more than this:
 *
 * @code
 * extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
 *   const auto put = [](reloco::string_view s) noexcept { std::fwrite(s.data(), 1, s.size(), stderr); };
 *   reloco::test::run_options options(put, reloco::default_allocator());
 *   options.only = "list.like_a_model";
 *   if (!reloco::test::fuzz(options, reloco::span(data, size).as_bytes())) { std::abort(); }
 *   return 0;
 * }
 * @endcode
 */
[[nodiscard]] RELOCO_EXPORT RELOCO_API bool fuzz(const run_options &options, span<const std::byte> bytes) noexcept;

/**
 * @brief Writes `FAILED suite.name`, and which round it is, for the test that runs now. False, and nothing, if none
 * does. For the handler of a kernel (`RELOCO_KERNEL_PANIC`, or that of an exception), which has to end the run then:
 * the test does not go on. It takes no lock and no memory.
 */
RELOCO_EXPORT RELOCO_API bool write_running_test(const output &out) noexcept;

/** @brief Gives `suite.name` of each test that @p options choose, a line each, and runs none. With `verbose`, also what
 * the rows are, behind a `#`. */
RELOCO_EXPORT RELOCO_API summary list(const run_options &options) noexcept;

/** @brief How many fault points there are of those that `write_fault_points` was asked for. */
struct fault_point_counts {
  std::size_t failed{0}; ///< In one test at least.
  std::size_t never{0};
};

/**
 * @brief Prints each `RELOCO_FAULT_FAIL` of the program whose name fits one of @p patterns, such as
 * `fault::*,my::*`, with how often it was reached and how often tests let it fail; at the end those that never
 * failed. Nothing fits without `RELOCO_ENABLE_FAULT_INJECTION`.
 *
 * Call it after `run`. The names are as they stand in the code.
 */
RELOCO_EXPORT RELOCO_API fault_point_counts write_fault_points(const output &out, string_view patterns) noexcept;

} // namespace reloco::test

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "test_runner.ipp"
#endif
