// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file malloc_allocator.hpp
 * @brief General-purpose, variable-size `allocator_traits` backend
 * providing classic `malloc`/`free`/`memalign`/`realloc` semantics --
 * notably, `free()` takes only a pointer, no explicit size -- carving
 * memory out of "arenas" obtained on demand from an upstream
 * `allocator_ref`.
 *
 * Unlike `pool_allocator`/`bucket_allocator` (one or a fixed compile-time
 * list of fixed block sizes), `malloc_allocator<Lock>` hands out blocks of
 * any runtime size/alignment from a single boundary-tag free list, exactly
 * like a textbook `malloc` implementation (K&R's, or a simplified
 * dlmalloc): every block, free or in-use, carries a `size`+`in-use` header
 * at its front and a matching footer at its end, so a neighbor in either
 * direction can always recover a block's extent without a side table,
 * which is what lets `deallocate`/`free()` do without an explicit size --
 * the information needed to merge/free a block is self-contained right
 * next to it in memory.
 *
 * ## Intended usage: transient, early-boot/bootloader heaps
 *
 * This is meant for exactly the case `pool_allocator`/`bucket_allocator`
 * don't fit well: a short-lived, variable-size heap over whatever backing
 * store happens to be available this early (a fixed static/`.bss` pool via
 * `stack_allocator`, a bootloader-reserved region wrapped in a one-off
 * `allocator_traits` backend, or simply `default_allocator()`), needed
 * only for the duration of early boot/bring-up before a "real" allocator
 * takes over, or for a bootloader stage that never runs long enough to
 * need one. Two things follow from that use case, both different from
 * `pool_allocator`/`bucket_allocator`'s steady-state, long-lived design:
 *
 * - Arenas are requested from `upstream` lazily, sized to fit whatever
 *   request triggered the refill (see `default_arena_bytes` below) --
 *   there is no fixed slab size to tune for a workload that may only run
 *   for a few allocations total.
 * - `free()` eagerly coalesces a freed block with any free neighbor in
 *   either direction (standard boundary-tag merging), and if the result
 *   spans an *entire* arena's interior (i.e. the whole arena is idle
 *   again), that arena is handed straight back to `upstream` immediately
 *   -- rather than waiting for this allocator's own destructor, the way
 *   `pool_allocator`'s slabs are. A transient heap that empties out
 *   partway through its lifetime gives that memory back promptly instead
 *   of sitting on it until teardown.
 *
 * ## Block layout
 *
 * ```
 * [ header: size_and_flag | next_free | prev_free (free only) ]
 * [ back-offset (size_t), then the aligned user pointer, then payload ]
 * [ footer: size_and_flag (copy of header's) ]
 * ```
 *
 * Every allocation -- not just over-aligned ones -- reserves one
 * `size_t` immediately before the returned user pointer, storing the
 * byte offset back to the block's header. This makes `free()`/`realloc()`
 * able to recover a block's header from nothing but the user pointer
 * `memalign()`/`malloc()` returned, uniformly, regardless of whether that
 * allocation needed extra alignment padding or not -- trading a constant,
 * small (one `size_t`) per-allocation overhead for a single code path with
 * no "was this over-aligned?" branch anywhere in the free/realloc logic.
 *
 * Each arena begins and ends with a tiny, permanently in-use "sentinel"
 * block (header+footer only, no payload) -- not a special case in the
 * coalescing logic, just an ordinary minimum-size in-use block -- so a
 * real block at either end of an arena naturally fails to coalesce past
 * it, without the allocator ever having to range-check against arena
 * bounds explicitly.
 *
 * ## Concurrency
 *
 * Like `pool_allocator`, every upstream call (`refill`'s `allocate`, and
 * the whole-arena-free path's `deallocate`) happens with this allocator's
 * own `Lock` released first -- see `pool_allocator.hpp`'s docs for why.
 * `Lock` defaults to `null_mutex` (see `pool_allocator.hpp`); pass
 * `reloco::mutex`/`reloco::spin_lock` for a genuinely multi-threaded heap.
 *
 * `malloc_allocator<Lock>` is neither copyable nor movable, for the same
 * reasons as `pool_allocator<Lock>`/`bucket_allocator<Lock, ...>`: only
 * ever exposes a type-erased `allocator_ref` (via `.ref()`) plus its own
 * direct `malloc`/`memalign`/`free`/`realloc` surface.
 */

#include "allocator.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "pool_allocator.hpp" // for null_mutex
#include "unique_lock.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace reloco {

namespace detail {

[[nodiscard]] constexpr bool malloc_allocator_is_power_of_two(std::size_t value) noexcept {
  return value != 0 && (value & (value - 1)) == 0;
}

[[nodiscard]] constexpr std::uintptr_t malloc_allocator_align_up(std::uintptr_t value, std::size_t alignment) noexcept {
  return next_multiple_of<std::uintptr_t>(value, alignment);
}

/**
 * @brief Boundary-tag header shared by every block, free or in-use. See
 * the file-level docs for the overall block layout.
 */
struct malloc_block_header {
  // Low bit: 1 = in use, 0 = free. The block size itself (bit 0 cleared)
  // is always a multiple of alignof(std::max_align_t), so bit 0 is
  // otherwise unused and free to serve as the in-use flag.
  std::size_t size_and_flag;
  // Valid only while this block is free: intrusive free-list links,
  // overlaid onto what would otherwise be the start of an in-use block's
  // payload -- the same technique pool_allocator.hpp uses for its own
  // free list.
  malloc_block_header *next_free;
  malloc_block_header *prev_free;

  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_and_flag & ~static_cast<std::size_t>(1); }

  [[nodiscard]] constexpr bool in_use() const noexcept { return (size_and_flag & 1U) != 0; }

  constexpr void set(std::size_t block_size, bool used) noexcept {
    size_and_flag = block_size | (used ? std::size_t{1} : std::size_t{0});
  }
};

struct malloc_block_footer {
  std::size_t size_and_flag;
};

inline constexpr std::size_t malloc_header_size = sizeof(malloc_block_header);
inline constexpr std::size_t malloc_footer_size = sizeof(malloc_block_footer);
inline constexpr std::size_t malloc_overhead = malloc_header_size + malloc_footer_size;
// A sentinel carries no payload at all -- just header+footer -- and is
// also the smallest block this allocator ever hands out or splits off,
// since a free block's "payload" when otherwise empty is just the
// header's own next_free/prev_free fields (already counted above).
inline constexpr std::size_t malloc_min_block_size = malloc_overhead;

/**
 * @brief Per-arena bookkeeping, placed at the very start of each arena,
 * *before* its head sentinel block -- deliberately outside the
 * header/footer boundary-tag chain entirely, so block coalescing never
 * has to special-case "is this actually an arena_header, not a block".
 */
struct malloc_arena_header {
  malloc_arena_header *next;
  // The exact byte count originally returned by upstream_.allocate() for
  // this arena -- not necessarily what was requested (mem_block::size may
  // be larger) -- needed to give the exact same count back to
  // upstream_.deallocate() when this arena is released.
  std::size_t total_size;
};

// The lists a malloc context changes under its lock: the boundary-tag free list and the arenas from upstream.
struct malloc_lists {
  malloc_block_header *free_list = nullptr;
  malloc_arena_header *arena_list = nullptr;
};

} // namespace detail

/**
 * @brief Owning state backing `malloc_allocator<Lock>`: the single
 * boundary-tag free list, the list of arenas obtained from `upstream`,
 * and the shared `Lock`. See the file-level docs for the full design.
 *
 * Neither copyable nor movable (matches `malloc_allocator<Lock>` itself).
 */
template <typename Lock> class RELOCO_OWNER malloc_allocator_context {
public:
  /**
   * @param upstream Allocator used to obtain each arena. Must outlive
   *   this context.
   * @param default_arena_bytes The usual arena size requested from
   *   @p upstream when the free list can't satisfy a request and needs
   *   refilling. A single request too big to fit a `default_arena_bytes`
   *   arena simply gets a bigger arena, sized to fit it exactly (plus
   *   overhead) -- there is no separate "too big, forward to upstream
   *   directly" path the way `bucket_allocator` has, since every arena is
   *   tracked and coalesced/released uniformly regardless of size.
   */
  constexpr malloc_allocator_context(allocator_ref upstream RELOCO_LIFETIMEBOUND,
                                     std::size_t default_arena_bytes) noexcept
      : upstream_(upstream), default_arena_bytes_(default_arena_bytes) {
    RELOCO_ASSERT(default_arena_bytes_ >= detail::malloc_overhead * 4,
                  "malloc_allocator: default_arena_bytes is too small to be useful");
  }

  malloc_allocator_context(const malloc_allocator_context &) = delete;
  malloc_allocator_context &operator=(const malloc_allocator_context &) = delete;
  malloc_allocator_context(malloc_allocator_context &&) = delete;
  malloc_allocator_context &operator=(malloc_allocator_context &&) = delete;

  /**
   * @brief Returns every arena still held back to `upstream`. Not
   * thread-safe against concurrent calls through an already-handed-out
   * `allocator_ref`/direct API -- only safe once nothing else can reach
   * this context anymore, exactly like any other destructor.
   */
  ~malloc_allocator_context() noexcept {
    auto *arena = lists_.arena_list;
    while (arena != nullptr) {
      RELOCO_UNSAFE("every arena on the arena list was allocated through upstream_ with its total_size bytes; each is "
                    "freed once, as the context ends and no block outlives it (blocks are borrowed from the context)") {
        auto *next = arena->next;
        upstream_.deallocate(arena, arena->total_size);
        arena = next;
      }
    }
    lists_ = {};
  }

  /** @brief `malloc(bytes)`: allocates with the platform's natural alignment. */
  [[nodiscard]] result<mem_block> try_malloc(std::size_t bytes) const noexcept RELOCO_LIFETIMEBOUND {
    return try_memalign(alignof(std::max_align_t), bytes);
  }

  /** @brief `memalign(alignment, bytes)`: allocates with an explicit (power-of-two) alignment. */
  [[nodiscard]] result<mem_block> try_memalign(std::size_t alignment,
                                               std::size_t bytes) const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(detail::malloc_allocator_is_power_of_two(alignment),
                  "malloc_allocator: alignment must be a power of two");
    const std::size_t needed = required_block_size(alignment, bytes);

    for (;;) {
      {
        unique_lock<Lock> locked(lock_);
        detail::malloc_block_header *blk = nullptr;
        RELOCO_UNSAFE("a free block of this context's arenas as a raw pointer, found and carved under lock_") {
          blk = find_free_block(lists_, needed);
        }
        if (blk != nullptr) {
          RELOCO_UNSAFE(
              "blk is a free block of at least needed bytes, found under lock_ just above, as carve requires") {
            carve(lists_, blk, needed);
          }
          locked.unlock();
          return finalize_block(blk, alignment, bytes);
        }
      } // the guard ends before refill() changes the context

      // Kernel-style "unlock, allocate, relock": never call into the
      // (potentially slow/blocking) upstream allocator while holding
      // lock_ -- see pool_allocator.hpp's refill() for the same
      // discipline. Loop back and retry the search afterward rather than
      // assuming the block the refill just added is still there.
      if (auto refill_res = refill(needed); !refill_res)
        return reloco::unexpected(refill_res.error());
    }
  }

  /** @brief `free(ptr)`: releases a block without needing its size. A `nullptr` is a no-op. */
  RELOCO_UNSAFE("callers pass null or a live block this context returned, and do not use it afterwards")
  void free(void *ptr) const noexcept {
    RELOCO_UNSAFE("callers pass null or a live block this context returned, and do not use it afterwards") {
      if (ptr == nullptr)
        return;

      auto *hdr = header_from_user_ptr(ptr);

      unique_lock<Lock> locked(lock_);
      RELOCO_UNSAFE("this function's contract: callers pass null or a live block this context returned, and do not use "
                    "it afterwards") {
        std::size_t size = hdr->size();
        auto *block_start = reinterpret_cast<std::byte *>(hdr);

        // Coalesce forward: at most one neighbor can ever be free here (any
        // free block is already maximally merged with its own next neighbor
        // the moment it was freed), so a single step suffices.

        auto *next = reinterpret_cast<detail::malloc_block_header *>(block_start + size);
        if (!next->in_use()) {
          remove_free(lists_, next);
          size += next->size();
        }

        // Coalesce backward, via the footer immediately preceding this block
        // -- always readable, since every arena starts with an in-use head
        // sentinel, never a real block with nothing before it.
        auto *prev_footer = reinterpret_cast<detail::malloc_block_footer *>(block_start - detail::malloc_footer_size);
        if ((prev_footer->size_and_flag & 1U) == 0) {
          const std::size_t prev_size = prev_footer->size_and_flag;

          auto *prev_hdr = reinterpret_cast<detail::malloc_block_header *>(block_start - prev_size);
          remove_free(lists_, prev_hdr);
          hdr = prev_hdr;
          size += prev_size;
        }

        hdr->set(size, false);
        write_footer(hdr);

        // If the merged block now spans an entire arena's interior (both its
        // immediate neighbors are that arena's sentinels), the whole arena is
        // idle again -- hand it straight back to upstream_ rather than
        // free-listing it, matching this allocator's transient-heap use case
        // (see the file docs).
        if (auto *arena = find_and_unlink_whole_arena(lists_, hdr); arena != nullptr) {
          locked.unlock();

          upstream_.deallocate(arena, arena->total_size);

          return;
        }

        push_free(lists_, hdr);
        locked.unlock();
      }
    }
  }

  /**
   * @brief Attempts to grow the block at @p ptr to at least @p new_size in
   * place, without moving it, by absorbing consecutive free neighbors.
   * `old_size` is accepted (and ignored) only to satisfy
   * `allocator_traits`'s shape -- the real capacity is read from the
   * block's own header.
   */
  [[nodiscard]] RELOCO_UNSAFE("callers pass a live block this context returned")
      result<std::size_t> try_expand_in_place(void *ptr, std::size_t /*old_size*/,
                                              std::size_t new_size) const noexcept {
    RELOCO_UNSAFE("callers pass a live block this context returned") {
      auto *hdr = header_from_user_ptr(ptr);
      RELOCO_UNSAFE("this function's contract: callers pass a live block this context returned") {
        auto *user_ptr = static_cast<std::byte *>(ptr);

        unique_lock<Lock> locked(lock_);
        auto capacity_of = [&]() noexcept -> std::size_t {
          return static_cast<std::size_t>(reinterpret_cast<std::byte *>(hdr) + hdr->size() -
                                          detail::malloc_footer_size - user_ptr);
        };

        // First see whether the free neighbors give enough room, changing
        // nothing: a block grown over a neighbor and then left as it was
        // would keep the neighbor's footer inside it, and freeing the block
        // after it would coalesce backward into memory this one still owns.
        const std::size_t have = capacity_of();

        std::size_t grown = hdr->size();
        while (saturating_sum(have, grown - hdr->size()) < new_size) {

          auto *next = reinterpret_cast<detail::malloc_block_header *>(reinterpret_cast<std::byte *>(hdr) + grown);
          if (next->in_use()) {
            locked.unlock();
            return reloco::unexpected(error::allocation_failed);
          }
          grown += next->size();
        }
        // Absorb those neighbors entirely: extend hdr over them and drop them
        // from the free list -- exactly the forward half of free()'s own coalescing.
        while (hdr->size() < grown) {

          auto *next =
              reinterpret_cast<detail::malloc_block_header *>(reinterpret_cast<std::byte *>(hdr) + hdr->size());
          remove_free(lists_, next);
          hdr->set(hdr->size() + next->size(), true);
        }

        write_footer(hdr);
        const std::size_t capacity = capacity_of();
        locked.unlock();
        return capacity;
      }
    }
  }

  /**
   * @brief `realloc(ptr, new_size)`: resizes a block, possibly moving it.
   * `ptr == nullptr` behaves like `try_malloc`/`try_memalign`.
   * `old_size`/`alignment` are accepted to satisfy `allocator_traits`'s
   * shape (`alignment` is honored for the alignment of a *new* block, if
   * one turns out to be needed); like `free()`, the real old size is
   * always read back from the block's own header, never from a caller-
   * supplied value.
   */
  [[nodiscard]] RELOCO_UNSAFE(
      "callers pass null or a live block this context returned, and use only the result afterwards")
      result<mem_block> try_reallocate(void *ptr, std::size_t /*old_size*/, std::size_t new_size,
                                       std::size_t alignment) const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers pass null or a live block this context returned, and use only the result afterwards") {
      if (ptr == nullptr)
        return try_memalign(alignment, new_size);

      // In-place growth never moves the pointer, so it only helps if the
      // existing pointer already satisfies the requested alignment.
      if (reinterpret_cast<std::uintptr_t>(ptr) % alignment == 0) {
        RELOCO_UNSAFE(
            "ptr is a live block of this context (this function's contract) and already aligned (checked above)") {
          if (auto grown = try_expand_in_place(ptr, 0, new_size); grown)
            return mem_block{ptr, *grown};
        }
      }

      const std::size_t old_capacity = capacity_of_locked(ptr);
      auto new_block = try_memalign(alignment, new_size);
      if (!new_block)
        return new_block;
      RELOCO_UNSAFE("new_block holds at least new_size bytes, and ptr's block holds old_capacity: the copy covers the "
                    "smaller of the two") {
        std::memcpy(new_block->ptr, ptr, old_capacity < new_size ? old_capacity : new_size);
      }
      free(ptr);
      return new_block;
    }
  }

private:
  // Required total block size (header + worst-case alignment slack +
  // back-offset word + payload + footer) to satisfy an (alignment, bytes)
  // request, rounded up to a multiple of alignof(std::max_align_t) so
  // every subsequent header in the arena stays at least pointer-aligned.
  [[nodiscard]] static std::size_t required_block_size(std::size_t alignment, std::size_t bytes) noexcept {
    // The greatest value if it does not fit: no block is so large, and refill() fails.
    return saturating_next_multiple_of(
        saturating_sum(detail::malloc_header_size + sizeof(std::size_t) + detail::malloc_footer_size, alignment - 1,
                       bytes),
        alignof(std::max_align_t));
  }

  RELOCO_UNSAFE("callers pass a live block this context returned")
  [[nodiscard]] static detail::malloc_block_header *header_from_user_ptr(void *ptr) noexcept {
    RELOCO_UNSAFE("this function's contract: callers pass a live block this context returned") {
      auto *p = static_cast<std::byte *>(ptr);

      const std::size_t offset = *(reinterpret_cast<std::size_t *>(p) - 1);
      return reinterpret_cast<detail::malloc_block_header *>(p - offset);
    }
  }

  RELOCO_UNSAFE("callers pass a live block this context returned")
  [[nodiscard]] std::size_t capacity_of_locked(void *ptr) const noexcept {
    RELOCO_UNSAFE("callers pass a live block this context returned") {
      unique_lock<Lock> locked(lock_);
      auto *hdr = header_from_user_ptr(ptr);
      RELOCO_UNSAFE("this function's contract: callers pass a live block this context returned") {
        const std::size_t capacity =
            static_cast<std::size_t>(reinterpret_cast<std::byte *>(hdr) + hdr->size() - detail::malloc_footer_size -
                                     static_cast<std::byte *>(ptr));
        locked.unlock();
        return capacity;
      }
    }
  }

  static void write_footer(detail::malloc_block_header *hdr) noexcept {
    RELOCO_UNSAFE("callers pass a header of a block in an arena, whose footer slot lies inside that block") {
      auto *footer = reinterpret_cast<detail::malloc_block_footer *>(reinterpret_cast<std::byte *>(hdr) + hdr->size() -
                                                                     detail::malloc_footer_size);
      footer->size_and_flag = hdr->size_and_flag;
    }
  }

  RELOCO_UNSAFE("callers pass a free block of this context that is in no free list")
  static void push_free(detail::malloc_lists &lists, detail::malloc_block_header *blk) noexcept {
    RELOCO_UNSAFE("callers pass a free block of this context that is in no free list") {
      blk->next_free = lists.free_list;
      blk->prev_free = nullptr;
      if (lists.free_list != nullptr)
        lists.free_list->prev_free = blk;
      lists.free_list = blk;
    }
  }

  RELOCO_UNSAFE("callers pass a block in this context's free list")
  static void remove_free(detail::malloc_lists &lists, detail::malloc_block_header *blk) noexcept {
    RELOCO_UNSAFE("callers pass a block in this context's free list") {
      if (blk->prev_free != nullptr)
        blk->prev_free->next_free = blk->next_free;
      else
        lists.free_list = blk->next_free;
      if (blk->next_free != nullptr)
        blk->next_free->prev_free = blk->prev_free;
    }
  }

  // First-fit: a plain linear scan over the free list. Simple and
  // deterministic, matching this codebase's other allocators'
  // preference for predictable, easy-to-audit search behavior over
  // micro-optimized (segregated-free-list/binning) alternatives.
  RELOCO_UNSAFE("callers hold lock_, and use the block only while it is free or until they carve it")
  [[nodiscard]] static detail::malloc_block_header *find_free_block(const detail::malloc_lists &lists,
                                                                    std::size_t required_block_size) noexcept {
    RELOCO_UNSAFE("the free list links only free blocks of this context's arenas, walked under lock_") {
      for (auto *b = lists.free_list; b != nullptr; b = b->next_free) {

        if (b->size() >= required_block_size)
          return b;
      }
    }
    return nullptr;
  }

  // Removes `blk` from the free list and marks it in-use, splitting off
  // a trailing remainder as a new free block when there's enough left
  // over to make that worthwhile (>= malloc_min_block_size); otherwise
  // the whole block (including any small leftover slack) is handed to
  // the caller as-is.
  RELOCO_UNSAFE("callers pass a free block of this context of at least required_block_size bytes")
  static void carve(detail::malloc_lists &lists, detail::malloc_block_header *blk,
                    std::size_t required_block_size) noexcept {
    RELOCO_UNSAFE("callers pass a free block of this context of at least required_block_size bytes") {
      remove_free(lists, blk);
      const std::size_t total = blk->size();
      const std::size_t remainder = total - required_block_size;
      if (remainder >= detail::malloc_min_block_size) {
        blk->set(required_block_size, true);
        write_footer(blk);

        auto *rem =
            reinterpret_cast<detail::malloc_block_header *>(reinterpret_cast<std::byte *>(blk) + required_block_size);
        rem->set(remainder, false);
        write_footer(rem);
        push_free(lists, rem);

      } else {
        blk->set(total, true);
        write_footer(blk);
      }
    }
  }

  // Computes the aligned user pointer within an already-carved, in-use
  // block, writes the back-offset word immediately before it, and
  // returns the resulting mem_block (whose size reflects the block's
  // *actual* remaining capacity, which may exceed `bytes`).
  [[nodiscard]] static mem_block finalize_block(detail::malloc_block_header *blk RELOCO_LIFETIMEBOUND,
                                                std::size_t alignment, std::size_t bytes) noexcept {
    RELOCO_UNSAFE("blk is a block just carved for this request, large enough for the alignment padding, the offset "
                  "word and bytes") {
      auto *block_start = reinterpret_cast<std::byte *>(blk);

      auto *payload_start = block_start + detail::malloc_header_size;
      auto *payload_end = block_start + blk->size() - detail::malloc_footer_size;
      // Offset from the block itself (Rust's strict provenance, `ptr.add(ptr.align_offset(n))`): the user pointer
      // stays derived from blk, rather than rebuilt from an integer.
      auto *const unaligned = payload_start + sizeof(std::size_t);
      const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(unaligned);
      auto *user_ptr = unaligned + (detail::malloc_allocator_align_up(address, alignment) - address);

      RELOCO_DEBUG_ASSERT(user_ptr + bytes <= payload_end,
                          "malloc_allocator: carved block is too small for the requested size/alignment");
      static_cast<void>(bytes); // read only by the debug assertion above
      static_cast<void>(payload_end);

      *(reinterpret_cast<std::size_t *>(user_ptr) - 1) = static_cast<std::size_t>(user_ptr - block_start);
      return mem_block{user_ptr, static_cast<std::size_t>(payload_end - user_ptr)};
    }
  }

  // If `hdr` (a just-merged free block, under lock_) spans exactly the
  // interior of some arena -- i.e. both its immediate neighbors are that
  // arena's own sentinels -- unlinks and returns that arena so the caller
  // can release it to upstream_; otherwise returns nullptr and leaves
  // the arena list untouched.
  RELOCO_UNSAFE("callers pass a free block header of this context")
  [[nodiscard]] static detail::malloc_arena_header *
  find_and_unlink_whole_arena(detail::malloc_lists &lists, detail::malloc_block_header *hdr) noexcept {
    RELOCO_UNSAFE("callers pass a free block header of this context") {
      auto *block_addr = reinterpret_cast<std::byte *>(hdr);
      detail::malloc_arena_header *prev = nullptr;
      for (auto *arena = lists.arena_list; arena != nullptr; arena = arena->next) {
        auto *arena_base = reinterpret_cast<std::byte *>(arena);

        const bool spans_whole_arena =
            block_addr == arena_base + sizeof(detail::malloc_arena_header) + detail::malloc_min_block_size &&
            hdr->size() == arena->total_size - sizeof(detail::malloc_arena_header) - 2 * detail::malloc_min_block_size;
        if (spans_whole_arena) {
          if (prev != nullptr)
            prev->next = arena->next;
          else
            lists.arena_list = arena->next;
          return arena;
        }
        prev = arena;
      }
      return nullptr;
    }
  }

  // Obtains one new arena from upstream_, sized to comfortably fit
  // `min_block_size` (the single payload block spanning its whole
  // interior, between its two sentinels), and splices that block onto
  // the free list. Called with lock_ NOT held; only reacquires it once the
  // (potentially slow/blocking) upstream call has already completed.
  [[nodiscard]] result<void> refill(std::size_t min_block_size) const noexcept {
    const std::size_t wanted_payload = default_arena_bytes_ > min_block_size ? default_arena_bytes_ : min_block_size;
    const auto whole_arena =
        checked_add(sizeof(detail::malloc_arena_header) + 2 * detail::malloc_min_block_size, wanted_payload);
    if (!whole_arena)
      return reloco::unexpected(whole_arena.error());
    const std::size_t arena_bytes = *whole_arena;

    RELOCO_UNSAFE("arena_bytes covers the arena header, the sentinels and the payload; the new arena is linked into "
                  "the arena list under lock_") {
      auto arena_res = upstream_.allocate(arena_bytes, alignof(std::max_align_t));
      if (!arena_res)
        return reloco::unexpected(arena_res.error());

      auto *base = static_cast<std::byte *>(arena_res->ptr);
      const std::size_t actual_bytes = arena_res->size;
      // Use every byte upstream actually gave us (mem_block::size may
      // exceed what was requested) rather than leaving slack unmanaged.
      const std::size_t payload_block_size =
          actual_bytes - sizeof(detail::malloc_arena_header) - 2 * detail::malloc_min_block_size;

      auto *arena_hdr = reinterpret_cast<detail::malloc_arena_header *>(base);

      auto *head_sentinel = reinterpret_cast<detail::malloc_block_header *>(base + sizeof(detail::malloc_arena_header));
      head_sentinel->set(detail::malloc_min_block_size, true);
      write_footer(head_sentinel);

      auto *big_block = reinterpret_cast<detail::malloc_block_header *>(reinterpret_cast<std::byte *>(head_sentinel) +
                                                                        detail::malloc_min_block_size);
      big_block->set(payload_block_size, false);
      write_footer(big_block);

      auto *tail_sentinel = reinterpret_cast<detail::malloc_block_header *>(reinterpret_cast<std::byte *>(big_block) +
                                                                            payload_block_size);
      tail_sentinel->set(detail::malloc_min_block_size, true);
      write_footer(tail_sentinel);

      unique_lock<Lock> locked(lock_);
      arena_hdr->next = lists_.arena_list;
      arena_hdr->total_size = actual_bytes;
      lists_.arena_list = arena_hdr;
      push_free(lists_, big_block);
      locked.unlock();
      return {};
    }
  }

  allocator_ref upstream_;
  std::size_t default_arena_bytes_;
  RELOCO_UNSAFE("changed only under lock_, and no reference to it leaves a call")
  mutable detail::malloc_lists lists_;
  RELOCO_UNSAFE("a lock synchronizes itself: allocating through a shared context only locks and unlocks it")
  RELOCO_NO_UNIQUE_ADDRESS mutable Lock lock_{};
};

/**
 * @brief Tag identifying the `malloc_allocator<Lock>` backend.
 */
template <typename Lock> struct malloc_allocator_tag {};

template <typename Lock> struct allocator_traits<malloc_allocator_tag<Lock>> {
  using context_type = malloc_allocator_context<Lock>;

  RELOCO_UNSAFE("callers free the block exactly once, through this allocator")
  [[nodiscard]] static result<mem_block> allocate(value_ref<const context_type> ctx, std::size_t bytes,
                                                  std::size_t alignment) noexcept {
    RELOCO_UNSAFE(
        "ctx is the context this handle was built from, which outlives the handle (allocator_ref's contract)") {
      return ctx->try_memalign(alignment, bytes);
    }
  }

  RELOCO_UNSAFE("callers pass a block this allocator returned, with its size, and do not use it afterwards")
  static void deallocate(value_ref<const context_type> ctx, void *ptr, std::size_t) noexcept {
    RELOCO_UNSAFE("ctx is the context this handle was built from; the caller passes a block from it "
                  "(allocator_ref::deallocate's contract)") {
      ctx->free(ptr);
    }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers pass a live block this allocator returned, with its current size") static result<
      std::size_t> expand_in_place(value_ref<const context_type> ctx, void *ptr, std::size_t old_size,
                                   std::size_t new_size) noexcept {
    RELOCO_UNSAFE(
        "ctx is the context this handle was built from; the caller passes a block from it (allocator_ref's contract)") {
      return ctx->try_expand_in_place(ptr, old_size, new_size);
    }
  }

  [[nodiscard]] RELOCO_UNSAFE(
      "callers pass null or a live block this allocator returned, with its size, and use only "
      "the result afterwards") static result<mem_block> reallocate(value_ref<const context_type> ctx, void *ptr,
                                                                   std::size_t old_size, std::size_t new_size,
                                                                   std::size_t alignment) noexcept {
    RELOCO_UNSAFE("ctx is the context this handle was built from; the caller passes a block from it, or null "
                  "(allocator_ref's contract)") {
      return ctx->try_reallocate(ptr, old_size, new_size, alignment);
    }
  }

  // NOTE: `advise` is intentionally omitted (no partial-range usage advice
  // to give); allocator_ref::can_advise() detects its absence and reports
  // unsupported seamlessly.
};

/**
 * @brief General-purpose, variable-size malloc/free/memalign/realloc
 * allocator; see the file-level docs for the full rationale (block
 * layout, arena sourcing/release, locking discipline).
 *
 * @code
 *   reloco::malloc_allocator<> heap(reloco::default_allocator(), 65536);
 *
 *   // Direct malloc-style surface (free() needs no size):
 *   auto blk = heap.malloc(128);
 *   heap.free(blk->ptr);
 *
 *   // Or as a type-erased allocator_ref, like any other backend:
 *   auto vec = reloco::vector<int>::try_allocate(heap.ref());
 * @endcode
 *
 * Neither copyable nor movable: only ever exposes a type-erased
 * `allocator_ref` (via `.ref()`) plus its own direct
 * `malloc`/`memalign`/`free`/`realloc` surface.
 */
template <typename Lock = null_mutex> class RELOCO_OWNER malloc_allocator {
public:
  constexpr malloc_allocator(allocator_ref upstream RELOCO_LIFETIMEBOUND, std::size_t default_arena_bytes) noexcept
      : context_(upstream, default_arena_bytes) {}

  malloc_allocator(const malloc_allocator &) = delete;
  malloc_allocator &operator=(const malloc_allocator &) = delete;
  malloc_allocator(malloc_allocator &&) = delete;
  malloc_allocator &operator=(malloc_allocator &&) = delete;

  /** @brief A handle to the context, which is Sync: `Lock` is a real lock. */
  template <typename L = Lock, std::enable_if_t<is_sync_v<L>, int> = 0>
  [[nodiscard]] constexpr allocator_ref ref() const & noexcept RELOCO_LIFETIMEBOUND {
    return allocator_ref(malloc_allocator_tag<Lock>{}, context_);
  }
  /** @brief A handle to the context, which is not Sync: `Lock` excludes nothing (see
   * `allocator_ref::unsynchronized`). */
  template <typename L = Lock, std::enable_if_t<!is_sync_v<L>, int> = 0>
  [[nodiscard]] RELOCO_UNSAFE("callers keep the handle, and every container built from it, on this allocator's "
                              "thread: the lock excludes nothing") constexpr allocator_ref
      ref() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("this function is itself unsafe, with the same contract") {
      return allocator_ref::unsynchronized(malloc_allocator_tag<Lock>{}, context_);
    }
  }

  allocator_ref ref() const && = delete;

  /** @brief Allocates `bytes` with the platform's natural alignment. */
  [[nodiscard]] RELOCO_UNSAFE("callers free the block exactly once, through this allocator") result<mem_block> malloc(
      std::size_t bytes) const noexcept RELOCO_LIFETIMEBOUND {
    return context_.try_malloc(bytes);
  }

  /** @brief Allocates `bytes` with an explicit (power-of-two) `alignment`. */
  [[nodiscard]] RELOCO_UNSAFE("callers free the block exactly once, through this allocator") result<mem_block> memalign(
      std::size_t alignment, std::size_t bytes) const noexcept RELOCO_LIFETIMEBOUND {
    return context_.try_memalign(alignment, bytes);
  }

  /** @brief Releases a block previously returned by `malloc`/`memalign`/`realloc` -- no size needed. */
  RELOCO_UNSAFE("callers pass a live block this allocator returned, and do not use it afterwards")
  void free(void *ptr) const noexcept {
    RELOCO_UNSAFE(
        "this function's contract: callers pass a live block this allocator returned, and do not use it afterwards") {
      context_.free(ptr);
    }
  }

  /** @brief Resizes a block previously returned by `malloc`/`memalign`/`realloc`, possibly moving it. */
  [[nodiscard]] RELOCO_UNSAFE(
      "callers pass a live block this allocator returned, and use only the returned one afterwards")
      result<mem_block> realloc(void *ptr, std::size_t new_size) const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("this function's contract: callers pass a live block this allocator returned, and use only the "
                  "returned one afterwards") {
      return context_.try_reallocate(ptr, 0, new_size, alignof(std::max_align_t));
    }
  }

private:
  malloc_allocator_context<Lock> context_;
};

template <typename Lock>
struct RELOCO_UNSAFE("every change to its heap happens under its Lock, so it is Sync when the Lock is")
    is_sync<malloc_allocator_context<Lock>> : std::bool_constant<is_sync_v<Lock>> {};

} // namespace reloco
