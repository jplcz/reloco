// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lsm_file.hpp
 * @brief A file as the memory of `lsm_store.hpp`.
 *
 * @code
 * reloco::fd_open_options options;
 * options.read = options.write = options.create = true;
 * auto file = reloco::owned_c_fd::open(path, options);
 * reloco::lsm_file disk(std::move(*file), 1 << 20, 4096);       // up to 4096 sectors of 1 MiB
 * auto store = reloco::lsm_store<reloco::lsm_file>::open(std::move(disk), settings, alloc);
 * @endcode
 *
 * The file grows as its sectors are used, and is opened again with the same two numbers. If the disk is full before
 * that, the store fails and has to be opened again; what was written stays. To be sure that a new file is there after a
 * loss of power, sync its directory too. Only one store may use it at a time; see `file_lock`.
 */

#include "c_fd.hpp"
#include "detail/flash_access.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "span.hpp"

#include <cstddef>
#include <utility>

namespace reloco {

/** @brief Owns the file, which must be open for reading and writing. `System` is that of `c_fd.hpp`. */
template <typename System> class basic_lsm_file {
public:
  basic_lsm_file(basic_owned_c_fd<System> file, std::size_t sector_size, std::size_t sectors) noexcept
      : file_(std::move(file)) {
    shape_.sector_size = sector_size;
    shape_.sector_count = sectors;
  }

  [[nodiscard]] flash_geometry geometry() const noexcept { return shape_; }
  [[nodiscard]] result<void> read(std::size_t at, span<std::byte> out) noexcept {
    while (!out.empty()) {
      const auto n = file_.borrow().read_at(at, out);
      if (!n) {
        return reloco::unexpected(n.error());
      }
      if (*n == 0) { // behind the end
        out.fill(shape_.erased);
        break;
      }
      if (*n > out.size()) {
        return reloco::unexpected(error::io_error);
      }
      out = out.subspan(*n);
      at += *n;
    }
    return {};
  }
  [[nodiscard]] result<void> program(std::size_t at, span<const std::byte> data) noexcept {
    return file_.borrow().write_all_at(at, data);
  }
  /** @brief What was there is written over. */
  [[nodiscard]] result<void> erase(std::size_t) noexcept { return {}; }
  [[nodiscard]] result<void> sync() noexcept { return file_.borrow().sync_data(); }

private:
  basic_owned_c_fd<System> file_;
  flash_geometry shape_;
};

#if RELOCO_HAS_POSIX_FD
using lsm_file = basic_lsm_file<posix_fd_system>;
#endif

} // namespace reloco
