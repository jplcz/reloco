// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file samples_random.cpp
 * @brief Tests with reloco/test_random.hpp that fail on purpose, each in another way. See samples.cpp.
 */

#include <reloco/array.hpp>
#include <reloco/detail/assert.hpp>
#include <reloco/optional.hpp>
#include <reloco/property.hpp>
#include <reloco/string_view.hpp>
#include <reloco/sync_atomic.hpp>
#include <reloco/test_faults.hpp>
#include <reloco/test_process.hpp>
#include <reloco/test_random.hpp>
#include <reloco/test_runner.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace {

namespace property = reloco::property;

/** Counts calls, also in a constant object. */
struct counter {
  mutable reloco::sync_atomic<std::uint32_t> calls{0};
  std::uint32_t next() const noexcept { return calls.fetch_add(1, std::memory_order_relaxed); }
};
const counter unstable_calls;

/** A stack of three numbers that forgets to look at its end when it is full. */
struct small_stack {
  void push(const reloco::test::context &, property::source &any) noexcept {
    const int value = any.in(1, 9);
    if (count < numbers.size()) {
      numbers[count] = value;
    }
    ++count;
  }
  void pop(const reloco::test::context &) noexcept { count = count == 0 ? 0 : count - 1; }
  void check(const reloco::test::context &t) const noexcept { RELOCO_CHECK_LE(count, numbers.size()); }

  reloco::array<int, 3> numbers{};
  std::size_t count{0};
};

/** Says that it has a number also when there was no memory for it. */
struct forgets_an_error {
  explicit forgets_an_error(const reloco::test::context &t RELOCO_LIFETIMEBOUND) noexcept : numbers(t.allocator()) {}
  void add(const reloco::test::context &) noexcept {
    (void)numbers.try_push_back(1);
    ++count;
  }
  void nothing(const reloco::test::context &) noexcept {}
  void check(const reloco::test::context &t) const noexcept { RELOCO_CHECK_EQ(numbers.size(), count); }

  reloco::vector<int> numbers;
  std::size_t count{0};
};

/** Is wrong before the first step. */
struct wrong_from_the_begin {
  void step(const reloco::test::context &) noexcept {}
  void check(const reloco::test::context &t) const noexcept { RELOCO_FAIL("already"); }
};

/** Ends at a step that cannot be done here. */
struct skips_at_a_step {
  void step(const reloco::test::context &t) noexcept {
    RELOCO_CHECK(!skipped, "there was another step");
    skipped = true;
    t.skip("this step needs a printer");
  }
  bool skipped{false};
};

/** Its fixture cannot be made. */
struct cannot_be_made {
  static reloco::result<cannot_be_made> make(const reloco::test::context &) noexcept {
    return reloco::unexpected(reloco::error::not_found);
  }
  void step(const reloco::test::context &) noexcept {}
};

RELOCO_TEST_RANDOM(random, a_large_number_behind_another, 500) {
  reloco::vector<int> v(t.allocator());
  while (any.more()) {
    RELOCO_REQUIRE_OK(v.try_push_back(any.in(-1000, 1000)));
  }
  RELOCO_SHOW(v);
  RELOCO_SHOW(v.size(), "numbers");
  RELOCO_CHECK(v.size() < 2 || v.back() < 100);
}
RELOCO_TEST_RANDOM(random, loses_memory, 10) {
  if (any.up_to(100) > 50) {
    RELOCO_UNSAFE("lost on purpose") { RELOCO_CHECK_OK(t.allocator().allocate(10, 1)); }
  }
}
RELOCO_TEST_RANDOM(random, without_a_choice, 10) { RELOCO_FAIL("always"); }
RELOCO_TEST_RANDOM(random, refuses_all, 10) { (void)any.assume(false); }
RELOCO_TEST_RANDOM(random, fails_only_once, 10) {
  const std::uint32_t call = unstable_calls.next();
  RELOCO_CHECK_NE(call, 3U);
  if (!any.assume(call != 1)) {
    RELOCO_FAIL("nobody hears of it, as this input is of no use");
  }
}
RELOCO_TEST_RANDOM(random, gets_nothing, 0) {}
RELOCO_TEST_RANDOM(random, is_skipped, 10) { t.skip("no luck today"); }
RELOCO_TEST_RANDOM(random, wants_a_process, 10) { RELOCO_CHECK_STOPS("", std::abort()); }
RELOCO_TEST_RANDOM(random, good, 30) {
  const auto number = any.up_to(7);
  RELOCO_SHOW(number);
  RELOCO_CHECK_LT(number, 8);
}

RELOCO_TEST_STEPS(small_stack, steps, go_over_the_end, 500, &small_stack::pop, &small_stack::push);
RELOCO_TEST_STEPS(forgets_an_error, steps, with_faults_too, with_faults(200), &forgets_an_error::nothing,
                  &forgets_an_error::add);
RELOCO_TEST_STEPS(cannot_be_made, steps, without_a_fixture, 5, &cannot_be_made::step);

RELOCO_TEST_STEPS(wrong_from_the_begin, steps, wrong_at_once, 5, &wrong_from_the_begin::step);
RELOCO_TEST_STEPS(skips_at_a_step, steps, skip_the_rest, 5, &skips_at_a_step::step);

RELOCO_TEST(crash, behind_a_fuzz) {
  const auto nowhere = [](reloco::string_view) noexcept {};
  reloco::test::run_options options(nowhere, t.allocator());
  options.only = "random.good";
  RELOCO_CHECK(reloco::test::fuzz(options, {}));
  RELOCO_ASSERT(t.failed(), "the runner still knows which test this is");
}
RELOCO_TEST_RANDOM(crash, of_a_random_one, 50) {
  const auto number = any.up_to(1000);
  RELOCO_SHOW(number);
  RELOCO_ASSERT(number < 500, "it is too large");
}

} // namespace
