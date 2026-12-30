// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file tlsf_allocator.hpp
 * @brief `reloco::tlsf_allocator`: general-purpose allocation in bounded time (Two-Level Segregated Fit).
 *
 * TLSF (Masmano, Ripoll, Crespo and Real) keeps free blocks in size classes indexed by two bitmaps. Allocation and
 * freeing each take a fixed number of steps no matter how many blocks exist, with no searching and no list walks,
 * and freed blocks merge with free neighbours at once, which keeps fragmentation low. That bounded cost is why
 * real-time and embedded systems use it where a general `malloc` is unsuitable: in interrupt-adjacent code, in
 * audio and control loops, or as a kernel's general heap over a fixed region.
 *
 * Memory comes from pools:
 * - `add_pool(span)` hands the allocator a region you own (a static buffer, a memory-mapped region); it is used in
 *   place and never freed by the allocator.
 * - A context built with an upstream allocator also grows by itself: when no free block fits, it takes another pool
 *   of at least `grow_size` bytes from the upstream, and returns those pools when it is destroyed or `release()`d.
 *
 * Each allocation carries a header of two pointers. Alignments up to `alignof(std::max_align_t)` cost nothing extra;
 * larger power-of-two alignments are served by splitting off the padding as a free block. `reallocate` and
 * `expand_in_place` grow into a free neighbour when there is one. The context is not thread-safe: guard it with a
 * lock if several threads share it. Moving it is allowed while nothing is allocated through an `allocator_ref` taken
 * before the move.
 *
 * @code
 * alignas(std::max_align_t) static std::byte heap_memory[256 * 1024];
 * reloco::tlsf_allocator heap{reloco::tlsf_allocator_context()};
 * (void)heap.context()->add_pool(heap_memory);
 * auto v = reloco::vector<int>(heap.ref());
 * @endcode
 */

#include "allocator.hpp"
#include "array.hpp"
#include "bit_ops.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

namespace reloco {

struct tlsf_allocator_tag {};

namespace detail {

/** @brief Block header. `next_free`/`prev_free` live in the payload and are valid only while the block is free. */
struct tlsf_block {
  tlsf_block *prev_phys; ///< The block just before this one in its pool, or null for a pool's first block.
  std::size_t size;      ///< Payload bytes (a multiple of the alignment unit), bit 0 set while free.
  tlsf_block *next_free;
  tlsf_block *prev_free;
};

/** @brief Start of every pool: links the pools so owned ones can be returned upstream. */
struct tlsf_pool {
  tlsf_pool *next;
  std::size_t bytes; ///< The whole region, as given or as allocated upstream.
  bool owned;        ///< Allocated from the upstream (and so returned to it).
};

} // namespace detail

/** @brief TLSF allocator state: free lists, bitmaps and pools. Move-only. */
class RELOCO_EXPORT RELOCO_OWNER tlsf_allocator_context {
public:
  /** @brief Alignment every allocation gets at no extra cost, and the granularity of block sizes. */
  static constexpr std::size_t unit = alignof(std::max_align_t) > 2 * sizeof(void *) ? alignof(std::max_align_t)
                                                                                     : 2 * sizeof(void *);
  /** @brief Bytes of header before every allocation. */
  static constexpr std::size_t header_size = (2 * sizeof(void *) + unit - 1) / unit * unit;
  /** @brief Smallest payload a block can have: room for the free-list links. */
  static constexpr std::size_t min_block = (2 * sizeof(void *) + unit - 1) / unit * unit;
  /** @brief Bytes of every pool spent on bookkeeping (pool header and end marker). */
  static constexpr std::size_t pool_overhead =
      (sizeof(detail::tlsf_pool) + unit - 1) / unit * unit + header_size + header_size + unit;

  /** @brief A context that only uses pools given to `add_pool`. */
  tlsf_allocator_context() noexcept = default;

  /** @brief A context that also takes pools of at least @p grow_size bytes from @p upstream when it runs out. */
  explicit tlsf_allocator_context(allocator_ref upstream RELOCO_LIFETIMEBOUND,
                                  std::size_t grow_size = 64 * 1024) noexcept
      : upstream_(upstream), grow_size_(grow_size < 4096 ? 4096 : grow_size) {}

  tlsf_allocator_context(tlsf_allocator_context &&other) noexcept { take(other); }
  tlsf_allocator_context &operator=(tlsf_allocator_context &&other) noexcept {
    if (this != &other) {
      release();
      take(other);
    }
    return *this;
  }
  tlsf_allocator_context(const tlsf_allocator_context &) = delete;
  tlsf_allocator_context &operator=(const tlsf_allocator_context &) = delete;

  ~tlsf_allocator_context() { release(); }

  /**
   * @brief Adds @p memory as a pool. The allocator uses it in place until destroyed or `release()`d; the caller
   * keeps ownership. `error::invalid_argument` if it is too small to hold a block.
   */
  [[nodiscard]] RELOCO_API result<void> add_pool(span<std::byte> memory RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept;

  RELOCO_UNSAFE("callers free the block exactly once, through this allocator")
  [[nodiscard]] RELOCO_API result<mem_block> allocate(std::size_t bytes,
                                                      std::size_t alignment) const noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_UNSAFE("callers pass a block this allocator returned, with its size, and do not use it afterwards")
  RELOCO_API void deallocate(void *ptr, std::size_t bytes) const noexcept;
  [[nodiscard]] RELOCO_UNSAFE("callers pass a live block this allocator returned, with its current size")
      RELOCO_API result<std::size_t> expand_in_place(void *ptr, std::size_t old_size,
                                                     std::size_t new_size) const noexcept;
  [[nodiscard]] RELOCO_UNSAFE(
      "callers pass null or a live block this allocator returned, with its size, and use only the result afterwards")
      RELOCO_API result<mem_block> reallocate(void *ptr, std::size_t old_size, std::size_t new_size,
                                              std::size_t alignment) const noexcept RELOCO_LIFETIMEBOUND;

  /** @brief Forgets every pool and returns the owned ones to the upstream. Every allocation becomes invalid. */
  RELOCO_API void release() noexcept;

  /** @brief Payload bytes in free blocks (not all usable by one allocation). */
  [[nodiscard]] std::size_t free_bytes() const noexcept { return free_bytes_; }
  /** @brief Pools in use, given and owned. */
  [[nodiscard]] RELOCO_API std::size_t pool_count() const noexcept;
  /** @brief The usable size of the allocation at @p ptr (at least what was requested). */
  [[nodiscard]] RELOCO_UNSAFE("callers pass a live block this context returned") RELOCO_API std::size_t
      usable_size(const void *ptr) const noexcept;

private:
  static constexpr unsigned sl_log2 = 5;
  static constexpr unsigned sl_count = 1U << sl_log2;
  static constexpr unsigned unit_log2 = unit == 8 ? 3 : unit == 16 ? 4 : unit == 32 ? 5 : 6;
  static_assert((std::size_t{1} << unit_log2) == unit, "tlsf: unexpected alignment unit");
  static constexpr unsigned fl_shift = sl_log2 + unit_log2;
  static constexpr std::size_t small_size = std::size_t{1} << fl_shift;
  static constexpr unsigned fl_max = sizeof(std::size_t) == 8 ? 40 : 30;
  static constexpr unsigned fl_count = fl_max - fl_shift + 1;
  static constexpr std::size_t free_bit = 1;
  /// The largest block payload a size class covers; bigger pools are used only up to this.
  static constexpr std::size_t max_block = (std::size_t{1} << fl_max) - unit;

  struct mapping {
    unsigned fl;
    unsigned sl;
  };

  RELOCO_UNSAFE("callers pass a block header of a region of this context")
  static std::size_t size_of(const detail::tlsf_block *b) noexcept {
    RELOCO_UNSAFE("callers pass a block header of a region of this context") { return b->size & ~free_bit; }
  }
  RELOCO_UNSAFE("callers pass a block header of a region of this context")
  static bool is_free(const detail::tlsf_block *b) noexcept {
    RELOCO_UNSAFE("callers pass a block header of a region of this context") { return (b->size & free_bit) != 0; }
  }
  static std::byte *payload(detail::tlsf_block *b RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("private: callers pass a block header inside one of this context's pools; the payload starts "
                  "header_size bytes after it, inside the same block") {
      return reinterpret_cast<std::byte *>(b) + header_size;
    }
  }
  // Every block header sits at a multiple of `unit` from an aligned pool start, so these casts never misalign; they
  // go through `void *` because -Wcast-align cannot see that on strict-alignment targets (arm32, riscv64).
  static detail::tlsf_block *block_at(std::byte *p RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("private: callers pass the address of a block header, at a multiple of unit from an aligned pool "
                  "start, so the cast is aligned") {
      return static_cast<detail::tlsf_block *>(static_cast<void *>(p));
    }
  }
  static const detail::tlsf_block *block_at(const std::byte *p RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("private: callers pass the address of a block header, at a multiple of unit from an aligned pool "
                  "start, so the cast is aligned") {
      return static_cast<const detail::tlsf_block *>(static_cast<const void *>(p));
    }
  }
  RELOCO_UNSAFE("callers pass a live block this context returned")
  static detail::tlsf_block *block_of(void *ptr) noexcept {
    RELOCO_UNSAFE(
        "this function's contract: ptr is a live block's payload, whose header sits header_size bytes before it") {
      return block_at(static_cast<std::byte *>(ptr) - header_size);
    }
  }
  RELOCO_UNSAFE("callers pass a live block this context returned")
  static const detail::tlsf_block *block_of(const void *ptr) noexcept {
    RELOCO_UNSAFE(
        "this function's contract: ptr is a live block's payload, whose header sits header_size bytes before it") {
      return block_at(static_cast<const std::byte *>(ptr) - header_size);
    }
  }
  static detail::tlsf_block *next_phys(detail::tlsf_block *b RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("private: callers pass a block header inside one of this context's pools that is not the last: a "
                  "sentinel ends every pool, so the next physical block exists") {
      return block_at(payload(b) + size_of(b));
    }
  }
  static std::size_t round_up(std::size_t n) noexcept { return (n + unit - 1) / unit * unit; }

  static mapping map_insert(std::size_t size) noexcept;
  static optional<mapping> map_search(std::size_t size) noexcept;
  RELOCO_UNSAFE("callers pass a free block of this context that is in no free list")
  void insert_free(detail::tlsf_block *b) const noexcept;
  RELOCO_UNSAFE("callers pass a block in one of this context's free lists")
  void remove_free(detail::tlsf_block *b) const noexcept;
  detail::tlsf_block *find_free(std::size_t size) const noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_UNSAFE("callers pass a free block of this context that is in no free list")
  detail::tlsf_block *merge_free(detail::tlsf_block *b) const noexcept;
  RELOCO_UNSAFE("callers pass a used block of this context")
  void split_tail(detail::tlsf_block *b, std::size_t size) const noexcept;
  result<mem_block> allocate_once(std::size_t size, std::size_t alignment) const noexcept RELOCO_LIFETIMEBOUND;
  result<void> grow(std::size_t size, std::size_t alignment) const noexcept;
  RELOCO_UNSAFE("callers pass bytes of writable memory at start that nothing else uses while this context lives")
  void add_region(std::byte *start, std::size_t bytes, bool owned) const noexcept;
  void take(tlsf_allocator_context &other) noexcept;

  optional<allocator_ref> upstream_;
  std::size_t grow_size_ = 0;
  RELOCO_UNSAFE(
      "the context is not Sync: one thread at a time allocates, and no reference to its bookkeeping leaves a call")
  mutable std::uint64_t fl_bitmap_ = 0;
  RELOCO_UNSAFE(
      "the context is not Sync: one thread at a time allocates, and no reference to its bookkeeping leaves a call")
  mutable array<std::uint32_t, fl_count> sl_bitmap_{};
  RELOCO_UNSAFE(
      "the context is not Sync: one thread at a time allocates, and no reference to its bookkeeping leaves a call")
  mutable array<array<detail::tlsf_block *, sl_count>, fl_count> heads_{};
  RELOCO_UNSAFE(
      "the context is not Sync: one thread at a time allocates, and no reference to its bookkeeping leaves a call")
  mutable detail::tlsf_pool *pools_ = nullptr;
  RELOCO_UNSAFE(
      "the context is not Sync: one thread at a time allocates, and no reference to its bookkeeping leaves a call")
  mutable std::size_t free_bytes_ = 0;
};

template <> struct allocator_traits<tlsf_allocator_tag> {
  using context_type = tlsf_allocator_context;

  RELOCO_UNSAFE("callers free the block exactly once, through this allocator")
  [[nodiscard]] static result<mem_block> allocate(value_ref<const context_type> ctx, std::size_t bytes,
                                                  std::size_t alignment) noexcept {
    RELOCO_UNSAFE(
        "ctx is the context this handle was built from, which outlives the handle (allocator_ref's contract)") {
      return ctx->allocate(bytes, alignment);
    }
  }

  RELOCO_UNSAFE("callers pass a block this allocator returned, with its size, and do not use it afterwards")
  static void deallocate(value_ref<const context_type> ctx, void *ptr, std::size_t bytes) noexcept {
    RELOCO_UNSAFE("ctx is the context this handle was built from, which outlives the handle (allocator_ref's "
                  "contract); the caller passes a block from it (this function's contract)") {
      ctx->deallocate(ptr, bytes);
    }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers pass a live block this allocator returned, with its current size") static result<
      std::size_t> expand_in_place(value_ref<const context_type> ctx, void *ptr, std::size_t old_size,
                                   std::size_t new_size) noexcept {
    RELOCO_UNSAFE("ctx is the context this handle was built from, which outlives the handle (allocator_ref's "
                  "contract); the caller passes a live block from it (this function's contract)") {
      return ctx->expand_in_place(ptr, old_size, new_size);
    }
  }

  [[nodiscard]] RELOCO_UNSAFE(
      "callers pass null or a live block this allocator returned, with its size, and use only "
      "the result afterwards") static result<mem_block> reallocate(value_ref<const context_type> ctx, void *ptr,
                                                                   std::size_t old_size, std::size_t new_size,
                                                                   std::size_t alignment) noexcept {
    RELOCO_UNSAFE("ctx is the context this handle was built from, which outlives the handle (allocator_ref's "
                  "contract); the caller passes null or a live block from it (this function's contract)") {
      return ctx->reallocate(ptr, old_size, new_size, alignment);
    }
  }
};

using tlsf_allocator = allocator<tlsf_allocator_tag>;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "tlsf_allocator.ipp"
#endif

/** @brief Not Sync: its free lists changes through shared access with no lock. Its `ref()` is unsafe. */
template <>
struct RELOCO_UNSAFE("a negative impl: it states what the derivation finds, for the C++ trait too")
    is_sync<tlsf_allocator_context> : std::false_type {};

} // namespace reloco
