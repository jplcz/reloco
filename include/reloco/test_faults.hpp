// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_faults.hpp
 * @brief Tests of what happens when something fails.
 *
 * A test is written once, for success, and repeated with another step that fails each time: each allocation, each call
 * of a simulated device, and each `RELOCO_FAULT_FAIL` in the code.
 *
 * @code
 * RELOCO_TEST_EVERY_FAULT(store, keeps_the_old_value) {
 *   disk_sim disk(t.faults());                                      // asks t.faults().step("write") before it writes
 *   RELOCO_FAULT_VALUE(auto store, open(disk, t.allocator()));      // an error ends the round, if a fault has happened
 *   const bool saved = store.save("b").has_value();
 *   const auto calm = t.faults().pause();                           // nothing fails from here on
 *   RELOCO_CHECK_EQ(load_again(disk), saved ? "b" : "a");           // never half of it
 * }
 * @endcode
 *
 * After each round the same has to hold: what the test checks, no assertion, and no memory that is not freed.
 *
 * `RELOCO_INJECT` lets one point fail in any test. See docs/testing.md.
 */

#pragma once

#include "detail/compat.hpp"
#include "error.hpp"
#include "fault_injection.hpp"
#include "function_ref.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "sync_atomic.hpp"
#include "test.hpp"

#include <cstdint>

namespace reloco::test {

/** @brief At which calls a fault point fails: see `chosen_faults`. */
struct RELOCO_POINTER fault_choice {
  fault_range calls{1, fault_range::all}; ///< Only these calls of the point.
  std::uint64_t part{1};                  ///< And only by chance, `part` times in `of`.
  std::uint64_t of{1};
  optional<function_ref<bool()>> condition{}; ///< And only if this is true.
  bool may_be_unused{false};                  ///< No failure if it never happens.
};

/** @brief What `RELOCO_INJECT` takes. */
namespace chosen_faults {
/** @brief Only call number @p n fails, from 1 on. */
[[nodiscard]] constexpr fault_choice nth(std::uint64_t n) noexcept { return {{n, 1}}; }
/** @brief Only the first one. */
[[nodiscard]] constexpr fault_choice once() noexcept { return nth(1); }
[[nodiscard]] constexpr fault_choice always() noexcept { return {}; }
/** @brief @p part of @p of calls, with the seed of the run. */
[[nodiscard]] constexpr fault_choice chance(std::uint64_t part, std::uint64_t of) noexcept {
  return {{1, fault_range::all}, part, of};
}
/** @brief Those at which @p condition, a named lambda, is true. */
[[nodiscard]] inline fault_choice when(function_ref<bool()> condition RELOCO_LIFETIMEBOUND) noexcept {
  return {{1, fault_range::all}, 1, 1, condition};
}
/** @brief The same choice, and it is no mistake if it never happens. */
[[nodiscard]] constexpr fault_choice optional_fault(fault_choice choice RELOCO_LIFETIMEBOUND) noexcept {
  choice.may_be_unused = true;
  return choice;
}
} // namespace chosen_faults

namespace detail {

/** @brief The arguments of `RELOCO_INJECT` behind the tag. */
struct RELOCO_POINTER injected {
  fault_choice choice;
  optional<error> why{}; ///< In place of the one at the fault point.
};

/** @brief Decides at each call of one fault point. Its end is a failure if it never let one fail. */
class RELOCO_POINTER injection_state {
public:
  injection_state(const context &t RELOCO_LIFETIMEBOUND, place where RELOCO_LIFETIMEBOUND,
                  injected given RELOCO_LIFETIMEBOUND) noexcept
      : t_(t), where_(where), choice_(given.choice), why_(given.why) {}
  injection_state(const injection_state &) = delete;
  injection_state &operator=(const injection_state &) = delete;

  RELOCO_EXPORT RELOCO_API void operator()(bool &fails, error &why, const fault_site &site) const noexcept;

  /** @brief A failure if nothing happened, and the test came to its end without another reason. */
  RELOCO_EXPORT RELOCO_API void check() const noexcept;

private:
  const context &t_;
  place where_;
  fault_choice choice_;
  optional<error> why_;
  mutable sync_atomic<std::size_t> calls_{0}; ///< As wide as an address, for CPUs without larger atomics.
  mutable sync_atomic<bool> happened_{false};
};

/** @brief Lets the fault point @p Tag fail as chosen, on this thread and as long as it lives. */
template <typename Tag> class RELOCO_POINTER injection {
public:
  injection(const context &t RELOCO_LIFETIMEBOUND, place where RELOCO_LIFETIMEBOUND,
            injected given RELOCO_LIFETIMEBOUND) noexcept
      : state_(t, where, given), armed_(state_) {}
  ~injection() { state_.check(); }
  injection(const injection &) = delete;
  injection &operator=(const injection &) = delete;

private:
  injection_state state_;
  fault_injector<Tag, bool, error, const fault_site> armed_;
};

} // namespace detail

} // namespace reloco::test

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "test_faults.ipp"
#endif

/**
 * @def RELOCO_TEST_EVERY_FAULT(suite, name)
 * @brief A test that is repeated: first without a fault, which has to succeed and counts the steps that can fail; then
 * twice for each step, once so that only this one fails, and once with all from it on.
 */
#define RELOCO_TEST_EVERY_FAULT(suite, name) RELOCO_DETAIL_TEST(suite, name, every_fault)

/**
 * @def RELOCO_TEST_EVERY_FAULT_RESULT(suite, name)
 * @brief The same for a test that returns a `reloco::result<void>`, in which `RELOCO_ASSIGN_OR_RETURN` and the like
 * work. An error that it returns is a failure, unless a fault has happened. At its end stands `return {};`.
 */
#define RELOCO_TEST_EVERY_FAULT_RESULT(suite, name)                                                                    \
  static ::reloco::result<void> reloco_body_##suite##_##name(const ::reloco::test::context &t) noexcept;               \
  RELOCO_TEST_EVERY_FAULT(suite, name) {                                                                               \
    (void)t.ok_or_fault<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, "the test"}, reloco_body_##suite##_##name(t));       \
  }                                                                                                                    \
  static ::reloco::result<void> reloco_body_##suite##_##name([[maybe_unused]] const ::reloco::test::context &t) noexcept

/**
 * @def RELOCO_FAULT_EXPECT(result)
 * @brief Goes on if the result has a value. An error ends the function, and it is a failure, unless a fault has
 * happened.
 */
#define RELOCO_FAULT_EXPECT(...)                                                                                       \
  RELOCO_DETAIL_REQUIRE(t.ok_or_fault<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, #__VA_ARGS__}, __VA_ARGS__))

/**
 * @def RELOCO_FAULT_VALUE(lhs, ...)
 * @brief `RELOCO_FAULT_VALUE(auto v, try_make())`: the same, and takes the value out.
 */
#define RELOCO_FAULT_VALUE(lhs, ...)                                                                                   \
  auto RELOCO_CONCAT(reloco_value_, __LINE__) = (__VA_ARGS__);                                                         \
  if (!t.ok_or_fault<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, #__VA_ARGS__},                                          \
                                          RELOCO_CONCAT(reloco_value_, __LINE__))) {                                   \
    return;                                                                                                            \
  }                                                                                                                    \
  lhs = ::reloco::test::detail::take_value(std::move(RELOCO_CONCAT(reloco_value_, __LINE__)))

/**
 * @def RELOCO_FAULT_MUST_SHOW()
 * @brief At the end of a test that ends at each error: who comes here has seen none, so it is a failure if a fault has
 * happened. For code that must pass each error on.
 */
#define RELOCO_FAULT_MUST_SHOW() t.no_fault<RELOCO_TEST_PRINTER>({__FILE__, __LINE__, {}})

/**
 * @def RELOCO_INJECT(Tag, choice[, error])
 * @brief Lets the calls of `RELOCO_FAULT_FAIL(Tag, ...)` fail that are chosen, until the end of the block, on this
 * thread: `nth(3)`, `once()`, `always()`, `chance(1, 20)` or `when(condition)`, with the error of the point or with
 * this one. If none of them fails until then, the test does: it would show nothing any more. `optional_fault(once())`
 * allows that.
 */
#define RELOCO_INJECT(Tag, ...)                                                                                        \
  const ::reloco::test::detail::injection<Tag> RELOCO_CONCAT(reloco_injection_,                                        \
                                                             __LINE__)(t, {__FILE__, __LINE__, #Tag}, [&]() noexcept { \
    using namespace ::reloco::test::chosen_faults;                                                                     \
    return ::reloco::test::detail::injected{__VA_ARGS__};                                                              \
  }())
