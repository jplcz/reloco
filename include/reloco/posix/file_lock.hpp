// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file file_lock.hpp
 * @brief `file_lock`: an advisory lock on a whole file, held while the object lives. Empty unless
 * `RELOCO_HAS_POSIX_OS`.
 */

#include "syscall.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../optional.hpp"
#include "../optional_ref.hpp"
#include <sys/file.h>
#include <utility>

namespace reloco::posix {

/**
 * @brief An advisory lock on a file (`flock`), released by the destructor.
 *
 * Any number of shared locks, or one exclusive lock, can be held at a time. Only programs that ask for the lock notice
 * it; reading and writing are not prevented. The lock belongs to the open file, so descriptors made by `try_clone` or
 * inherited by a child share it, while opening the path again does not. Closing some other descriptor for the file does
 * not drop it, as it would a lock made with `fcntl`.
 *
 * It borrows the file exclusively, so the same open file cannot be locked twice; use it through `file()` meanwhile.
 */
class RELOCO_POINTER [[nodiscard]] file_lock {
public:
  /** @brief Waits until no one else holds a lock. */
  static result<file_lock> exclusive(owned_c_fd &file RELOCO_LIFETIMEBOUND) noexcept { return lock(file, LOCK_EX); }
  /** @brief Waits until no one else holds an exclusive lock. */
  static result<file_lock> shared(owned_c_fd &file RELOCO_LIFETIMEBOUND) noexcept { return lock(file, LOCK_SH); }
  /** @brief As `exclusive`, but fails with `error::try_again` instead of waiting. */
  static result<file_lock> try_exclusive(owned_c_fd &file RELOCO_LIFETIMEBOUND) noexcept {
    return lock(file, LOCK_EX | LOCK_NB);
  }
  /** @brief As `shared`, but fails with `error::try_again` instead of waiting. */
  static result<file_lock> try_shared(owned_c_fd &file RELOCO_LIFETIMEBOUND) noexcept {
    return lock(file, LOCK_SH | LOCK_NB);
  }

  file_lock(file_lock &&other) noexcept : file_(std::exchange(other.file_, nullopt)) {}
  file_lock &operator=(file_lock &&) = delete;
  file_lock(const file_lock &) = delete;
  file_lock &operator=(const file_lock &) = delete;
  ~file_lock() {
    if (file_ && *file_) {
      (void)::flock(file_->borrow().as_raw(), LOCK_UN);
    }
  }

  /** @brief The locked file; asserts that this object was not moved from. */
  [[nodiscard]] c_fd file() const noexcept RELOCO_LIFETIMEBOUND { return file_->borrow(); }

private:
  explicit file_lock(owned_c_fd &file RELOCO_LIFETIMEBOUND) noexcept : file_(file) {}

  static result<file_lock> lock(owned_c_fd &file RELOCO_LIFETIMEBOUND, int operation) noexcept {
    RELOCO_FAULT_FAIL(fault::file_lock, error::resource_exhausted);
    const int fd = file.borrow().as_raw();
    if (const result<void> r = detail::check(detail::retry([&]() noexcept { return ::flock(fd, operation); })); !r) {
      return reloco::unexpected(r.error());
    }
    return file_lock(file);
  }

  optional<owned_c_fd &> file_; // empty once moved from
};

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
