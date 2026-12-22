// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file read_to_end.hpp
 * @brief The loop behind `c_file::read_to_end` and `c_fd::read_to_end` (Rust's `Read::read_to_end`). */

#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../span.hpp"
#include "../vector.hpp"
#include <cstddef>
#include <type_traits>

namespace reloco::detail {

/**
 * Appends everything @p read yields to @p out until it reads 0 (the end), returning how many bytes were appended.
 * Each read goes straight into the vector's spare capacity, which doubles when full, as Rust's `read_to_end` does:
 * no buffer in between and no copy. `error::interrupted` is retried. On an error what was read stays in @p out.
 */
template <typename T, typename Read> result<std::size_t> read_to_end(vector<T> &out, Read read) noexcept {
  static_assert(sizeof(T) == 1 && std::is_trivially_copyable_v<T> && std::is_trivially_default_constructible_v<T>,
                "read_to_end: a vector of bytes (std::byte, char, unsigned char, std::uint8_t)");
  constexpr std::size_t first_chunk = 8 * 1024;
  const std::size_t start = out.size();
  for (;;) {
    if (out.capacity() == out.size()) {
      const std::size_t grow = out.size() < first_chunk ? first_chunk : out.size(); // doubling
      if (auto r = out.try_reserve(out.size() + grow); !r) {
        return unexpected(r.error());
      }
    }
    const std::size_t at = out.size();
    span<T> tail;
    RELOCO_UNSAFE("the new elements are filled by read below and truncated to what it wrote before anything reads "
                  "them") {
      result<span<T>> grown = out.try_append_for_overwrite(out.capacity() - at);
      if (!grown) {
        return unexpected(grown.error());
      }
      tail = *grown;
    }
    const result<std::size_t> n = read(tail.as_writable_bytes());
    const std::size_t got = n ? (*n < tail.size() ? *n : tail.size()) : 0;
    out.truncate(at + got);
    if (!n) {
      if (n.error() == error::interrupted) {
        continue;
      }
      return unexpected(n.error());
    }
    if (got == 0) {
      return out.size() - start;
    }
  }
}

} // namespace reloco::detail
