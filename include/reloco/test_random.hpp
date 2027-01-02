// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file test_random.hpp
 * @brief Tests with many random inputs. After a failure, smaller inputs are tried, and the smallest that fails is
 * printed.
 *
 * @code
 * RELOCO_TEST_RANDOM(sort, gives_an_order, 1000) {             // any is a reloco::property::source
 *   reloco::vector<int> v(t.allocator());
 *   while (any.more()) {
 *     RELOCO_REQUIRE_OK(v.try_push_back(any.in(-100, 100)));
 *   }
 *   RELOCO_SHOW(v);                                            // printed only for the smallest failure
 *   my::sort(v);
 *   RELOCO_CHECK(is_ordered(v));
 * }
 *
 * struct my_list_and_a_model {                                 // does the same with both, and compares them
 *   explicit my_list_and_a_model(const reloco::test::context &t RELOCO_LIFETIMEBOUND) noexcept;
 *   void push(const reloco::test::context &t, reloco::property::source &any) noexcept;
 *   void pop(const reloco::test::context &t) noexcept;
 *   void check(const reloco::test::context &t) const noexcept; // after each step
 * };
 * RELOCO_TEST_STEPS(my_list_and_a_model, list, like_a_model, with_faults(1000), &my_list_and_a_model::push,
 *                   &my_list_and_a_model::pop);
 * @endcode
 *
 * The inputs come from property.hpp, which says more about them. See docs/testing.md.
 */

#include "detail/compat.hpp"
#include "lifetime.hpp"
#include "property.hpp"
#include "string_view.hpp"
#include "test.hpp"
#include "test_cases.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco::test {

/** @brief What `RELOCO_TEST_RANDOM` takes in place of a number. */
namespace random_plans {
/** @brief So many inputs, and with most of them a step that can fail does: memory of `t.allocator()`, a simulated
 * device with `t.faults()`, or a fault point. Which one is a part of the input. */
[[nodiscard]] constexpr random_plan with_faults(std::uint32_t inputs) noexcept { return {inputs, true}; }
} // namespace random_plans

namespace detail {

/** @brief The extras of a random test. */
[[nodiscard]] inline test_extras random_only(random_plan plan,
                                             void (*body)(const context &, property::source &) noexcept) noexcept {
  test_extras extras;
  extras.random = random_test{plan, body};
  return extras;
}

/** @brief So many steps has an input of `RELOCO_TEST_STEPS` as a rule. */
inline constexpr std::uint32_t usual_steps = 20;

/** @brief Tells of step @p number, which is name @p n of @p names: `step 3: push`. */
RELOCO_EXPORT RELOCO_API void tell_step(const context &t, std::uint64_t number, string_view names,
                                        std::size_t n) noexcept;

template <typename F, typename = void> inline constexpr bool has_check = false;
template <typename F>
inline constexpr bool has_check<F, std::void_t<decltype(std::declval<F &>().check(std::declval<const context &>()))>> =
    true;

/** @brief Calls the `check` of a fixture, if it has one. Nothing fails in it. */
template <typename F> void look_at(const context &t, F &f) noexcept {
  if constexpr (has_check<F>) {
    const auto calm = t.faults().pause();
    f.check(t);
  }
}

/** @brief Calls a step, which takes `any` or not. */
template <typename F, typename Step> void do_step(const context &t, property::source &any, F &f, Step step) noexcept {
  if constexpr (std::is_invocable_v<Step, F &, const context &, property::source &>) {
    (f.*step)(t, any);
  } else {
    static_assert(std::is_invocable_v<Step, F &, const context &>,
                  "a step is a member function that takes (const context &t, property::source &any), or only t");
    (f.*step)(t);
  }
}

/**
 * @brief Makes a fixture, and does steps with it in a random order, until one fails.
 *
 * Each step is a choice of its own in the input, behind one that says whether there is another. So a smaller input has
 * fewer steps, and those before the first in the list instead of those behind it.
 */
template <typename Printer, typename F, typename... Steps>
void with_steps(const context &t, property::source &any, place where, string_view names, Steps... steps) noexcept {
  static_assert(sizeof...(Steps) != 0, "a RELOCO_TEST_STEPS needs at least one step");
  auto made = make_fixture<F>(t);
  if (t.failed() || t.skipped() || !t.ok<Printer>(where, made)) {
    return;
  }
  F &f = **made;
  look_at(t, f);
  for (std::uint64_t number = 1; !t.failed() && !t.skipped() && any.more(usual_steps); ++number) {
    const std::uint64_t wanted = any.up_to(sizeof...(Steps) - 1);
    tell_step(t, number, names, static_cast<std::size_t>(wanted));
    std::uint64_t n = 0;
    auto offer = [&](auto step) noexcept {
      if (n == wanted) {
        do_step(t, any, f, step);
      }
      ++n;
    };
    (offer(steps), ...);
    look_at(t, f);
  }
}

} // namespace detail

} // namespace reloco::test

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "test_random.ipp"
#endif

/**
 * @def RELOCO_TEST_RANDOM(suite, name, inputs)
 * @brief A test that runs for so many random inputs, which its body takes from `any`, a `reloco::property::source`.
 * Each time it has a new `t`. It has to do the same whenever it gets the same input.
 *
 * @param inputs a number, or `with_faults(number)`.
 */
#define RELOCO_TEST_RANDOM(suite, name, inputs)                                                                        \
  static void reloco_random_##suite##_##name(const ::reloco::test::context &t,                                         \
                                             ::reloco::property::source &any) noexcept;                                \
  static ::reloco::test::random_plan reloco_plan_##suite##_##name() noexcept {                                         \
    using namespace ::reloco::test::random_plans;                                                                      \
    return inputs;                                                                                                     \
  }                                                                                                                    \
  static ::reloco::test::test_case reloco_case_##suite##_##name(                                                       \
      #suite, #name, __FILE__, __LINE__, [](const ::reloco::test::context &) noexcept {},                              \
      ::reloco::test::test_rounds::random,                                                                             \
      ::reloco::test::detail::random_only(reloco_plan_##suite##_##name(), &reloco_random_##suite##_##name));           \
  static void reloco_random_##suite##_##name([[maybe_unused]] const ::reloco::test::context &t,                        \
                                             [[maybe_unused]] ::reloco::property::source &any) noexcept

/**
 * @def RELOCO_TEST_STEPS(Fixture, suite, name, inputs, ...)
 * @brief A random test that makes a `Fixture`, as `RELOCO_TEST_WITH` does, and calls some of these member functions in
 * a random order. They get `t`, and `any` if they take it. If the fixture has a `check(t)`, it is called at the begin
 * and after each step. The first failure ends the steps.
 *
 * @param inputs a number, or `with_faults(number)`.
 */
#define RELOCO_TEST_STEPS(Fixture, suite, name, inputs, ...)                                                           \
  RELOCO_TEST_RANDOM(suite, name, inputs) {                                                                            \
    ::reloco::test::detail::with_steps<RELOCO_TEST_PRINTER, Fixture>(t, any, {__FILE__, __LINE__, #Fixture},           \
                                                                     #__VA_ARGS__, __VA_ARGS__);                       \
  }                                                                                                                    \
  static_assert(true)
