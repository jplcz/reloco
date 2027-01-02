// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file locked_memory.hpp
 * @brief `locked_memory`: memory for secrets, never swapped out and wiped at the end. Empty unless
 * `RELOCO_HAS_POSIX_OS`.
 */

#include "syscall.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../memory_map.hpp"
#include "../secure_wipe.hpp"
#include "../span.hpp"
#include <cstddef>
#include <sys/mman.h>
#include <utility>

namespace reloco::posix {

/**
 * @brief Zeroed memory locked into RAM (`mlock`), so it does not reach swap, and wiped before it is unmapped.
 *
 * On Linux it is left out of core dumps too. It has pages of its own, and a process may lock only so much
 * (`RLIMIT_MEMLOCK`), so keep the secrets of a program in few of these. Suspending to disk still writes all of RAM,
 * and a child made by `fork` gets a copy that is not locked.
 */
class RELOCO_OWNER locked_memory {
public:
  /**
   * @brief Maps and locks @p size bytes. `error::allocation_failed`, `error::try_again` or `error::permission_denied`
   * when they cannot be locked, by the limit or for lack of memory.
   */
  [[nodiscard]] static result<locked_memory> create(std::size_t size) noexcept {
    result<memory_map_mut> map = memory_map_mut::anonymous(size);
    if (!map) {
      return reloco::unexpected(map.error());
    }
    if (!map->empty()) {
      RELOCO_FAULT_FAIL(fault::memory_lock, error::allocation_failed);
      const span<std::byte> bytes = map->as_span();
      RELOCO_UNSAFE("bytes are pages of the live mapping; neither call changes them") {
        if (::mlock(bytes.data(), bytes.size()) != 0) {
          return reloco::unexpected(from_errno(errno));
        }
#if defined(MADV_DONTDUMP)
        if (::madvise(bytes.data(), bytes.size(), MADV_DONTDUMP) != 0) {
          return reloco::unexpected(from_errno(errno));
        }
#endif
      }
    }
    return locked_memory(std::move(*map));
  }

  locked_memory(locked_memory &&) noexcept = default;
  locked_memory &operator=(locked_memory &&other) noexcept {
    if (this != &other) {
      wipe();
      map_ = std::move(other.map_);
    }
    return *this;
  }
  locked_memory(const locked_memory &) = delete;
  locked_memory &operator=(const locked_memory &) = delete;
  ~locked_memory() { wipe(); } // unmapping unlocks

  [[nodiscard]] std::size_t size() const noexcept { return map_.size(); }
  [[nodiscard]] bool empty() const noexcept { return map_.empty(); }

  /** @brief The bytes; empty when moved from. */
  [[nodiscard]] span<std::byte> as_span() & noexcept RELOCO_LIFETIMEBOUND { return map_.as_span(); }
  [[nodiscard]] span<const std::byte> as_span() const & noexcept RELOCO_LIFETIMEBOUND { return map_.as_span(); }
  [[nodiscard]] span<const std::byte> as_span() const && = delete;

  /** @brief Overwrites the bytes with zeros, in a way the compiler does not remove. */
  void wipe() noexcept {
    const span<std::byte> bytes = map_.as_span();
    RELOCO_UNSAFE("bytes is the live, writable mapping") { secure_wipe(bytes.data(), bytes.size()); }
  }

private:
  explicit locked_memory(memory_map_mut &&map) noexcept : map_(std::move(map)) {}

  memory_map_mut map_;
};

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
