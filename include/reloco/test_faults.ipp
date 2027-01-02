// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_faults.ipp
 * @brief The bodies of test_faults.hpp. Included by test_faults.hpp only, see RELOCO_SHARED_PROVIDE_DEFINITIONS in
 * detail/compat.hpp.
 */

#include "random.hpp"

namespace reloco::test::detail {

RELOCO_API void injection_state::operator()(bool &fails, error &why, const fault_site &site) const noexcept {
  if (t_.faults().is_paused()) {
    return;
  }
  const std::uint64_t call = std::uint64_t{calls_.fetch_add(1, std::memory_order_acq_rel)} + 1;
  if (!choice_.calls.has(call)) {
    return;
  }
  // A generator for each call: so what happens depends on the seed and the number of the call, and on nothing else.
  splitmix64 random(t_.round().seed ^ ::reloco::detail::rotl64(call, 32));
  if (choice_.part < choice_.of && uniform_below(random, choice_.of) >= choice_.part) {
    return;
  }
  if (choice_.condition.has_value() && !(*choice_.condition)()) {
    return;
  }
  fails = true;
  why = why_.value_or(why);
  happened_.store(true, std::memory_order_release);
  t_.faults().fail_now(site.tag, why, call_location{site.file, site.line});
}

RELOCO_API void injection_state::check() const noexcept {
  // A fault of the round may have ended the test before it came here. One that the test has chosen is no excuse.
  const fault_range failing = t_.round().failing;
  const bool ended_before = failing.count != 0 && t_.faults().steps() >= failing.first;
  if (happened_.load(std::memory_order_acquire) || choice_.may_be_unused || t_.failed() || t_.skipped() ||
      ended_before) {
    return;
  }
  t_.never_happened(where_);
}

} // namespace reloco::test::detail
