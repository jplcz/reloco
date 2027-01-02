// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file shared_memory.hpp
 * @brief Memory that processes share by name (`shm_open`) or by descriptor (`memfd_create`), for memory_map.hpp to map,
 * and `sealed_memory`, which nobody can change. Empty unless `RELOCO_HAS_POSIX_OS`.
 *
 * @code
 * auto shm = reloco::posix::create_shared_memory(name, 4096); // name is "/my-app"
 * auto map = reloco::shared_memory_map_mut::map_file(shm->borrow());
 * @endcode
 */

#include "syscall.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../memory_map.hpp"
#include <cstddef>
#include <cstdint>
#include <sys/mman.h>
#include <sys/stat.h>
#include <utility>

namespace reloco::posix {

namespace detail {

// POSIX leaves names without a leading slash, or with a second one, to the system.
[[nodiscard]] inline bool is_shared_memory_name(string_view name) noexcept {
  return is_c_text(name) && name.size() > 1 && name.starts_with('/') && !name.substr(1).contains('/');
}

} // namespace detail

/** @brief Removes the name; the memory lives on while a process has it open or mapped. */
inline result<void> unlink_shared_memory(const string &name) noexcept {
  if (!detail::is_shared_memory_name(name.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
  RELOCO_UNSAFE("the name is NUL-terminated and outlives the call") {
    return detail::check(::shm_unlink(name.unsafe_c_str()));
  }
}

/**
 * @brief Creates @p size zeroed bytes of shared memory called @p name, a `/` and then no other;
 * `error::already_exists` if the name is taken. It lasts until `unlink_shared_memory`, even after the process ends.
 *
 * macOS rounds the size up to whole pages, and `map_file(fd)` then maps all of them; `map_file(fd, 0, size)` maps
 * @p size bytes everywhere.
 */
[[nodiscard]] inline result<owned_c_fd> create_shared_memory(const string &name, std::uint64_t size,
                                                             unsigned permissions = 0600) noexcept {
  if (!detail::is_shared_memory_name(name.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
  RELOCO_FAULT_FAIL(fault::shared_memory_open, error::too_many_open_files);
  int fd = -1;
  RELOCO_UNSAFE("the name is NUL-terminated and outlives the call") {
    fd = ::shm_open(name.unsafe_c_str(), O_RDWR | O_CREAT | O_EXCL, static_cast<mode_t>(permissions));
  }
  result<owned_c_fd> memory = [&]() noexcept {
    RELOCO_UNSAFE("fd was just created, or is negative with errno set") { return detail::adopt(fd); }
  }();
  if (!memory) {
    return memory;
  }
  if (const result<void> sized = memory->borrow().set_size(size); !sized) {
    (void)unlink_shared_memory(name);
    return reloco::unexpected(sized.error());
  }
  return memory;
}

/** @brief Opens the shared memory called @p name, for writing too if @p writable. */
[[nodiscard]] inline result<owned_c_fd> open_shared_memory(const string &name, bool writable) noexcept {
  if (!detail::is_shared_memory_name(name.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
  RELOCO_FAULT_FAIL(fault::shared_memory_open, error::too_many_open_files);
  RELOCO_UNSAFE("the name is NUL-terminated and outlives the call, and the descriptor is new") {
    return detail::adopt(::shm_open(name.unsafe_c_str(), writable ? O_RDWR : O_RDONLY, 0));
  }
}

#if defined(MFD_ALLOW_SEALING) && defined(F_ADD_SEALS)
/** @brief `1` where `create_memory_file` and `sealed_memory` exist (Linux, FreeBSD). */
#define RELOCO_HAS_SEALED_MEMORY 1

/**
 * @brief A nameless file of @p size zeroed bytes in memory (`memfd_create`), gone when its last descriptor and mapping
 * are. @p label only shows up in debugging tools.
 */
[[nodiscard]] inline result<owned_c_fd> create_memory_file(const string &label, std::uint64_t size) noexcept {
  if (!detail::is_c_text(label.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
  RELOCO_FAULT_FAIL(fault::shared_memory_open, error::too_many_open_files);
  int fd = -1;
  RELOCO_UNSAFE("the label is NUL-terminated and outlives the call") {
    fd = ::memfd_create(label.unsafe_c_str(), MFD_CLOEXEC | MFD_ALLOW_SEALING);
  }
  result<owned_c_fd> memory = [&]() noexcept {
    RELOCO_UNSAFE("fd was just created, or is negative with errno set") { return detail::adopt(fd); }
  }();
  if (!memory) {
    return memory;
  }
  if (const result<void> sized = memory->borrow().set_size(size); !sized) {
    return reloco::unexpected(sized.error());
  }
  return memory;
}

/**
 * @brief A memory file that no process can write to or resize any more.
 *
 * The system enforces that, so unlike other files it can be mapped as spans in safe code, and touching the mapping
 * never raises `SIGBUS`. Send the descriptor to another process, which checks it with `from_fd`, to share data
 * without either having to trust the other.
 */
class sealed_memory {
public:
  /**
   * @brief Seals @p memory, made by `create_memory_file`, for good. `error::busy` while it is mapped as writable
   * shared memory; the descriptor is closed if this fails.
   */
  [[nodiscard]] static result<sealed_memory> seal(owned_c_fd memory) noexcept {
    const int fd = memory.borrow().as_raw();
    if (const result<void> r = detail::check(::fcntl(fd, F_ADD_SEALS, wanted | F_SEAL_SEAL)); !r) {
      return reloco::unexpected(r.error());
    }
    return from_fd(std::move(memory));
  }

  /**
   * @brief Takes @p memory if it is sealed already; otherwise closes it and fails with `error::permission_denied`, or
   * with `error::invalid_argument` if it is not a memory file.
   */
  [[nodiscard]] static result<sealed_memory> from_fd(owned_c_fd memory) noexcept {
    const int seals = ::fcntl(memory.borrow().as_raw(), F_GET_SEALS);
    if (seals < 0) {
      return reloco::unexpected(from_errno(errno));
    }
    if ((seals & wanted) != wanted) {
      return reloco::unexpected(error::permission_denied);
    }
    return sealed_memory(std::move(memory));
  }

  /** @brief Maps all of it. The mapping does not need this object to stay. */
  [[nodiscard]] result<memory_map> map() const noexcept {
    RELOCO_UNSAFE("the seals stop every process from writing to the file") {
      return memory_map::map_file(memory_.borrow());
    }
  }

  /** @brief Maps @p size bytes from @p offset; `error::out_of_range` if it ends before them. */
  [[nodiscard]] result<memory_map> map(std::uint64_t offset, std::size_t size) const noexcept {
    RELOCO_UNSAFE("the seals stop every process from writing to the file") {
      return memory_map::map_file(memory_.borrow(), offset, size);
    }
  }

  /** @brief The descriptor, to pass to another process. */
  [[nodiscard]] c_fd borrow() const noexcept RELOCO_LIFETIMEBOUND { return memory_.borrow(); }

private:
  static constexpr int wanted = F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW;

  explicit sealed_memory(owned_c_fd &&memory) noexcept : memory_(std::move(memory)) {}

  owned_c_fd memory_;
};
#else
#define RELOCO_HAS_SEALED_MEMORY 0
#endif

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
