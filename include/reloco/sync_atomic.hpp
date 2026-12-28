// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sync_atomic.hpp
 * @brief `sync_atomic<T>` and `sync_fence`: `std::atomic<T>` and `std::atomic_thread_fence`, or those of the model
 * checker (`model.hpp`) in a test that defines `RELOCO_MODEL_CHECK`.
 *
 * Use them in lock-free code that such a test should check. Everywhere else they are the standard ones: the same
 * types, not wrappers.
 */

#include <atomic>

#if defined(RELOCO_MODEL_CHECK)
#include "detail/model/atomic.hpp"
#endif

namespace reloco {

#if defined(RELOCO_MODEL_CHECK)
template <typename T> using sync_atomic = model::atomic<T>;
inline void sync_fence(std::memory_order order) noexcept { model::fence(order); }
#else
/** @brief `std::atomic<T>`, except under the model checker. */
template <typename T> using sync_atomic = std::atomic<T>;
/** @brief `std::atomic_thread_fence`, except under the model checker. */
inline void sync_fence(std::memory_order order) noexcept { std::atomic_thread_fence(order); }
#endif

} // namespace reloco
