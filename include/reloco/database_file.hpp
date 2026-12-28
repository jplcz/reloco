// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file database_file.hpp
 * @brief A file as the device of `database.hpp`.
 *
 * @code
 * reloco::fd_open_options options;
 * options.read = options.write = options.create = true;
 * auto file = reloco::owned_c_fd::open(path, options);
 * reloco::database_file disk(std::move(*file), 1ULL << 30);     // it grows up to this size
 * auto db = reloco::database<reloco::database_file>::open(std::move(disk), memory);
 * @endcode
 *
 * If the disk has less space than the file may use, `checkpoint`, `put` or `commit` fails when it is full, and what was
 * committed stays. To be sure that a new file is there after a loss of power, sync its directory too.
 */

#include "c_fd.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco {

/** @brief Owns the file, which must be open for reading and writing. `System` is that of `c_fd.hpp`. */
template <typename System> class basic_database_file {
public:
  basic_database_file(basic_owned_c_fd<System> file, std::uint64_t most) noexcept
      : file_(std::move(file)), capacity_(most) {}

  [[nodiscard]] std::uint64_t capacity() const noexcept { return capacity_; }
  [[nodiscard]] result<void> read(std::uint64_t at, span<std::byte> out) noexcept {
    while (!out.empty()) {
      const auto n = file_.borrow().read_at(at, out);
      if (!n) {
        return reloco::unexpected(n.error());
      }
      if (*n == 0) { // behind the end
        out.fill(std::byte{0});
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
  [[nodiscard]] result<void> write(std::uint64_t at, span<const std::byte> data) noexcept {
    return file_.borrow().write_all_at(at, data);
  }
  [[nodiscard]] result<void> sync() noexcept { return file_.borrow().sync_data(); }

private:
  basic_owned_c_fd<System> file_;
  std::uint64_t capacity_;
};

#if RELOCO_HAS_POSIX_FD
using database_file = basic_database_file<posix_fd_system>;
#endif

} // namespace reloco
