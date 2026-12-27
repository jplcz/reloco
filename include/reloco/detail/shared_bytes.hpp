// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file shared_bytes.hpp
 * @brief Access to bytes that something outside this program's control may be changing: each byte is one relaxed
 * atomic access, so an overlapping write gives a mix of old and new bytes and never undefined behaviour.
 */

#include "../lifetime.hpp"
#include "../span.hpp"

#include <atomic>
#include <cstddef>

namespace reloco::detail {

// Other processes may access the bytes at the same time, so each is accessed atomically. Whole words would be faster,
// but accesses of different sizes to the same bytes would race.
static_assert(sizeof(std::atomic<unsigned char>) == 1 && std::atomic<unsigned char>::is_always_lock_free,
              "shared mappings need plain bytes as lock-free atomics");

RELOCO_UNSAFE("callers pass out.size() mapped bytes that are only accessed atomically")
inline void load_shared_bytes(std::byte *from, span<std::byte> out) noexcept {
  RELOCO_UNSAFE("this function's contract: callers pass out.size() mapped bytes that are only accessed atomically") {
    const auto *cells = reinterpret_cast<const std::atomic<unsigned char> *>(from);
    for (std::byte &b : out) {
      b = static_cast<std::byte>(cells->load(std::memory_order_relaxed));
      ++cells;
    }
  }
}

RELOCO_UNSAFE("callers pass bytes.size() writable mapped bytes that are only accessed atomically")
inline void store_shared_bytes(std::byte *to, span<const std::byte> bytes) noexcept {
  RELOCO_UNSAFE(
      "this function's contract: callers pass bytes.size() writable mapped bytes that are only accessed atomically") {
    auto *cells = reinterpret_cast<std::atomic<unsigned char> *>(to);
    for (const std::byte b : bytes) {
      cells->store(static_cast<unsigned char>(b), std::memory_order_relaxed);
      ++cells;
    }
  }
}

} // namespace reloco::detail
