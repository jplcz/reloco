// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "allocator.hpp"
#include "cell.hpp"
#include "detail/compat.hpp"
#include "detail/sanitizer.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include <cstddef>
#include <memory>

namespace reloco {

/**
 * @brief Tag identifying the stack allocator backend.
 */
struct RELOCO_EXPORT stack_allocator_tag {};

/**
 * @brief Context state for the stack allocator.
 *
 * When AddressSanitizer/Valgrind support is active (see
 * reloco/detail/sanitizer.hpp), the whole buffer starts out poisoned and
 * `allocate()`/`expand_in_place()` only unpoison the prefix handed out so
 * far; `reset()` re-poisons it before rewinding, so a stale pointer into a
 * block invalidated by a prior `reset()` is caught as a use-after-reset
 * bug instead of silently reading/writing still-mapped memory.
 */
struct RELOCO_EXPORT RELOCO_POINTER stack_allocator_context {
  std::byte *buffer;
  std::size_t capacity;
  cell<std::size_t> offset{0}; ///< Bumped through shared access, as bumpalo's `Cell` (so the context is not Sync)

  RELOCO_UNSAFE("callers pass size bytes of writable memory at ptr that nothing else uses while the context lives")
  RELOCO_SANITIZER_CONSTEXPR stack_allocator_context(void *ptr RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                                     std::size_t size) noexcept
      : buffer(nullptr), capacity(size) {
    RELOCO_UNSAFE("the caller passes size bytes of writable memory at ptr that nothing else uses") {
      buffer = static_cast<std::byte *>(ptr);
    }
    detail::poison_memory_region(buffer, capacity);
  }

  /**
   * @brief Resets the allocator back to the beginning of the buffer.
   * All previously allocated blocks are invalidated.
   */
  RELOCO_SANITIZER_CONSTEXPR void reset() noexcept {
    detail::poison_memory_region(buffer, offset.get());
    offset.set(0);
  }
};

/**
 * @brief Traits specialization binding the stack allocator logic to its tag.
 */
template <> struct allocator_traits<stack_allocator_tag> {
  using context_type = stack_allocator_context;

  RELOCO_UNSAFE("callers free the block exactly once, through this allocator")
  [[nodiscard]] static RELOCO_API result<mem_block> allocate(value_ref<const context_type> ctx, std::size_t bytes,
                                                             std::size_t alignment) noexcept;

  RELOCO_UNSAFE("callers pass a block this allocator returned, with its size, and do not use it afterwards")
  static void deallocate(value_ref<const context_type>, void *, std::size_t) noexcept {
    // Stack allocator doesn't free individual blocks. Reclaimed via reset() on the context.
  }

  [[nodiscard]] RELOCO_UNSAFE(
      "callers pass a live block this allocator returned, with its current size") static RELOCO_API
      result<std::size_t> expand_in_place(value_ref<const context_type> ctx, void *ptr, std::size_t old_size,
                                          std::size_t new_size) noexcept;

  // NOTE: `reallocate` and `advise` are intentionally omitted.
  // allocator_ref::can_reallocate() and can_advise() will detect their absence
  // at compile time and return false / unsupported_operation seamlessly.
};

/**
 * @brief Owning wrapper for the stack allocator.
 *
 * Usage:
 * @code
 *   alignas(std::max_align_t) std::byte buffer[1024];
 *   reloco::stack_allocator arena(reloco::stack_allocator_context(buffer, sizeof(buffer)));
 *
 *   auto vec = reloco::vector<int>::try_allocate(arena.ref());
 *
 *   // Reset the entire arena to reclaim memory
 *   arena.context()->reset();
 * @endcode
 */
using stack_allocator = allocator<stack_allocator_tag>;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "stack_allocator.ipp"
#endif

/** @brief Not Sync: its offset changes through shared access with no lock. Its `ref()` is unsafe. */
template <>
struct RELOCO_UNSAFE("a negative impl: it states what the derivation finds, for the C++ trait too")
    is_sync<stack_allocator_context> : std::false_type {};

} // namespace reloco
