// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_fault_plan.ipp
 * @brief The bodies of test_fault_plan.hpp. Included by test_fault_plan.hpp only, see RELOCO_SHARED_PROVIDE_DEFINITIONS
 * in detail/compat.hpp.
 */

namespace reloco::test {

RELOCO_API result<void> fault_plan::step(const char *RELOCO_STATIC_STR what, error why,
                                         call_location_ref where) const noexcept {
  if (pauses_.load(std::memory_order_acquire) != 0) {
    return {};
  }
  const std::uint64_t number = steps_.fetch_add(1, std::memory_order_acq_rel) + 1;
  if (!failing_.has(number)) {
    return {};
  }
  note(fault{number, what, why, where});
  return unexpected(why);
}

RELOCO_API void fault_plan::fail_now(const char *RELOCO_STATIC_STR what, error why,
                                     call_location_ref where) const noexcept {
  note(fault{steps(), what, why, where});
}

RELOCO_API void fault_plan::note(const fault &one) const noexcept {
  {
    const auto first = first_.lock();
    if (!first->has_value()) {
      *first = one;
    }
  }
  faults_.fetch_add(1, std::memory_order_acq_rel);
}

RELOCO_API optional<fault> fault_plan::first_fault() const noexcept { return *first_.lock(); }

RELOCO_API allocator_ref faulty_memory::ref() const noexcept { return allocator_ref(faulty_memory_tag{}, *this); }

} // namespace reloco::test
