// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file samples_process.cpp
 * @brief Tests with reloco/test_process.hpp that fail on purpose, each in another way, and some for `--each-alone`. See
 * samples.cpp.
 */

#include <reloco/array.hpp>
#include <reloco/c_file.hpp>
#include <reloco/detail/assert.hpp>
#include <reloco/duration.hpp>
#include <reloco/park.hpp>
#include <reloco/string_view.hpp>
#include <reloco/test_process.hpp>

#include <cstdlib>

namespace {

using reloco::string_view;

/** Stops the program if it is not below 10. */
int small(int n) noexcept {
  RELOCO_ASSERT(n < 10, "too large");
  return n;
}

/** Never returns. It sleeps, as a compiler may leave out a loop that does nothing. */
void wait_for_ever() noexcept {
  for (;;) {
    reloco::this_thread::sleep_for(reloco::duration::from_secs(1));
  }
}

/** Whether this process is one for a RELOCO_CHECK_STOPS. */
bool in_child(const reloco::test::context &t) noexcept { return t.round().again.is_child; }

RELOCO_TEST(stops, not_at_all) { RELOCO_CHECK_STOPS("too large", small(9)); }

RELOCO_TEST(stops, with_another_text) { RELOCO_CHECK_STOPS("too small", small(10)); }

RELOCO_TEST(stops, never) { RELOCO_CHECK_STOPS("", wait_for_ever()); }

RELOCO_TEST(stops, where_it_does_not_come) {
  if (!in_child(t)) {
    RELOCO_CHECK_STOPS("too large", small(10));
  }
}

RELOCO_TEST(stops, before_it) {
  if (in_child(t)) {
    for (char c = 'a'; c <= 'o'; ++c) { // only the last lines are shown
      const reloco::array<char, 2> line{{c, '\n'}};
      (void)reloco::c_file::out().write(string_view(line.as_span()));
    }
    (void)reloco::c_file::out().write("too large, but too early\n");
    (void)reloco::c_file::out().flush();
    std::_Exit(3);
  }
  RELOCO_CHECK_STOPS("too large", small(10));
}

/** The text has to come from the end, and not from before. */
RELOCO_TEST(stops, with_a_text_from_before) {
  if (in_child(t)) {
    (void)reloco::c_file::out().write("too small\n");
  }
  RELOCO_CHECK_STOPS("too small", small(10));
}

RELOCO_TEST(alone, passes) { RELOCO_CHECK_EQ(small(1), 1); }
RELOCO_TEST(alone, fails) { RELOCO_CHECK_EQ(small(1), 2); }
RELOCO_TEST(alone, skips) { t.skip("no disk"); }
RELOCO_TEST(alone, stops_at_an_assertion) { RELOCO_CHECK_EQ(small(10), 10); }
RELOCO_TEST(alone, crashes) { std::abort(); }
RELOCO_TEST(alone, returns) { std::_Exit(0); }
RELOCO_TEST(alone, never_ends) { wait_for_ever(); }

} // namespace
