// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// Compiles every public reloco header under each supported C++ standard.
// Used by RELOCO_BUILD_HEADER_CHECKS and scripts/check-unsafe-buffer-usage.sh.

#include <reloco/allocator.hpp>
#include <reloco/any.hpp>
#include <reloco/array.hpp>
#include <reloco/atomic_context.hpp>
#include <reloco/atomic_ops.hpp>
#include <reloco/barrier.hpp>
#include <reloco/bucket_allocator.hpp>
#include <reloco/bucket_growth.hpp>
#include <reloco/byte_cursor.hpp>
#include <reloco/bytes.hpp>
#include <reloco/call_location.hpp>
#include <reloco/channel.hpp>
#include <reloco/checked.hpp>
#include <reloco/checked_value.hpp>
#include <reloco/circular_list.hpp>
#include <reloco/collection_view.hpp>
#include <reloco/commit.hpp>
#include <reloco/concepts.hpp>
#include <reloco/condvar.hpp>
#include <reloco/construction_helpers.hpp>
#include <reloco/container_ref.hpp>
#include <reloco/container_ref_std.hpp>
#include <reloco/coroutine.hpp>
#include <reloco/def_function_ref.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/digraph.hpp>
#include <reloco/duration.hpp>
#include <reloco/endian.hpp>
#include <reloco/epoch.hpp>
#include <reloco/error.hpp>
#include <reloco/error_std.hpp>
#include <reloco/expected.hpp>
#include <reloco/external_vector.hpp>
#include <reloco/fault_injection.hpp>
#include <reloco/fault_injection_patterns.hpp>
#include <reloco/fixed_int.hpp>
#include <reloco/fixed_point.hpp>
#include <reloco/flat_hash_map.hpp>
#include <reloco/flat_hash_set.hpp>
#include <reloco/flat_map.hpp>
#include <reloco/flat_set.hpp>
#include <reloco/function.hpp>
#include <reloco/function_ref.hpp>
#include <reloco/futex.hpp>
#include <reloco/guarded_mutex.hpp>
#include <reloco/heap_allocator.hpp>
#include <reloco/hint.hpp>
#include <reloco/inline_flat_map.hpp>
#include <reloco/inline_flat_set.hpp>
#include <reloco/inline_string.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/inplace_function.hpp>
#include <reloco/instant.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/intrusive_c_list.hpp>
#include <reloco/intrusive_c_list_head.hpp>
#include <reloco/intrusive_c_slist.hpp>
#include <reloco/intrusive_c_stailq.hpp>
#include <reloco/intrusive_c_tailq.hpp>
#include <reloco/intrusive_hash_table.hpp>
#include <reloco/intrusive_iteration.hpp>
#include <reloco/iterator.hpp>
#include <reloco/keyed_intrusive_registry.hpp>
#include <reloco/lazy_lock.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/list.hpp>
#include <reloco/lru_cache.hpp>
#include <reloco/malloc_allocator.hpp>
#include <reloco/map.hpp>
#include <reloco/masked_byte_region.hpp>
#include <reloco/masked_pointer.hpp>
#include <reloco/mutex.hpp>
#include <reloco/obfuscated_string.hpp>
#include <reloco/once.hpp>
#include <reloco/once_lock.hpp>
#include <reloco/optional.hpp>
#include <reloco/packed_bits.hpp>
#include <reloco/park.hpp>
#include <reloco/per_cpu_provider.hpp>
#include <reloco/per_cpu_slot.hpp>
#include <reloco/pool_allocator.hpp>
#include <reloco/relocatable.hpp>
#include <reloco/rvalue_safety.hpp>
#include <reloco/rw_lock.hpp>
#include <reloco/scope.hpp>
#include <reloco/secure_vector.hpp>
#include <reloco/secure_wipe.hpp>
#include <reloco/send_sync.hpp>
#include <reloco/seqlock.hpp>
#include <reloco/set.hpp>
#include <reloco/shared_ptr.hpp>
#include <reloco/slist.hpp>
#include <reloco/span.hpp>
#include <reloco/spin_lock.hpp>
#include <reloco/stack_allocator.hpp>
#include <reloco/stailq.hpp>
#include <reloco/string.hpp>
#include <reloco/string_view.hpp>
#include <reloco/tailq.hpp>
#include <reloco/tamper.hpp>
#include <reloco/thread.hpp>
#include <reloco/tls_provider.hpp>
#include <reloco/tls_slot.hpp>
#include <reloco/tls_slot_vector.hpp>
#include <reloco/tree_map.hpp>
#include <reloco/tree_set.hpp>
#include <reloco/tuple.hpp>
#include <reloco/type_id.hpp>
#include <reloco/uninit.hpp>
#include <reloco/unique_polymorphic_ptr.hpp>
#include <reloco/unique_ptr.hpp>
#include <reloco/value_ptr.hpp>
#include <reloco/value_ref.hpp>
#include <reloco/variant.hpp>
#include <reloco/vector.hpp>
#include <reloco/wait_group.hpp>

#include <reloco/alignment.hpp>
#include <reloco/atomic_ring_buffer.hpp>
#include <reloco/binary_heap.hpp>
#include <reloco/boost_intrusive_adapter.hpp>
// The boost_intrusive_safe_* overlays hard-require Boost, which is an optional dependency.
#if defined(__has_include)
#if __has_include(<boost/intrusive/list.hpp>)
#define RELOCO_HEADER_CHECK_HAS_BOOST 1
#endif
#endif
#ifdef RELOCO_HEADER_CHECK_HAS_BOOST
#include <reloco/boost_intrusive_safe_avl_set_hook.hpp>
#include <reloco/boost_intrusive_safe_bs_set_hook.hpp>
#include <reloco/boost_intrusive_safe_interval_avl_set.hpp>
#include <reloco/boost_intrusive_safe_interval_bs_set.hpp>
#include <reloco/boost_intrusive_safe_interval_list.hpp>
#include <reloco/boost_intrusive_safe_list.hpp>
#include <reloco/boost_intrusive_safe_list_hook.hpp>
#include <reloco/boost_intrusive_safe_set_hook.hpp>
#include <reloco/boost_intrusive_safe_unordered_set_hook.hpp>
#endif // RELOCO_HEADER_CHECK_HAS_BOOST
#include <reloco/boxed_slice.hpp>
#include <reloco/cell.hpp>
#include <reloco/contiguous_iterator.hpp>
#include <reloco/cow.hpp>
#include <reloco/deferred_allocator.hpp>
#include <reloco/error_errno.hpp>
#include <reloco/fallible_singleton.hpp>
#include <reloco/fmt.hpp>
#include <reloco/function_ptr_adapter.hpp>
#include <reloco/gdb_printers.hpp>
#include <reloco/inline_vec_deque.hpp>
#include <reloco/intrusive_ptr.hpp>
#include <reloco/intrusive_rbtree.hpp>
#include <reloco/intrusive_splay_tree.hpp>
#include <reloco/lock_tags.hpp>
#include <reloco/mem.hpp>
#include <reloco/non_zero.hpp>
#include <reloco/ordering.hpp>
#include <reloco/outline_vec_deque.hpp>
#include <reloco/outline_vector.hpp>
#include <reloco/owner_from_member.hpp>
#include <reloco/packed_header.hpp>
#include <reloco/rc.hpp>
#include <reloco/relocatable_std.hpp>
#include <reloco/reloco_config.hpp>
#include <reloco/reloco_extern.hpp>
#include <reloco/ring_buffer.hpp>
#include <reloco/saturating.hpp>
#include <reloco/scope_guard.hpp>
#include <reloco/shared_lock.hpp>
#include <reloco/sso_flat_map.hpp>
#include <reloco/sso_flat_set.hpp>
#include <reloco/sso_string.hpp>
#include <reloco/sso_vec_deque.hpp>
#include <reloco/sso_vector.hpp>
#include <reloco/unique_lock.hpp>
#include <reloco/vec_deque.hpp>
#include <reloco/wrapping.hpp>

#include <reloco/detail/assert.hpp>
#include <reloco/detail/compat.hpp>
#include <reloco/detail/flat_container_base.hpp>
#include <reloco/detail/flat_hash_base.hpp>
#include <reloco/detail/intrusive_bst_base.hpp>
#include <reloco/detail/lock_location_traits.hpp>
#include <reloco/detail/node_base.hpp>
#include <reloco/detail/rbtree_base.hpp>
#include <reloco/detail/sanitizer.hpp>
#include <reloco/detail/string_ops_base.hpp>
#include <reloco/detail/tree_base.hpp>
#include <reloco/detail/type_metadata.hpp>
#include <reloco/detail/type_operations.hpp>
#include <reloco/detail/vector_base.hpp>

#ifndef _MSC_VER
#include <reloco/speculation_defense.hpp>
#endif

// The kernel framework requires C++20 or newer.
#if __cplusplus >= 202002L
#include <reloco/kernel/kernel.hpp>
#endif
