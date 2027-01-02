// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file memory_map.hpp
 * @brief Memory mappings that unmap themselves, over a system traits struct; `memory_map`, `memory_map_mut`,
 * `shared_memory_map` and `shared_memory_map_mut` use POSIX `mmap`.
 *
 * What a mapping hands out depends on who else can change its bytes:
 *
 * | Type | Memory | Access |
 * |---|---|---|
 * | `memory_map` | read-only, not changed by anyone | `span<const std::byte>` |
 * | `memory_map_mut` | writable, only through this object | `span<std::byte>` |
 * | `shared_memory_map` | read-only here, others may change it | copies out |
 * | `shared_memory_map_mut` | writable here and elsewhere | copies in and out |
 *
 * A span promises that nothing else writes the bytes while it is borrowed. Private anonymous memory keeps that
 * promise, so `memory_map_mut::anonymous` is safe. A file cannot: any process may write to it, and even a private
 * mapping may show such writes in pages not yet copied. Mapping a file as spans is therefore unsafe, as in Rust's
 * `memmap2`, and the caller vouches for the file. The shared types need no such promise: they never lend out a
 * reference, and copy the bytes with relaxed atomic accesses, so mapping a file with them is safe.
 *
 * @code
 * auto file = reloco::owned_c_fd::open(path, reloco::fd_open_options::read_only());
 * auto map = reloco::shared_memory_map::map_file(file->borrow());
 * reloco::array<std::byte, 16> header{};
 * auto ok = map->read(0, header); // error::out_of_bounds past the end
 * @endcode
 *
 * Mapping a file checks that the range lies within the file as it is then. If the file is truncated later, touching a
 * page past the new end raises `SIGBUS`, which ends the process unless it handles the signal; no check here can
 * prevent that. A mapping does not keep the descriptor: it may be closed right after.
 *
 * Every system call goes through `System`, which reports failure in its `result`, as in c_fd.hpp:
 *
 * @code
 * struct my_map_system {
 *   using fd_system = my_fd_system; // whose basic_c_fd names files
 *   // The page size, a power of two.
 *   static std::size_t page_size() noexcept;
 *   // The size of a regular file; an error for anything else.
 *   static reloco::result<std::uint64_t> file_size(int fd) noexcept;
 *   // A new mapping of length > 0 zeroed bytes, or of the file's bytes from offset, a multiple of the page size.
 *   static reloco::result<std::byte *> map_anonymous(std::size_t length, reloco::map_protection protection,
 *                                                    reloco::map_sharing sharing) noexcept;
 *   static reloco::result<std::byte *> map_file(int fd, std::uint64_t offset, std::size_t length,
 *                                               reloco::map_protection protection,
 *                                               reloco::map_sharing sharing) noexcept;
 *   // These four take pages of a live mapping, base being page-aligned, and may be RELOCO_UNSAFE.
 *   static reloco::result<void> unmap(std::byte *base, std::size_t length) noexcept;
 *   static reloco::result<void> protect(std::byte *base, std::size_t length, reloco::map_protection p) noexcept;
 *   static reloco::result<void> sync(std::byte *base, std::size_t length, bool wait) noexcept;
 *   static reloco::result<void> advise(std::byte *base, std::size_t length, reloco::map_advice advice) noexcept;
 * };
 * @endcode
 *
 * `posix_map_system` and the four aliases exist only with `RELOCO_HAS_POSIX_MMAP` (see `detail/compat.hpp`).
 */

#include "c_fd.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "detail/shared_bytes.hpp"
#include "error.hpp"
#include "fault_points.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

#if RELOCO_HAS_POSIX_MMAP
#include "error_errno.hpp"
#include <cerrno>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace reloco {

/** @brief What the pages of a mapping allow. */
enum class map_protection : unsigned char { read_only, read_write };

/** @brief Whether writes reach the file and other processes (`shared`) or stay in this mapping (`private_copy`). */
enum class map_sharing : unsigned char { private_copy, shared };

/** @brief How the program will use a mapping. Hints only: none of them changes the contents. */
enum class map_advice : unsigned char { normal, sequential, random, will_need };

namespace detail {

/**
 * @brief The mapping behind each public type: owns whole pages, and remembers which bytes of them were asked for.
 *
 * Length 0, which `mmap` rejects, is an empty region that maps nothing.
 */
template <typename System>
class RELOCO_OWNER RELOCO_SEND RELOCO_SYNC
RELOCO_UNSAFE("const members change no field, only make system calls about the pages") mapped_region {
public:
  [[nodiscard]] static result<mapped_region> anonymous(std::size_t size, map_sharing sharing) noexcept {
    if (size == 0) {
      return mapped_region(nullptr, 0, 0);
    }
    if (size > max_size) {
      return reloco::unexpected(error::allocation_failed);
    }
    RELOCO_FAULT_FAIL(fault::memory_map, error::allocation_failed);
    const result<std::byte *> base = System::map_anonymous(size, map_protection::read_write, sharing);
    if (!base) {
      return reloco::unexpected(base.error());
    }
    return mapped_region(*base, 0, size);
  }

  /** @brief Maps from @p offset to the end of the file. */
  [[nodiscard]] static result<mapped_region> file_from(int fd, std::uint64_t offset, map_protection protection,
                                                       map_sharing sharing) noexcept {
    const result<std::uint64_t> file_size = System::file_size(fd);
    if (!file_size) {
      return reloco::unexpected(file_size.error());
    }
    if (offset > *file_size) {
      return reloco::unexpected(error::out_of_range);
    }
    if (*file_size - offset > max_size) {
      return reloco::unexpected(error::file_too_large);
    }
    return file_pages(fd, offset, static_cast<std::size_t>(*file_size - offset), protection, sharing);
  }

  /** @brief Maps @p size bytes from @p offset, all of which must be within the file. */
  [[nodiscard]] static result<mapped_region> file_range(int fd, std::uint64_t offset, std::size_t size,
                                                        map_protection protection, map_sharing sharing) noexcept {
    const result<std::uint64_t> file_size = System::file_size(fd);
    if (!file_size) {
      return reloco::unexpected(file_size.error());
    }
    if (offset > *file_size || size > *file_size - offset) {
      return reloco::unexpected(error::out_of_range);
    }
    if (size > max_size) {
      return reloco::unexpected(error::file_too_large);
    }
    return file_pages(fd, offset, size, protection, sharing);
  }

  mapped_region(mapped_region &&other) noexcept
      : base_(std::exchange(other.base_, nullptr)), lead_(std::exchange(other.lead_, 0)),
        size_(std::exchange(other.size_, 0)) {}
  mapped_region &operator=(mapped_region &&other) noexcept {
    if (this != &other) {
      (void)unmap();
      base_ = std::exchange(other.base_, nullptr);
      lead_ = std::exchange(other.lead_, 0);
      size_ = std::exchange(other.size_, 0);
    }
    return *this;
  }
  mapped_region(const mapped_region &) = delete;
  mapped_region &operator=(const mapped_region &) = delete;
  ~mapped_region() { (void)unmap(); }

  [[nodiscard]] std::size_t size() const noexcept { return size_; }

  /** @brief The first byte asked for; null when empty. */
  [[nodiscard]] std::byte *data() const noexcept RELOCO_LIFETIMEBOUND {
    if (base_ == nullptr) {
      return nullptr;
    }
    RELOCO_UNSAFE("lead_ + size_ bytes are mapped at base_") { return base_ + lead_; }
  }

  [[nodiscard]] bool contains(std::size_t offset, std::size_t count) const noexcept {
    return offset <= size_ && count <= size_ - offset;
  }

  result<void> unmap() noexcept {
    std::byte *const base = std::exchange(base_, nullptr);
    const std::size_t length = std::exchange(lead_, 0) + std::exchange(size_, 0);
    if (base == nullptr) {
      return {};
    }
    RELOCO_UNSAFE("base and length are the mapping this object made, and it no longer refers to it") {
      return System::unmap(base, length);
    }
  }

  RELOCO_UNSAFE("callers replace the type that lends out the bytes by one that allows what protection does")
  result<void> protect(map_protection protection) noexcept {
    RELOCO_UNSAFE("this function's contract: callers replace the type that lends out the bytes by one that allows what "
                  "protection does") {
      if (base_ == nullptr) {
        return {};
      }
      return System::protect(base_, lead_ + size_, protection);
    }
  }

  result<void> sync(std::size_t offset, std::size_t count, bool wait) const noexcept {
    if (!contains(offset, count)) {
      return reloco::unexpected(error::out_of_bounds);
    }
    if (count == 0) {
      return {};
    }
    const std::size_t first = lead_ + offset;
    const std::size_t before = first % System::page_size();
    RELOCO_UNSAFE("the range is within the mapping, and first - before is the start of its first page") {
      return System::sync(base_ + (first - before), before + count, wait);
    }
  }

  result<void> advise(map_advice advice) const noexcept {
    if (base_ == nullptr) {
      return {};
    }
    RELOCO_UNSAFE("base_ and lead_ + size_ are the live mapping") {
      return System::advise(base_, lead_ + size_, advice);
    }
  }

private:
  // No object may be larger than PTRDIFF_MAX; half of it leaves room for lead_ and page rounding.
  static constexpr std::size_t max_size = static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / 2;

  mapped_region(std::byte *base, std::size_t lead, std::size_t size) noexcept : base_(base), lead_(lead), size_(size) {}

  // The caller checked the range against the file and max_size.
  [[nodiscard]] static result<mapped_region> file_pages(int fd, std::uint64_t offset, std::size_t size,
                                                        map_protection protection, map_sharing sharing) noexcept {
    if (size == 0) {
      return mapped_region(nullptr, 0, 0);
    }
    RELOCO_FAULT_FAIL(fault::memory_map, error::allocation_failed);
    const auto lead = static_cast<std::size_t>(offset % System::page_size());
    const result<std::byte *> base = System::map_file(fd, offset - lead, lead + size, protection, sharing);
    if (!base) {
      return reloco::unexpected(base.error());
    }
    return mapped_region(*base, lead, size);
  }

  std::byte *base_;  // start of the first page; null when nothing is mapped
  std::size_t lead_; // bytes between base_ and the first one asked for
  std::size_t size_;
};

} // namespace detail

template <typename System> class basic_memory_map_mut;

/**
 * @brief Read-only mapped memory, matching `memmap2::Mmap`: a file, or a `basic_memory_map_mut` made read-only.
 *
 * Move-only; the destructor unmaps. A moved-from or unmapped object is empty.
 */
template <typename System>
class RELOCO_OWNER RELOCO_SEND RELOCO_SYNC RELOCO_UNSAFE("const members only read the bytes, which nothing writes")
    basic_memory_map {
public:
  using system_type = System;
  using fd_type = basic_c_fd<typename System::fd_system>;

  /**
   * @brief Maps the whole of @p file, which must be open for reading. `error::unsupported_operation` unless it is a
   * regular file; an empty file gives an empty mapping.
   */
  RELOCO_UNSAFE("callers ensure nothing writes to the file, in any process, while it is mapped")
  [[nodiscard]] static result<basic_memory_map> map_file(fd_type file) noexcept {
    return wrap(region_type::file_from(file.as_raw(), 0, map_protection::read_only, map_sharing::private_copy));
  }

  /**
   * @brief Maps @p size bytes from @p offset, which need not be a multiple of the page size. `error::out_of_range` if
   * the file ends before them.
   */
  RELOCO_UNSAFE("callers ensure nothing writes to the file, in any process, while it is mapped")
  [[nodiscard]] static result<basic_memory_map> map_file(fd_type file, std::uint64_t offset,
                                                         std::size_t size) noexcept {
    return wrap(
        region_type::file_range(file.as_raw(), offset, size, map_protection::read_only, map_sharing::private_copy));
  }

  [[nodiscard]] std::size_t size() const noexcept { return region_.size(); }
  [[nodiscard]] bool empty() const noexcept { return region_.size() == 0; }

  /** @brief The mapped bytes. */
  [[nodiscard]] span<const std::byte> as_span() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the region maps size() readable bytes at data()") {
      return span<const std::byte>(region_.data(), region_.size());
    }
  }
  [[nodiscard]] span<const std::byte> as_span() const && = delete;

  /**
   * @brief Makes the memory writable, consuming this object. Writes to a file mapped by this
   * type's `map_file` stay in memory; those to one mapped by `basic_memory_map_mut::map_file` still reach the file. The
   * memory is unmapped if this fails.
   */
  [[nodiscard]] result<basic_memory_map_mut<System>> make_mut() && noexcept {
    region_type region = std::move(region_);
    RELOCO_UNSAFE("this object gave up the region, and the result lends it out as writable") {
      if (const result<void> r = region.protect(map_protection::read_write); !r) {
        return reloco::unexpected(r.error());
      }
    }
    return basic_memory_map_mut<System>(std::move(region));
  }

  /** @brief Tells the system how the memory will be used. */
  result<void> advise(map_advice advice) const noexcept { return region_.advise(advice); }

  /** @brief Unmaps now, reporting what the destructor would drop; a no-op when empty. */
  result<void> unmap() noexcept { return region_.unmap(); }

private:
  friend class basic_memory_map_mut<System>;
  using region_type = detail::mapped_region<System>;

  explicit basic_memory_map(region_type &&region) noexcept : region_(std::move(region)) {}

  [[nodiscard]] static result<basic_memory_map> wrap(result<region_type> region) noexcept {
    if (!region) {
      return reloco::unexpected(region.error());
    }
    return basic_memory_map(std::move(*region));
  }

  region_type region_;
};

/**
 * @brief Writable mapped memory that only this object accesses, matching `memmap2::MmapMut`.
 *
 * Move-only; the destructor unmaps. A moved-from or unmapped object is empty.
 */
template <typename System>
class RELOCO_OWNER RELOCO_SEND RELOCO_SYNC
RELOCO_UNSAFE("const members only read the bytes; writing needs a non-const object") basic_memory_map_mut {
public:
  using system_type = System;
  using fd_type = basic_c_fd<typename System::fd_system>;

  /** @brief @p size zeroed bytes of new memory, private to this process; it starts on a page boundary. */
  [[nodiscard]] static result<basic_memory_map_mut> anonymous(std::size_t size) noexcept {
    return wrap(region_type::anonymous(size, map_sharing::private_copy));
  }

  /**
   * @brief Maps the whole of @p file, which must be open for reading and writing; writes go to the file (see
   * `flush`). Otherwise as `basic_memory_map::map_file`.
   */
  RELOCO_UNSAFE("callers ensure nothing else reads or writes the file, in any process, while it is mapped")
  [[nodiscard]] static result<basic_memory_map_mut> map_file(fd_type file) noexcept {
    return wrap(region_type::file_from(file.as_raw(), 0, map_protection::read_write, map_sharing::shared));
  }

  /** @brief As `map_file(file)`, for @p size bytes from @p offset. */
  RELOCO_UNSAFE("callers ensure nothing else reads or writes the file, in any process, while it is mapped")
  [[nodiscard]] static result<basic_memory_map_mut> map_file(fd_type file, std::uint64_t offset,
                                                             std::size_t size) noexcept {
    return wrap(region_type::file_range(file.as_raw(), offset, size, map_protection::read_write, map_sharing::shared));
  }

  /** @brief Maps the whole of @p file, which must be open for reading; writes stay in memory (copy on write). */
  RELOCO_UNSAFE("callers ensure nothing writes to the file, in any process, while it is mapped")
  [[nodiscard]] static result<basic_memory_map_mut> map_file_copy(fd_type file) noexcept {
    return wrap(region_type::file_from(file.as_raw(), 0, map_protection::read_write, map_sharing::private_copy));
  }

  /** @brief As `map_file_copy(file)`, for @p size bytes from @p offset. */
  RELOCO_UNSAFE("callers ensure nothing writes to the file, in any process, while it is mapped")
  [[nodiscard]] static result<basic_memory_map_mut> map_file_copy(fd_type file, std::uint64_t offset,
                                                                  std::size_t size) noexcept {
    return wrap(
        region_type::file_range(file.as_raw(), offset, size, map_protection::read_write, map_sharing::private_copy));
  }

  [[nodiscard]] std::size_t size() const noexcept { return region_.size(); }
  [[nodiscard]] bool empty() const noexcept { return region_.size() == 0; }

  /** @brief The mapped bytes. */
  [[nodiscard]] span<std::byte> as_span() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the region maps size() writable bytes at data(), lent out only through this object") {
      return span<std::byte>(region_.data(), region_.size());
    }
  }
  [[nodiscard]] span<const std::byte> as_span() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the region maps size() readable bytes at data()") {
      return span<const std::byte>(region_.data(), region_.size());
    }
  }
  [[nodiscard]] span<const std::byte> as_span() const && = delete;

  /** @brief Makes the memory read-only, consuming this object. It is unmapped if this fails. */
  [[nodiscard]] result<basic_memory_map<System>> make_read_only() && noexcept {
    region_type region = std::move(region_);
    RELOCO_UNSAFE("this object gave up the region, and the result lends it out as read-only") {
      if (const result<void> r = region.protect(map_protection::read_only); !r) {
        return reloco::unexpected(r.error());
      }
    }
    return basic_memory_map<System>(std::move(region));
  }

  /** @brief Writes changes back to the file and waits for that; no effect on memory that is not a file's. */
  result<void> flush() const noexcept { return region_.sync(0, region_.size(), true); }
  /** @brief Flushes @p size bytes from @p offset; `error::out_of_bounds` if they are not all mapped. */
  result<void> flush(std::size_t offset, std::size_t size) const noexcept { return region_.sync(offset, size, true); }
  /** @brief Starts writing changes back, without waiting. */
  result<void> flush_async() const noexcept { return region_.sync(0, region_.size(), false); }

  /** @brief Tells the system how the memory will be used. */
  result<void> advise(map_advice advice) const noexcept { return region_.advise(advice); }

  /** @brief Unmaps now, reporting what the destructor would drop; a no-op when empty. */
  result<void> unmap() noexcept { return region_.unmap(); }

private:
  friend class basic_memory_map<System>;
  using region_type = detail::mapped_region<System>;

  explicit basic_memory_map_mut(region_type &&region) noexcept : region_(std::move(region)) {}

  [[nodiscard]] static result<basic_memory_map_mut> wrap(result<region_type> region) noexcept {
    if (!region) {
      return reloco::unexpected(region.error());
    }
    return basic_memory_map_mut(std::move(*region));
  }

  region_type region_;
};

/**
 * @brief A read-only view of a file that others may be changing.
 *
 * It never lends out a reference to the bytes; `read` copies them, each with a relaxed atomic load. A read that
 * overlaps someone's write may therefore return part old and part new bytes, so check what was copied, not the
 * mapping again. Move-only; the destructor unmaps.
 */
template <typename System>
class RELOCO_SEND RELOCO_SYNC RELOCO_UNSAFE("the bytes are only read, by atomic loads") basic_shared_memory_map {
public:
  using system_type = System;
  using fd_type = basic_c_fd<typename System::fd_system>;

  /**
   * @brief Maps the whole of @p file, which must be open for reading. `error::unsupported_operation` unless it is a
   * regular file; an empty file gives an empty mapping.
   */
  [[nodiscard]] static result<basic_shared_memory_map> map_file(fd_type file) noexcept {
    return wrap(region_type::file_from(file.as_raw(), 0, map_protection::read_only, map_sharing::shared));
  }

  /**
   * @brief Maps @p size bytes from @p offset, which need not be a multiple of the page size. `error::out_of_range` if
   * the file ends before them.
   */
  [[nodiscard]] static result<basic_shared_memory_map> map_file(fd_type file, std::uint64_t offset,
                                                                std::size_t size) noexcept {
    return wrap(region_type::file_range(file.as_raw(), offset, size, map_protection::read_only, map_sharing::shared));
  }

  [[nodiscard]] std::size_t size() const noexcept { return region_.size(); }
  [[nodiscard]] bool empty() const noexcept { return region_.size() == 0; }

  /** @brief Fills @p out from @p offset; `error::out_of_bounds`, copying nothing, if that passes the end. */
  result<void> read(std::size_t offset, span<std::byte> out) const noexcept {
    if (!region_.contains(offset, out.size())) {
      return reloco::unexpected(error::out_of_bounds);
    }
    if (!out.empty()) {
      RELOCO_UNSAFE("the range was checked, and this type only accesses the bytes atomically") {
        detail::load_shared_bytes(region_.data() + offset, out);
      }
    }
    return {};
  }

  /** @brief Tells the system how the memory will be used. */
  result<void> advise(map_advice advice) const noexcept { return region_.advise(advice); }

  /** @brief Unmaps now, reporting what the destructor would drop; a no-op when empty. */
  result<void> unmap() noexcept { return region_.unmap(); }

private:
  using region_type = detail::mapped_region<System>;

  explicit basic_shared_memory_map(region_type &&region) noexcept : region_(std::move(region)) {}

  [[nodiscard]] static result<basic_shared_memory_map> wrap(result<region_type> region) noexcept {
    if (!region) {
      return reloco::unexpected(region.error());
    }
    return basic_shared_memory_map(std::move(*region));
  }

  region_type region_;
};

/**
 * @brief Writable memory shared with other processes: a file, or anonymous memory that children made by `fork` share.
 *
 * As `basic_shared_memory_map`, with `write`. Writing is `const`: the bytes are shared, so threads may read and write
 * them at the same time too. Accesses are relaxed and do not order anything else; synchronize through other means.
 */
template <typename System>
class RELOCO_SEND RELOCO_SYNC RELOCO_UNSAFE("const members change the bytes only by atomic stores")
    basic_shared_memory_map_mut {
public:
  using system_type = System;
  using fd_type = basic_c_fd<typename System::fd_system>;

  /** @brief @p size zeroed bytes of new memory, which child processes share. */
  [[nodiscard]] static result<basic_shared_memory_map_mut> anonymous(std::size_t size) noexcept {
    return wrap(region_type::anonymous(size, map_sharing::shared));
  }

  /**
   * @brief Maps the whole of @p file, which must be open for reading and writing. `error::unsupported_operation`
   * unless it is a regular file; an empty file gives an empty mapping.
   */
  [[nodiscard]] static result<basic_shared_memory_map_mut> map_file(fd_type file) noexcept {
    return wrap(region_type::file_from(file.as_raw(), 0, map_protection::read_write, map_sharing::shared));
  }

  /**
   * @brief Maps @p size bytes from @p offset, which need not be a multiple of the page size. `error::out_of_range` if
   * the file ends before them.
   */
  [[nodiscard]] static result<basic_shared_memory_map_mut> map_file(fd_type file, std::uint64_t offset,
                                                                    std::size_t size) noexcept {
    return wrap(region_type::file_range(file.as_raw(), offset, size, map_protection::read_write, map_sharing::shared));
  }

  [[nodiscard]] std::size_t size() const noexcept { return region_.size(); }
  [[nodiscard]] bool empty() const noexcept { return region_.size() == 0; }

  /** @brief Fills @p out from @p offset; `error::out_of_bounds`, copying nothing, if that passes the end. */
  result<void> read(std::size_t offset, span<std::byte> out) const noexcept {
    if (!region_.contains(offset, out.size())) {
      return reloco::unexpected(error::out_of_bounds);
    }
    if (!out.empty()) {
      RELOCO_UNSAFE("the range was checked, and this type only accesses the bytes atomically") {
        detail::load_shared_bytes(region_.data() + offset, out);
      }
    }
    return {};
  }

  /** @brief Copies @p bytes to @p offset; `error::out_of_bounds`, copying nothing, if that passes the end. */
  result<void> write(std::size_t offset, span<const std::byte> bytes) const noexcept {
    if (!region_.contains(offset, bytes.size())) {
      return reloco::unexpected(error::out_of_bounds);
    }
    if (!bytes.empty()) {
      RELOCO_UNSAFE("the range was checked, the pages are writable, and this type only accesses them atomically") {
        detail::store_shared_bytes(region_.data() + offset, bytes);
      }
    }
    return {};
  }

  /** @brief Writes changes back to the file and waits for that; no effect on memory that is not a file's. */
  result<void> flush() const noexcept { return region_.sync(0, region_.size(), true); }
  /** @brief Flushes @p size bytes from @p offset; `error::out_of_bounds` if they are not all mapped. */
  result<void> flush(std::size_t offset, std::size_t size) const noexcept { return region_.sync(offset, size, true); }
  /** @brief Starts writing changes back, without waiting. */
  result<void> flush_async() const noexcept { return region_.sync(0, region_.size(), false); }

  /** @brief Tells the system how the memory will be used. */
  result<void> advise(map_advice advice) const noexcept { return region_.advise(advice); }

  /** @brief Unmaps now, reporting what the destructor would drop; a no-op when empty. */
  result<void> unmap() noexcept { return region_.unmap(); }

private:
  using region_type = detail::mapped_region<System>;

  explicit basic_shared_memory_map_mut(region_type &&region) noexcept : region_(std::move(region)) {}

  [[nodiscard]] static result<basic_shared_memory_map_mut> wrap(result<region_type> region) noexcept {
    if (!region) {
      return reloco::unexpected(region.error());
    }
    return basic_shared_memory_map_mut(std::move(*region));
  }

  region_type region_;
};

#if RELOCO_HAS_POSIX_MMAP

/** @brief `System` for the mapping types over POSIX `mmap`, `munmap`, `mprotect`, `msync` and `posix_madvise`. */
struct posix_map_system {
  using fd_system = posix_fd_system;

  [[nodiscard]] static std::size_t page_size() noexcept {
    const long size = ::sysconf(_SC_PAGESIZE);
    RELOCO_ASSERT(size > 0, "sysconf(_SC_PAGESIZE) failed");
    return static_cast<std::size_t>(size);
  }

  static result<std::uint64_t> file_size(int fd) noexcept {
    struct stat info = {};
    RELOCO_UNSAFE("fstat fills info") {
      if (::fstat(fd, &info) != 0) {
        return reloco::unexpected(from_errno(errno));
      }
    }
    const auto type = info.st_mode & S_IFMT;
#if defined(__APPLE__)
    // macOS gives shared memory objects no file type at all; mmap refuses anything else that has none.
    const bool mappable = type == S_IFREG || type == 0;
#else
    const bool mappable = type == S_IFREG;
#endif
    if (!mappable) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return static_cast<std::uint64_t>(info.st_size);
  }

  static result<std::byte *> map_anonymous(std::size_t length, map_protection protection,
                                           map_sharing sharing) noexcept {
#if defined(MAP_ANONYMOUS)
    return map(length, protection, sharing_flag(sharing) | MAP_ANONYMOUS, -1, 0);
#else
    return map(length, protection, sharing_flag(sharing) | MAP_ANON, -1, 0);
#endif
  }

  static result<std::byte *> map_file(int fd, std::uint64_t offset, std::size_t length, map_protection protection,
                                      map_sharing sharing) noexcept {
    if (offset > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())) {
      return reloco::unexpected(error::out_of_range);
    }
    return map(length, protection, sharing_flag(sharing), fd, static_cast<off_t>(offset));
  }

  RELOCO_UNSAFE("callers pass a whole live mapping, which nothing uses afterwards")
  static result<void> unmap(std::byte *base, std::size_t length) noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass a whole live mapping, which nothing uses afterwards") {
      return check(::munmap(base, length));
    }
  }

  RELOCO_UNSAFE("callers pass pages of a live mapping, and nothing relies on the access this takes away")
  static result<void> protect(std::byte *base, std::size_t length, map_protection protection) noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass pages of a live mapping, and nothing relies on the access "
                  "this takes away") {
      return check(::mprotect(base, length, protection_flags(protection)));
    }
  }

  RELOCO_UNSAFE("callers pass pages of a live mapping")
  static result<void> sync(std::byte *base, std::size_t length, bool wait) noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass pages of a live mapping") {
      return check(::msync(base, length, wait ? MS_SYNC : MS_ASYNC));
    }
  }

  RELOCO_UNSAFE("callers pass pages of a live mapping")
  static result<void> advise(std::byte *base, std::size_t length, map_advice advice) noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass pages of a live mapping") {
      // posix_madvise returns the error instead of setting errno.
      const int e = ::posix_madvise(base, length, advice_value(advice));
      if (e != 0) {
        return reloco::unexpected(from_errno(e));
      }
      return {};
    }
  }

private:
  static result<std::byte *> map(std::size_t length, map_protection protection, int flags, int fd,
                                 off_t offset) noexcept {
    RELOCO_UNSAFE("without MAP_FIXED, mmap picks unused addresses, so no existing memory is affected") {
      void *const base = ::mmap(nullptr, length, protection_flags(protection), flags, fd, offset);
      if (base == MAP_FAILED) {
        return reloco::unexpected(from_errno(errno));
      }
      return static_cast<std::byte *>(base);
    }
  }

  static result<void> check(int r) noexcept {
    if (r != 0) {
      return reloco::unexpected(from_errno(errno));
    }
    return {};
  }

  static int protection_flags(map_protection protection) noexcept {
    return protection == map_protection::read_write ? PROT_READ | PROT_WRITE : PROT_READ;
  }

  static int sharing_flag(map_sharing sharing) noexcept {
    return sharing == map_sharing::shared ? MAP_SHARED : MAP_PRIVATE;
  }

  static int advice_value(map_advice advice) noexcept {
    switch (advice) {
    case map_advice::sequential:
      return POSIX_MADV_SEQUENTIAL;
    case map_advice::random:
      return POSIX_MADV_RANDOM;
    case map_advice::will_need:
      return POSIX_MADV_WILLNEED;
    case map_advice::normal:
      break;
    }
    return POSIX_MADV_NORMAL;
  }
};

/** @brief Read-only POSIX mapped memory. */
using memory_map = basic_memory_map<posix_map_system>;
/** @brief Writable POSIX mapped memory, accessed only through this object. */
using memory_map_mut = basic_memory_map_mut<posix_map_system>;
/** @brief A read-only POSIX mapping of a file others may change. */
using shared_memory_map = basic_shared_memory_map<posix_map_system>;
/** @brief A writable POSIX mapping shared with other processes. */
using shared_memory_map_mut = basic_shared_memory_map_mut<posix_map_system>;

#endif // RELOCO_HAS_POSIX_MMAP

} // namespace reloco
