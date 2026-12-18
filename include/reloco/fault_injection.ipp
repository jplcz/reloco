// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file fault_injection.ipp @brief Out-of-line bodies for the
 * shared-stack design's non-template parts: the root-slot accessors
 * detail::fault_root_head and detail::fault_root_set_head, and the
 * signature comparison detail::fault_signature_matches (see
 * fault_injection.hpp). Included from fault_injection.hpp itself, inside
 * namespace reloco, only when RELOCO_ENABLE_FAULT_INJECTION is defined,
 * the shared-stack design is in effect (RELOCO_FAULT_INJECTION_UNLIMITED_TLS
 * == 0, always the case under RELOCO_SHARED) and
 * RELOCO_SHARED_PROVIDE_DEFINITIONS is 1 (see reloco/detail/compat.hpp).
 * Never included directly.
 *
 * Under RELOCO_SHARED the root slot below is therefore instantiated only in
 * the RELOCO_SHARED_BUILD translation unit: every module of the program
 * reaches the one per-thread stack through these two exported functions,
 * instead of each shared object getting its own private copy of the slot.
 */

namespace detail {

/** @brief Tag identifying the single, program-wide thread-local slot
 * every `fault_injector`, for every `Tag`, shares -- see
 * fault_injection.hpp's "Storage" section for why this framework spends
 * only one TLS slot in total, rather than one per fault-point `Tag`. */
struct fault_root_tag {};

/** @brief The single, program-wide thread-local slot: holds the head of
 * this thread's intrusive stack of currently active `fault_injector`s
 * (type-erased as `void *`, `nullptr` if none), across every `Tag`.
 * Always pointer-sized, so `tls_provider<void *, fault_root_tag>` always
 * resolves to its zero-allocation raw-pointer specialization, on every
 * `RELOCO_TLS_MODEL`. */
using fault_root_slot = tls_provider<void *, fault_root_tag>;

RELOCO_API fault_node *fault_root_head() noexcept {
  auto current = fault_root_slot::get();
  RELOCO_ASSERT(current.has_value(), "reloco::fault_injection: TLS slot unavailable");
  RELOCO_UNSAFE("the root slot holds null or the head node this thread set, which is live (injectors pop in order)") {
    return static_cast<fault_node *>(tls_slot_value(*current));
  }
}

RELOCO_API void fault_root_set_head(fault_node *head) noexcept {
  auto stored = fault_root_slot::set(static_cast<void *>(head));
  RELOCO_ASSERT(stored.has_value(), "reloco::fault_injection: TLS slot unavailable");
}

RELOCO_API bool fault_signature_matches(span<const type_id> have, span<const type_id> want) noexcept {
  if (have.size() != want.size())
    return false;
  for (std::size_t i = 0; i < have.size(); ++i) {
    if (have[i] != want[i])
      return false;
  }
  return true;
}

} // namespace detail
