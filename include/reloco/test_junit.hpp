// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file test_junit.hpp
 * @brief A report of the tests in the format of JUnit, which CI systems read: `my_tests --junit report.xml`.
 *
 * @code
 * reloco::test::junit_report report(alloc);
 * auto add = [&report](const reloco::test::test_report &one) noexcept { report.add(one); };
 * options.report = add;
 * (void)reloco::test::run(options);
 * auto written = report.write("report.xml");
 * @endcode
 */

#include "detail/compat.hpp"

#if RELOCO_HAS_STDIO

#include "allocator.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "test_runner.hpp"
#include "vector.hpp"

#include <cstdint>

namespace reloco::test {

/** @brief Collects how the tests ended. */
class RELOCO_OWNER junit_report {
public:
  explicit junit_report(allocator_ref memory RELOCO_LIFETIMEBOUND) noexcept : tests_(memory) {}

  RELOCO_EXPORT RELOCO_API void add(const test_report &one) noexcept;
  /** @brief The report as XML. Fails if there was no memory for one of the tests. */
  [[nodiscard]] RELOCO_EXPORT RELOCO_API result<void> write_to(string &out) const noexcept;
  /** @brief Writes it to the file @p path. */
  [[nodiscard]] RELOCO_EXPORT RELOCO_API result<void> write(string_view path) const noexcept;

private:
  /** One test, with texts that are allowed in XML. */
  struct RELOCO_OWNER entry {
    string suite;
    string name;
    string said;
    outcome end;
    std::uint64_t millis;
  };
  RELOCO_API result<void> try_add(const test_report &one) noexcept;

  vector<entry> tests_;
  result<void> added_{}; ///< The first error.
};

} // namespace reloco::test

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "test_junit.ipp"
#endif

#endif
