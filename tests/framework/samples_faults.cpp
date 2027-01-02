// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file samples_faults.cpp
 * @brief Tests with faults that fail on purpose, each for another mistake that the faults bring to light. See
 * samples.cpp.
 */

#include <reloco/fault_injection.hpp>
#include <reloco/test_faults.hpp>
#include <reloco/vector.hpp>

#include <atomic>

struct lonely_point {};

namespace {

using reloco::error;
using reloco::result;

/** The fault points of this file; nothing comes to the other one. */
struct send_point {};
struct other_point {};
result<void> send() noexcept {
  RELOCO_FAULT_FAIL(send_point, error::connection_reset);
  return {};
}

/** Two numbers that have to be the same: what a careless store writes one after the other. */
struct pair_of_numbers {
  int first{0};
  int second{0};
};

/** Goes back after an error. So one failed write is no harm, but this does not help if the way back fails, too. */
result<void> save(const reloco::test::context &t, pair_of_numbers &disk, int value) noexcept {
  const int before = disk.first;
  RELOCO_RETURN_IF_ERROR(t.faults().step("first write"));
  disk.first = value;
  if (const auto r = t.faults().step("second write", error::no_space); !r) {
    RELOCO_RETURN_IF_ERROR(t.faults().step("way back"));
    disk.first = before;
    return r;
  }
  disk.second = value;
  return {};
}

} // namespace

/** No test comes here, and --faults says so. */
inline result<void> nobody_calls_this() noexcept {
  RELOCO_FAULT_FAIL(lonely_point, error::connection_reset);
  return {};
}

RELOCO_TEST_EVERY_FAULT(faults, only_if_all_fail) {
  pair_of_numbers disk;
  (void)save(t, disk, 7);
  RELOCO_CHECK_EQ(disk.first, disk.second);
}

RELOCO_TEST_EVERY_FAULT(faults, an_error_is_not_expected) {
  reloco::vector<int> v(t.allocator());
  RELOCO_REQUIRE_OK(v.try_push_back(1));
  RELOCO_REQUIRE_OK(send());
}

RELOCO_TEST_EVERY_FAULT(faults, memory_is_lost) {
  RELOCO_UNSAFE("a block is kept on purpose after an error; it is in use until the program ends") {
    static std::atomic<void *> kept{nullptr};
    const auto block = t.allocator().allocate(10, 1);
    RELOCO_FAULT_EXPECT(block);
    if (!send()) {
      kept.store(block->ptr);
      return;
    }
    t.allocator().deallocate(block->ptr, 10);
  }
}

RELOCO_TEST_EVERY_FAULT(faults, an_error_without_a_fault) {
  RELOCO_FAULT_EXPECT(send());
  const result<int> wrong = reloco::unexpected(error::bad_message);
  RELOCO_FAULT_VALUE(const int never, wrong);
  RELOCO_CHECK_EQ(never, 1, "nobody gets here");
}

RELOCO_TEST_EVERY_FAULT_RESULT(faults, a_result_without_a_fault) {
  RELOCO_RETURN_IF_ERROR(send());
  return reloco::unexpected(error::bad_message);
}

RELOCO_TEST_EVERY_FAULT(faults, nobody_notices) {
  (void)send();
  RELOCO_FAULT_MUST_SHOW();
}

RELOCO_TEST_EVERY_FAULT(faults, nothing_can_fail) { RELOCO_CHECK_EQ(t.faults().steps(), 0); }

RELOCO_TEST_EVERY_FAULT(faults, not_the_same_each_time) {
  static std::atomic<int> runs{0};
  if (runs.fetch_add(1) == 0) {
    RELOCO_CHECK_OK(send());
  }
}

RELOCO_TEST(injected, never_happens) {
  RELOCO_INJECT(send_point, nth(2));
  RELOCO_CHECK_OK(send());
}

RELOCO_TEST(injected, another_one_is_no_excuse) {
  RELOCO_INJECT(other_point, always());
  RELOCO_INJECT(send_point, once());
  RELOCO_CHECK_ERROR(send(), error::connection_reset);
}

RELOCO_TEST(injected, is_named) {
  RELOCO_INJECT(send_point, once(), error::timed_out);
  RELOCO_CHECK_OK(send());
}

RELOCO_TEST_EVERY_FAULT(good_faults, are_all_survived) {
  RELOCO_FAULT_EXPECT(send());
  RELOCO_FAULT_EXPECT(send());
  RELOCO_FAULT_VALUE(const int one, result<int>(1));
  RELOCO_CHECK_EQ(one, 1);
  RELOCO_FAULT_MUST_SHOW();
}

RELOCO_TEST_EVERY_FAULT(crash, in_a_round) {
  reloco::vector<int> v(t.allocator());
  (void)v.try_push_back(1);
  RELOCO_CHECK_EQ(v[0], 1); // without a look at the error
}
