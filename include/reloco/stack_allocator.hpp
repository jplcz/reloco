// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "allocator.hpp"
#include "detail/compat.hpp"
#include "detail/sanitizer.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include <cstddef>
#include <memory>

RELOCO_BEGIN_UNSAFE_BUFFER_USAGE

// Unsafe by design: bump allocation inside a caller-provided buffer requires pointer arithmetic on raw addresses.
// Exempt from reloco-tidy memory-safety rules; callers see the typed, checked API.
RELOCO_BEGIN_UNSAFE_CODE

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
  RELOCO_LT(buffer) std::byte *buffer;
  std::size_t capacity;
  std::size_t offset = 0;

  RELOCO_SANITIZER_CONSTEXPR stack_allocator_context(void *ptr RELOCO_LIFETIME_CAPTURE_BY_THIS RELOCO_LT(buffer),
                                                     std::size_t size) noexcept
      : buffer(static_cast<std::byte *>(ptr)), capacity(size) {
    detail::poison_memory_region(buffer, capacity);
  }

  /**
   * @brief Resets the allocator back to the beginning of the buffer.
   * All previously allocated blocks are invalidated.
   */
  RELOCO_SANITIZER_CONSTEXPR void reset() noexcept {
    detail::poison_memory_region(buffer, offset);
    offset = 0;
  }
};

/**
 * @brief Traits specialization binding the stack allocator logic to its tag.
 */
template <> struct allocator_traits<stack_allocator_tag> {
  using context_type = stack_allocator_context;

  [[nodiscard]] static RELOCO_API result<mem_block> allocate(value_ref<context_type> ctx, std::size_t bytes,
                                                             std::size_t alignment) noexcept;

  static void deallocate(value_ref<context_type>, void *, std::size_t) noexcept {
    // Stack allocator doesn't free individual blocks. Reclaimed via reset() on the context.
  }

  [[nodiscard]] static RELOCO_API result<std::size_t>
  expand_in_place(value_ref<context_type> ctx, void *ptr, std::size_t old_size, std::size_t new_size) noexcept;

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

} // namespace reloco

RELOCO_END_UNSAFE_BUFFER_USAGE

RELOCO_END_UNSAFE_CODE
