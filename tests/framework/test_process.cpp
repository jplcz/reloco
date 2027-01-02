// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_process.cpp
 * @brief Tests with reloco/test_process.hpp that hold, in each kind of test; and the report of test_junit.hpp. What
 * fails, and `--each-alone`, is in samples_process.cpp.
 */

#include <reloco/array.hpp>
#include <reloco/barrier.hpp>
#include <reloco/detail/assert.hpp>
#include <reloco/instant.hpp>
#include <reloco/optional.hpp>
#include <reloco/posix/process.hpp>
#include <reloco/scope.hpp>
#include <reloco/string.hpp>
#include <reloco/string_view.hpp>
#include <reloco/test_cases.hpp>
#include <reloco/test_faults.hpp>
#include <reloco/test_junit.hpp>
#include <reloco/test_negative.hpp>
#include <reloco/test_process.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace {

using reloco::string_view;

/** Stops the program if it is not from 0 to 9. */
int small(int n) noexcept {
  RELOCO_ASSERT(n >= 0, "negative");
  RELOCO_ASSERT(n < 10, "too large");
  return n;
}

/** A number that is refused, and what is said then. */
struct bad_number {
  int number;
  string_view says;
};
constexpr reloco::array<bad_number, 3> bad_numbers{{{10, "too large"}, {-1, "negative"}, {99, "too large"}}};

RELOCO_TEST(stops, at_an_assertion) {
  const reloco::vector<int> v(t.allocator());
  RELOCO_CHECK_STOPS("RELOCO ASSERT", v[3]);
  RELOCO_CHECK_EQ(small(3), 3);
  RELOCO_CHECK_STOPS("too large", small(10));
  RELOCO_CHECK(RELOCO_CHECK_STOPS("too large", small(11)), "it gives true");
}

RELOCO_TEST(stops, at_any_other_end) {
  RELOCO_CHECK_STOPS("", std::abort());
  RELOCO_CHECK_STOPS("", std::_Exit(7));
}

/** What the other process says has lines that end with \n, on Windows too. */
RELOCO_TEST(stops, says_lines) { RELOCO_CHECK_STOPS("too large\n", small(10)); }

RELOCO_TEST(stops, changes_nothing_here) {
  int n = 1;
  RELOCO_CHECK_STOPS("too large", n = 2, small(10));
  RELOCO_CHECK_EQ(n, 1);
}

RELOCO_TEST(stops, in_a_loop) {
  for (int n = 9; n < 12; ++n) {
    if (n >= 10) {
      RELOCO_CHECK_STOPS("too large", small(n));
    }
  }
}

RELOCO_TEST_EACH(stops, for_each_row, bad_numbers) { RELOCO_CHECK_STOPS(row.says, small(row.number)); }

/** Ends with another text for each thing that went wrong, so it is seen whether the other process has the same fault.
 */
void say_what_is_there(bool first, bool second) noexcept {
  RELOCO_ASSERT(first || second, "neither is there");
  RELOCO_ASSERT(!first || second, "only the first");
  RELOCO_ASSERT(first || !second, "only the second");
  RELOCO_ASSERT(false, "both are there");
}

RELOCO_TEST_EVERY_FAULT(stops, with_every_fault) {
  reloco::vector<int> a(t.allocator());
  reloco::vector<int> b(t.allocator());
  const bool first = a.try_push_back(1).has_value();
  const bool second = b.try_push_back(2).has_value();
  RELOCO_CHECK_STOPS(first    ? second ? "both are there" : "only the first"
                     : second ? "only the second"
                              : "neither is there",
                     say_what_is_there(first, second));
}

constexpr string_view digits = "0123";

/** Each round has another end of the text, and so another assertion. */
RELOCO_TEST_DAMAGED(stops, with_every_damage, digits, cut) {
  const bool first = input.size() % 2 != 0;
  const bool second = input.size() >= 2;
  RELOCO_CHECK_STOPS(first    ? second ? "both are there" : "only the first"
                     : second ? "only the second"
                              : "neither is there",
                     say_what_is_there(first, second));
  return input == digits ? reloco::result<void>() : reloco::unexpected(reloco::error::bad_message);
}

RELOCO_TEST_MUST_FAIL(stops, in_what_must_fail, "did not stop") { RELOCO_CHECK_STOPS("", small(1)); }

bool one_does_not_stop(const reloco::test::context &t) noexcept { return RELOCO_CHECK_STOPS("", small(1)); }

/** A program that cannot start itself again says so, and does not fail. */
RELOCO_TEST(stops, says_what_is_not_checked) {
  reloco::string said(t.allocator());
  bool complete = true;
  auto keep = [&](string_view s) noexcept { complete = said.try_append(s).has_value() && complete; };
  {
    const reloco::test::context other(t.which(), reloco::test::output(keep), t.allocator());
    RELOCO_CHECK(one_does_not_stop(other));
    RELOCO_CHECK(!other.failed());
  }
  RELOCO_CHECK(complete);
  RELOCO_CHECK(said.view().starts_with("not checked in stops.says_what_is_not_checked: this program cannot start"));
  RELOCO_CHECK(said.view().ends_with(": small(1)\n"), said);
}

/** A thread runs and has a lock while the program starts itself again. */
RELOCO_TEST(stops, with_threads) {
  reloco::barrier both(2);
  const auto done = reloco::scope([&](reloco::thread_scope &threads) noexcept {
    auto started = threads.spawn([&both]() noexcept {
      (void)both.wait();
      (void)both.wait();
    });
    RELOCO_REQUIRE(started);
    (void)both.wait();
    RELOCO_CHECK_STOPS("too large", small(12));
    (void)both.wait();
  });
  RELOCO_CHECK(done);
}

/** Without memory nothing is started, and least of all with some of the arguments. Nor if the system refuses it. */
RELOCO_TEST_EVERY_FAULT(alone, needs_memory) {
  reloco::string said(t.calm_allocator());
  auto keep = [&said](string_view s) noexcept { (void)said.try_append(s); };
  const auto ignore = [](string_view) noexcept {};
  reloco::test::run_options options(ignore, t.allocator());
  options.again = t.round().again;
  auto end = reloco::test::outcome::skipped;
  RELOCO_UNSAFE("tests are put into their list before main and do not change then") {
    end = reloco::test::detail::run_alone(reloco_case_stops_says_lines, reloco::nullopt, options,
                                          reloco::test::output(keep));
  }
  if (t.faults().happened()) {
    RELOCO_CHECK(end == reloco::test::outcome::failed);
    const auto fault = t.faults().first_fault();
    RELOCO_REQUIRE(fault.has_value());
    const string_view why = reloco::error_name(fault->why);
    reloco::string wanted(t.calm_allocator());
    RELOCO_REQUIRE_OK(wanted.try_append_all(string_view("FAILED stops.says_lines\n  cannot start this program again: "),
                                            why, string_view("\n")));
    RELOCO_CHECK_EQ(said, wanted);
  } else {
    RELOCO_CHECK(end == reloco::test::outcome::passed, said);
  }
}

#if RELOCO_HAS_POSIX_OS
/** Starts a process that lives on and has the same output, and ends. */
void leave_somebody() noexcept {
  auto sleeper = reloco::posix::command::create("sleep");
  if (sleeper && sleeper->arg("20") && sleeper->spawn()) {
    std::abort();
  }
}

/** The end of the process counts, and not the end of its output, which others may still have. */
RELOCO_TEST(stops, and_leaves_somebody) {
  const reloco::instant begin = reloco::instant::now();
  RELOCO_CHECK_STOPS("", leave_somebody());
  RELOCO_CHECK(begin.elapsed() < reloco::duration::from_secs(15));
}
#endif

/** A report of three tests, as `run` would give them. */
RELOCO_TEST_EVERY_FAULT(junit, is_xml) {
  using reloco::test::outcome;
  reloco::test::junit_report report(t.allocator());
  auto add = [&](outcome end, string_view said, std::uint64_t millis, reloco::optional<std::size_t> row) noexcept {
    report.add(reloco::test::test_report{t.which(), row, end, said, millis});
  };
  add(outcome::passed, "", 7, reloco::nullopt);
  add(outcome::passed, "only 3 of 9\n", 42, std::size_t{0});
  add(outcome::failed, "noise\nFAILED junit.is_xml\n  a.cpp:1: a < b & \x1b[1m \xff \"\xc4\x85\"\n  more\n", 61005,
      reloco::nullopt);
  add(outcome::skipped, "skipped junit.is_xml: no disk\n", 1, reloco::nullopt);
  reloco::string text(t.allocator());
  RELOCO_FAULT_EXPECT(report.write_to(text));
  RELOCO_CHECK_EQ(text, R"(<?xml version="1.0" encoding="UTF-8"?>
<testsuites>
  <testsuite name="reloco-test" tests="4" failures="1" errors="0" skipped="1" time="61.055">
    <testcase classname="junit" name="is_xml" time="0.007"/>
    <testcase classname="junit" name="is_xml/1" time="0.042">
      <system-out>only 3 of 9
</system-out>
    </testcase>
    <testcase classname="junit" name="is_xml" time="61.005">
      <failure message="a.cpp:1: a &lt; b &amp; \x1b[1m \xff &quot;ą&quot;">noise
FAILED junit.is_xml
  a.cpp:1: a &lt; b &amp; \x1b[1m \xff "ą"
  more
</failure>
    </testcase>
    <testcase classname="junit" name="is_xml" time="0.001">
      <skipped message="skipped junit.is_xml: no disk"/>
    </testcase>
  </testsuite>
</testsuites>)");
}

#if defined(__linux__)
/** A disk that is full, which only closing the file finds out. */
RELOCO_TEST(junit, needs_room_on_the_disk) {
  const reloco::test::junit_report report(t.allocator());
  RELOCO_CHECK_ERROR(report.write("/dev/full"), reloco::error::no_space);
}
#endif

} // namespace
