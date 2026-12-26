// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file uring_files.hpp
 * @brief Files registered with an `io_uring` reactor (Linux 5.19): requests on them skip looking the descriptor up and
 * counting its use, which shows on connections with many small requests.
 *
 * @code
 * io::uring_file_table table;
 * (void)table.open(r, 256);                          // slots; one table per reactor
 * auto file = table.add(fd);                         // result<uring_file>: the slot, freed when it dies
 * op.start(request::recv(*file, buf), handler);      // any request takes it in place of a descriptor
 * @endcode
 *
 * The table holds the file open by itself: `fd` may be closed once it was added. A request already started keeps its
 * file even if the `uring_file` dies. Descriptor operations (`fd_ops.hpp`, `async_fd.hpp`) take descriptors only.
 *
 * Empty unless `RELOCO_IO_HAS_URING_STREAMS`.
 */

#include "uring_platform.hpp"

#if RELOCO_IO_HAS_URING_STREAMS

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../send_sync.hpp"
#include "../value_ptr.hpp"
#include "posix.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace reloco::io {

class uring_file_table;

/** @brief A slot of a `uring_file_table`, freed when this is destroyed. */
class [[nodiscard]] RELOCO_POINTER uring_file {
public:
  uring_file(uring_file &&other) noexcept : table_(std::exchange(other.table_, nullptr)), index_(other.index_) {}
  uring_file &operator=(uring_file &&other) noexcept {
    if (this != &other) {
      reset();
      table_ = std::exchange(other.table_, nullptr);
      index_ = other.index_;
    }
    return *this;
  }
  uring_file(const uring_file &) = delete;
  uring_file &operator=(const uring_file &) = delete;
  ~uring_file() { reset(); }

  // Implicit, so that requests take it as they take a descriptor.
  operator uring_fd() const noexcept { // NOLINT(google-explicit-constructor)
    RELOCO_ASSERT(static_cast<bool>(table_), "io: uring_file used after being moved from");
    return uring_fd::registered(index_);
  }

private:
  friend class uring_file_table;
  uring_file(const uring_file_table &table RELOCO_LIFETIMEBOUND, unsigned index) noexcept
      : table_(std::addressof(table)), index_(index) {}
  RELOCO_API void reset() noexcept;

  value_ptr<const uring_file_table> table_;
  unsigned index_;
};

/** @brief The registered files of one reactor. Must outlive its `uring_file`s, and be destroyed before the reactor. */
class uring_file_table {
public:
  /** @brief The most slots a table can have. */
  static constexpr unsigned max_files = 1024;

  uring_file_table() noexcept = default;
  uring_file_table(const uring_file_table &) = delete;
  uring_file_table &operator=(const uring_file_table &) = delete;
  ~uring_file_table() { close(); }

  /** @brief Makes a table of @p slots empty slots. `busy` if the reactor has a table already, `invalid_argument` for 0
   * or more than `max_files` slots, `unsupported_operation` on an older kernel. */
  template <unsigned Entries, typename Threading>
  [[nodiscard]] result<void>
  open(const basic_reactor<basic_uring_platform<Entries>, Threading> &r RELOCO_LIFETIME_CAPTURE_BY_THIS,
       unsigned slots) noexcept {
    return open_on(r.backend().ring, slots);
  }
  /** @brief Gives the table up. Every `uring_file` must be gone. */
  RELOCO_API void close() noexcept;

  /** @brief Puts the open descriptor @p fd into a free slot; `capacity_exceeded` without one. */
  [[nodiscard]] RELOCO_API result<uring_file> add(int fd) const noexcept RELOCO_LIFETIMEBOUND;

private:
  friend class uring_file;
  static constexpr unsigned word_bits = 64;
  struct used_slots {
    array<std::uint64_t, max_files / word_bits> words{};
  };

  RELOCO_API result<void> open_on(const detail::uring_ring &ring RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                  unsigned slots) noexcept;
  RELOCO_API void remove(unsigned index) const noexcept;
  RELOCO_API result<void> put(unsigned index, int fd) const noexcept;

  value_ptr<const detail::uring_ring> ring_{};
  unsigned slots_{0};
  RELOCO_UNSAFE("the lock itself: locking changes it, from any thread, and it synchronizes its own state")
  mutable posix_sync::mutex lock_{};
  RELOCO_UNSAFE("which slots are taken: changed only under lock_") mutable used_slots used_ {};
};

} // namespace reloco::io

namespace reloco {

template <>
struct RELOCO_UNSAFE("the free slots are guarded by the table's lock, and the kernel serializes the changes to the "
                     "ring's table; open and close are not const") is_sync<io::uring_file_table> : std::true_type {};
template <>
struct RELOCO_UNSAFE("a slot number and a borrow of the Sync table") is_send<io::uring_file> : std::true_type {};
template <>
struct RELOCO_UNSAFE("a slot number and a borrow of the Sync table; shared access only reads the number")
    is_sync<io::uring_file> : std::true_type {};

} // namespace reloco

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "uring_files.ipp"
#endif

#endif // RELOCO_IO_HAS_URING_STREAMS
