// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file tls_slot_vector.ipp @brief Out-of-line members of
 * detail::tls_slot_table and the hosted tls_local_state_traits<void> (see
 * tls_slot_vector.hpp). Included from that header, inside namespace
 * reloco, guarded on RELOCO_SHARED_PROVIDE_DEFINITIONS. Never included
 * directly.
 *
 * Under RELOCO_SHARED the process-wide slot table and the per-thread slot
 * vector pointer exist only in the RELOCO_SHARED_BUILD translation unit, so
 * every module draws slot indices from, registers destructors in, and finds
 * the calling thread's vector through the same state. */

namespace detail {

RELOCO_API std::size_t tls_slot_table::register_slot(tls_destroy_fn destroy) noexcept {
  RELOCO_UNSAFE("lock_ is this table's own lock; it is unlocked below, once, on the only path out") { lock_.lock(); }
  const std::size_t index = count_.load(std::memory_order_relaxed);
  RELOCO_ASSERT(index < RELOCO_TLS_MAX_SLOTS,
                "reloco::tls_slot_table::register_slot: RELOCO_TLS_MAX_SLOTS exceeded -- define a bigger "
                "RELOCO_TLS_MAX_SLOTS before including <reloco/tls_slot_vector.hpp>");
  RELOCO_UNSAFE("index was checked to be below the table's capacity above") { destroy_fns_[index] = destroy; }
  // Release-store publishes destroy_fns_[index] (and every earlier
  // slot's, transitively) to any thread that subsequently observes the
  // new slot_count() via an acquire load below.
  count_.store(index + 1, std::memory_order_release);
  RELOCO_UNSAFE("lock_ was locked by this call at its start") { lock_.unlock(); }
  return index;
}

RELOCO_API std::size_t tls_slot_table::slot_count() noexcept { return count_.load(std::memory_order_acquire); }

RELOCO_API tls_destroy_fn tls_slot_table::destroy_for(std::size_t index) noexcept {
  RELOCO_ASSERT(index < slot_count(), "reloco::tls_slot_table::destroy_for: index out of range");
  RELOCO_UNSAFE("index was checked to be below the table's capacity above") { return destroy_fns_[index]; }
}

} // namespace detail

#if !defined(RELOCO_KERNEL)
RELOCO_API void *tls_local_state_traits<void>::get() noexcept { return ptr_; }

// The type-erased slot value of the void specialisation.
RELOCO_API void tls_local_state_traits<void>::set(void *ptr RELOCO_REQUIRE_STATIC) noexcept { ptr_ = ptr; }
#endif
