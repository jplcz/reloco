// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_random.cpp
 * @brief Tests of reloco/test_random.hpp that pass. What a failure prints is in samples_random.cpp.
 */

#include <reloco/allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/expected.hpp>
#include <reloco/property.hpp>
#include <reloco/span.hpp>
#include <reloco/string.hpp>
#include <reloco/string_view.hpp>
#include <reloco/test_faults.hpp>
#include <reloco/test_random.hpp>
#include <reloco/test_runner.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>

namespace {

using reloco::string_view;
namespace property = reloco::property;

/** Whether no number is behind a larger one. */
bool is_ordered(reloco::span<const int> numbers) noexcept {
  for (std::size_t i = 1; i < numbers.size(); ++i) {
    if (numbers[i] < numbers[i - 1]) {
      return false;
    }
  }
  return true;
}

/** A list in two forms: a vector, and the same numbers in an array that is always large enough. */
struct vector_and_model {
  explicit vector_and_model(const reloco::test::context &t RELOCO_LIFETIMEBOUND) noexcept : real(t.allocator()) {}

  void push(const reloco::test::context &t, property::source &any) noexcept {
    const int value = any.in(-9, 9);
    if (count == model.size()) {
      return;
    }
    RELOCO_FAULT_EXPECT(
        real.try_push_back(value)); // after a fault this returns, and check() looks that nothing changed
    model[count++] = value;
  }
  void pop(const reloco::test::context &) noexcept {
    if (count != 0) {
      real.pop_back();
      --count;
    }
  }
  void shrink(const reloco::test::context &t) noexcept { RELOCO_FAULT_EXPECT(real.shrink_to_fit()); }
  void clear(const reloco::test::context &) noexcept {
    real.clear();
    count = 0;
  }
  void check(const reloco::test::context &t) const noexcept {
    RELOCO_CHECK_RANGE_EQ(real, model.as_span().first(count));
    reloco::vector<int> copy(t.allocator());
    RELOCO_CHECK_OK(copy.try_reserve(1), "no fault comes in here");
  }

  reloco::vector<int> real;
  reloco::array<int, 64> model{};
  std::size_t count{0};
};

RELOCO_TEST_RANDOM(random, sort_gives_an_order, 300) {
  reloco::vector<int> v(t.allocator());
  while (any.more()) {
    RELOCO_REQUIRE_OK(v.try_push_back(any.in(-100, 100)));
  }
  RELOCO_SHOW(v, "before");
  const std::size_t size = v.size();
  reloco::span<int>(v).sort_unstable();
  RELOCO_CHECK(is_ordered(reloco::span<const int>(v)));
  RELOCO_CHECK_EQ(v.size(), size);
}

RELOCO_TEST_STEPS(vector_and_model, random, vector_is_like_a_model, with_faults(1000), &vector_and_model::push,
                  &vector_and_model::pop, &vector_and_model::shrink, &vector_and_model::clear);

/** Refuses half of its inputs, which is no failure. */
RELOCO_TEST_RANDOM(random, may_refuse_some, 50) {
  const bool useful = any.boolean();
  if (any.assume(useful)) {
    RELOCO_CHECK(t.round().drawn);
    RELOCO_CHECK_EQ(t.round().seed, any.seed());
  }
}

// ---- with the bytes of a fuzzer ----

/** Fails only for one word, which chance does not find. */
RELOCO_TEST_RANDOM(for_fuzzers, finds_a_word, 20) {
  reloco::array<std::byte, 4> word{};
  any.fill(word.as_span());
  RELOCO_CHECK_NE(string_view::from_bytes(word.as_span()), "fuzz");
}

/** Runs the test above with the bytes of @p text, and gives what it says. */
bool fuzz_with(const reloco::test::context &t, string_view text, string_view only, reloco::string &said) noexcept {
  auto keep = [&](string_view s) noexcept { RELOCO_CHECK_OK(said.try_append(s)); };
  reloco::test::run_options options(keep, t.allocator());
  options.only = only;
  return reloco::test::fuzz(options, text.as_bytes());
}

RELOCO_TEST(random, takes_the_bytes_of_a_fuzzer) {
  reloco::string said(t.allocator());
  RELOCO_CHECK(fuzz_with(t, "good", "for_fuzzers.finds_a_word", said));
  RELOCO_CHECK(fuzz_with(t, "", "for_fuzzers.finds_a_word", said));
  RELOCO_CHECK_EQ(said.view(), "");
  RELOCO_CHECK(!fuzz_with(t, "fuzz", "for_fuzzers.finds_a_word", said));
  RELOCO_CHECK(said.view().starts_with("FAILED for_fuzzers.finds_a_word\n"), said.view());
  RELOCO_CHECK(!said.view().contains("--seed"), "no seed leads to it");
  RELOCO_CHECK(said.view().ends_with("  only this input: --choices 102,117,122,122\n"), said.view());
}

/** What the handler of a kernel calls. */
RELOCO_TEST(running, tells_its_name) {
  reloco::string said(t.allocator());
  auto keep = [&](string_view s) noexcept { RELOCO_CHECK_OK(said.try_append(s)); };
  RELOCO_CHECK(reloco::test::write_running_test(reloco::test::output(keep)));
  RELOCO_CHECK_EQ(said.view(), "FAILED running.tells_its_name\n");
}

/** A test that another one runs is the one that runs, and then it is the other one again. */
RELOCO_TEST_RANDOM(for_fuzzers, tells_its_name, 1) {
  reloco::string said(t.allocator());
  auto keep = [&](string_view s) noexcept { RELOCO_CHECK_OK(said.try_append(s)); };
  RELOCO_CHECK(reloco::test::write_running_test(reloco::test::output(keep)));
  RELOCO_CHECK(said.view().starts_with("FAILED for_fuzzers.tells_its_name\n"), said.view());
}
RELOCO_TEST(running, tells_its_name_again) {
  reloco::string said(t.allocator());
  RELOCO_CHECK(fuzz_with(t, "", "for_fuzzers.tells_its_name", said));
  auto keep = [&](string_view s) noexcept { RELOCO_CHECK_OK(said.try_append(s)); };
  RELOCO_CHECK(reloco::test::write_running_test(reloco::test::output(keep)));
  RELOCO_CHECK_EQ(said.view(), "FAILED running.tells_its_name_again\n");
}

RELOCO_TEST(random, fuzzes_only_random_tests) {
  reloco::string said(t.allocator());
  RELOCO_CHECK(fuzz_with(t, "fuzz", "random.fuzzes_only_random_tests", said));
  RELOCO_CHECK_EQ(said.view(), "");
}

} // namespace
