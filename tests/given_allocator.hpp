// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Allocators that count their blocks, to see whether something takes its memory from the allocator that it was given.
#pragma once

#include <reloco/allocator.hpp>

#include <atomic>
#include <cstddef>
#include <cstdlib>

/** One of several allocators. */
template <int Which> struct given_tag {};
/** How many blocks it gave. */
template <int Which> inline std::atomic<int> blocks_given{0};
/** How many it may still give before it fails; below 0: any number. */
template <int Which> inline std::atomic<int> blocks_left{-1};

template <int Which> struct reloco::allocator_traits<given_tag<Which>> {
  using context_type = void;
  static reloco::result<reloco::mem_block> allocate(std::size_t bytes, std::size_t alignment) noexcept {
    if (blocks_left<Which> == 0) {
      return reloco::unexpected(reloco::error::allocation_failed);
    }
    if (blocks_left<Which> > 0) {
      --blocks_left<Which>;
    }
    RELOCO_UNSAFE("a test allocator over malloc: it returns null for alignments malloc cannot give") {
      void *p = alignment <= alignof(std::max_align_t) ? std::malloc(bytes == 0 ? 1 : bytes) : nullptr;
      if (p == nullptr) {
        return reloco::unexpected(reloco::error::allocation_failed);
      }
      ++blocks_given<Which>;
      return reloco::mem_block{p, bytes};
    }
  }
  static void deallocate(void *p, std::size_t) noexcept {
    RELOCO_UNSAFE("p came from this allocator's malloc and is freed once") { std::free(p); }
  }
};

template <int Which> [[nodiscard]] reloco::allocator_ref given_allocator() noexcept {
  return reloco::allocator_ref(given_tag<Which>{});
}
