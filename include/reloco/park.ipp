// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file park.ipp @brief Out-of-line body of detail::current_thread_parker
 * and the thread-local slot behind it (see park.hpp). Included from
 * park.hpp itself, inside namespace reloco, only when
 * RELOCO_SHARED_PROVIDE_DEFINITIONS is 1 (see reloco/detail/compat.hpp).
 * Never included directly.
 *
 * Under RELOCO_SHARED the slot is therefore instantiated only in the
 * RELOCO_SHARED_BUILD translation unit: every module reaches the calling
 * thread's one parker through the exported function, instead of each
 * shared object caching its own.
 */

namespace detail {

/** @brief Tag of the per-thread parker slot. */
struct current_thread_parker_tag {};

/** @brief The calling thread's cached parker. */
using current_thread_parker_slot = tls_provider<shared_ptr<parker>, current_thread_parker_tag>;

RELOCO_API shared_ptr<parker> current_thread_parker() noexcept {
  auto slot = current_thread_parker_slot::get();
  RELOCO_ASSERT(slot.has_value(), "this_thread: parker TLS slot allocation failed");
  shared_ptr<parker> &existing = slot.value();
  if (existing)
    return shared_ptr<parker>(existing);
  auto created = try_create_combined_shared<parker>();
  RELOCO_ASSERT(created.has_value(), "this_thread: parker allocation failed");
  const auto set_result = current_thread_parker_slot::set(shared_ptr<parker>(*created));
  RELOCO_ASSERT(set_result.has_value(), "this_thread: parker TLS slot allocation failed");
  return shared_ptr<parker>(*created);
}

} // namespace detail
