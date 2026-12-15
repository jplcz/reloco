// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// A counting allocator that fails on demand, and a value type that counts its live instances, for the container
// harnesses: after every operation, failed or not, the container must match its model, and once it is gone nothing
// may be left allocated or alive.

#include "fuzz_common.hpp"

#include <reloco/allocator.hpp>

#include <cstdlib>

namespace reloco_fuzz {

struct failing_allocator_tag {};

/** @brief Allocations not yet freed, and whether the next allocation fails. */
struct allocator_state {
  long outstanding = 0;
  bool fail_next = false;
};

inline allocator_state alloc_state;

/** @brief Counts the live instances, so a leaked or doubly destroyed element shows. */
struct tracked {
  static inline long live = 0;
  std::uint32_t value = 0;

  explicit tracked(std::uint32_t v) noexcept : value(v) { ++live; }
  tracked(const tracked &o) noexcept : value(o.value) { ++live; }
  tracked(tracked &&o) noexcept : value(o.value) { ++live; }
  tracked &operator=(const tracked &) noexcept = default;
  tracked &operator=(tracked &&) noexcept = default;
  ~tracked() { --live; }
};

} // namespace reloco_fuzz

template <> struct reloco::allocator_traits<reloco_fuzz::failing_allocator_tag> {
  using context_type = void;
  static reloco::result<reloco::mem_block> allocate(std::size_t bytes, std::size_t alignment) noexcept {
    if (reloco_fuzz::alloc_state.fail_next) {
      reloco_fuzz::alloc_state.fail_next = false;
      return reloco::unexpected(reloco::error::allocation_failed);
    }
    void *p = alignment <= alignof(std::max_align_t) ? std::malloc(bytes == 0 ? 1 : bytes) : nullptr;
    if (p == nullptr) {
      return reloco::unexpected(reloco::error::allocation_failed);
    }
    ++reloco_fuzz::alloc_state.outstanding;
    return reloco::mem_block{p, bytes};
  }
  static void deallocate(void *p, std::size_t) noexcept {
    --reloco_fuzz::alloc_state.outstanding;
    std::free(p);
  }
};
