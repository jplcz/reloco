// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// std-interop-file: std::thread::id/std::this_thread::get_id() are used
// deliberately here as the only portable, allocation-free thread identity
// available regardless of the active RELOCO_MUTEX_BACKEND_* backend.
/** @file mutex_common.ipp @brief Out-of-line bodies for
 * error_checking_mutex (see mutex.hpp), which is defined once regardless
 * of the active RELOCO_MUTEX_BACKEND_* backend. Included from mutex.hpp
 * itself, guarded on RELOCO_SHARED_PROVIDE_DEFINITIONS (see
 * reloco/detail/compat.hpp). Never included directly. */

RELOCO_API result<void> error_checking_mutex::lock() const & noexcept {
  const auto self = std::this_thread::get_id();
  if (owner_.load(std::memory_order_relaxed) == self)
    return reloco::unexpected(error::deadlock);
  mutex_.lock();
  owner_.store(self, std::memory_order_release);
  return {};
}

RELOCO_API result<void> error_checking_mutex::unlock() const & noexcept {
  if (owner_.load(std::memory_order_acquire) != std::this_thread::get_id())
    return reloco::unexpected(error::invalid_owner);
  owner_.store(std::thread::id{}, std::memory_order_relaxed);
  RELOCO_UNSAFE("owner_ named this thread (checked above), so this thread holds mutex_") { mutex_.unlock(); }
  return {};
}

RELOCO_API bool error_checking_mutex::try_lock() const & noexcept {
  const auto self = std::this_thread::get_id();
  if (owner_.load(std::memory_order_relaxed) == self)
    return false;
  if (!mutex_.try_lock())
    return false;
  owner_.store(self, std::memory_order_release);
  return true;
}
