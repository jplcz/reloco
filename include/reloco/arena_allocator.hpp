// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file arena_allocator.hpp
 * @brief `arena_allocator`: bump allocation across a chain of blocks
 * drawn from an upstream allocator, released all at once.
 *
 * `stack_allocator` bumps through one caller-provided buffer and fails
 * when it is full. The arena instead takes another block from its
 * upstream allocator (by default `default_allocator()`) whenever the
 * current one runs out, so it never fails while the upstream has memory.
 * Requests larger than the block size get a block of their own.
 *
 * Individual frees are ignored, except that freeing (or growing, via
 * `expand_in_place`) the most recent allocation rolls the bump pointer
 * back, which keeps a growing vector from leaving holes. Memory comes
 * back through the context:
 *
 * - `reset()` returns every block but the newest to the upstream and
 *   starts over in that one, so a per-frame or per-request arena settles
 *   into a single block;
 * - `mark()`/`rewind(mark)` restore an earlier point, freeing the blocks
 *   taken since (scoped scratch memory);
 * - `release()` (also run by the destructor) returns every block.
 *
 * Everything allocated from the arena must be dead before it is reset,
 * rewound past or destroyed: objects are not destroyed for you. Under
 * AddressSanitizer, the unallocated parts of each block are poisoned.
 *
 * The context is not thread-safe. Moving it (including moving the
 * `arena_allocator` that holds it) invalidates `allocator_ref`s taken
 * before the move.
 *
 * @code
 * reloco::arena_allocator arena{reloco::arena_allocator_context(16 * 1024)};
 * auto names = reloco::vector<int>(arena.ref());
 * ...
 * arena.context()->reset(); // everything allocated above is gone
 * @endcode
 */

#include "allocator.hpp"
#include "default_allocator.hpp"
#include "detail/compat.hpp"
#include "detail/sanitizer.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"

#include <cstddef>
#include <cstring>
#include <memory>
#include <utility>

namespace reloco {

struct RELOCO_EXPORT arena_allocator_tag {};

namespace detail {
/** Header at the start of each block; the payload follows it. */
// Aligned so the payload right after the header is aligned for any type.
struct alignas(std::max_align_t) arena_block {
  arena_block *prev;
  std::size_t size;  ///< Whole block, header included, as allocated from the upstream.
  std::size_t depth; ///< Blocks in the chain up to and including this one.
};
} // namespace detail

/**
 * @brief A saved arena position, from `arena_allocator_context::mark()`: a plain value (how many blocks, how far
 * into the newest), so holding one does not borrow the arena. The default mark is the empty arena.
 */
struct arena_mark {
  std::size_t blocks = 0; ///< Blocks held when the mark was taken.
  std::size_t offset = 0; ///< Bytes from the start of the newest block's payload to the bump pointer.
};

/** @brief State of an `arena_allocator`: the block chain and the bump pointer. Move-only. */
class RELOCO_EXPORT RELOCO_OWNER arena_allocator_context {
public:
  /** @brief Default size of each block taken from the upstream, header included. */
  static constexpr std::size_t default_block_size = 4096;

  /** @brief An empty arena; the first allocation takes the first block. */
  explicit arena_allocator_context(std::size_t block_size = default_block_size,
                                   allocator_ref upstream RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : upstream_(upstream), block_size_(block_size < 256 ? 256 : block_size) {}

  arena_allocator_context(const arena_allocator_context &) = delete;
  arena_allocator_context &operator=(const arena_allocator_context &) = delete;

  arena_allocator_context(arena_allocator_context &&other) noexcept
      : upstream_(other.upstream_), block_size_(other.block_size_), head_(std::exchange(other.head_, nullptr)),
        cursor_(std::exchange(other.cursor_, nullptr)), limit_(std::exchange(other.limit_, nullptr)) {}

  arena_allocator_context &operator=(arena_allocator_context &&other) noexcept {
    if (this != &other) {
      release();
      upstream_ = other.upstream_;
      block_size_ = other.block_size_;
      head_ = std::exchange(other.head_, nullptr);
      cursor_ = std::exchange(other.cursor_, nullptr);
      limit_ = std::exchange(other.limit_, nullptr);
    }
    return *this;
  }

  ~arena_allocator_context() { release(); }

  /** @brief Bump-allocates @p bytes at @p alignment, taking a new block when the current one is full. */
  RELOCO_UNSAFE("callers free the block exactly once, through this allocator")
  [[nodiscard]] RELOCO_API result<mem_block> allocate(std::size_t bytes,
                                                      std::size_t alignment) const noexcept RELOCO_LIFETIMEBOUND;

  /** @brief Rolls the bump pointer back when @p ptr is the most recent allocation; otherwise does nothing. */
  RELOCO_UNSAFE("callers pass a block this allocator returned, with its size, and do not use it afterwards")
  RELOCO_API void deallocate(void *ptr, std::size_t bytes) const noexcept;

  /** @brief Grows the most recent allocation in place, if the current block has room. */
  [[nodiscard]] RELOCO_UNSAFE("callers pass a live block this allocator returned, with its current size")
      RELOCO_API result<std::size_t> expand_in_place(void *ptr, std::size_t old_size,
                                                     std::size_t new_size) const noexcept;

  /** @brief Resizes @p ptr: in place when it is the most recent allocation and fits, else into a new allocation
   * (copying `min(old_size, new_size)` bytes). */
  [[nodiscard]] RELOCO_UNSAFE(
      "callers pass null or a live block this allocator returned, with its size, and use only the result afterwards")
      RELOCO_API result<mem_block> reallocate(void *ptr, std::size_t old_size, std::size_t new_size,
                                              std::size_t alignment) const noexcept RELOCO_LIFETIMEBOUND;

  /** @brief The current position, for a later `rewind`. */
  [[nodiscard]] arena_mark mark() const noexcept {
    if (head_ == nullptr)
      return arena_mark{};
    RELOCO_UNSAFE("head_ is not null (checked above) and is the current block; cursor_ lies between its payload start "
                  "and its end") {
      return arena_mark{head_->depth, static_cast<std::size_t>(cursor_ - payload(head_))};
    }
  }

  /** @brief Returns to @p m: frees every block taken after it and everything allocated since. */
  RELOCO_API void rewind(arena_mark m) noexcept;

  /** @brief Frees every block but the newest and empties that one. */
  RELOCO_API void reset() noexcept;

  /** @brief Returns every block to the upstream. */
  RELOCO_API void release() noexcept;

  /** @brief Bytes held from the upstream, headers included. */
  [[nodiscard]] RELOCO_API std::size_t bytes_reserved() const noexcept;

  /** @brief The number of blocks held. */
  [[nodiscard]] RELOCO_API std::size_t block_count() const noexcept;

private:
  [[nodiscard]] static std::byte *payload(detail::arena_block *block RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("private: callers pass a live block of this arena, whose payload follows its header") {
      return reinterpret_cast<std::byte *>(block) + sizeof(detail::arena_block);
    }
  }
  [[nodiscard]] static std::byte *block_end(detail::arena_block *block RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("private: callers pass a live block of this arena, which spans size bytes from its start") {
      return reinterpret_cast<std::byte *>(block) + block->size;
    }
  }
  RELOCO_FREES(0) void free_block(detail::arena_block *block) noexcept;
  void enter(detail::arena_block *block RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept;

  allocator_ref upstream_;
  std::size_t block_size_;
  RELOCO_UNSAFE("the arena is not Sync: one thread at a time allocates, and no reference to its cursor leaves a call")
  mutable detail::arena_block *head_ = nullptr; ///< Newest block; `prev` links to older ones.
  RELOCO_UNSAFE("the arena is not Sync: one thread at a time allocates, and no reference to its cursor leaves a call")
  mutable std::byte *cursor_ = nullptr; ///< Next free byte in `head_`.
  RELOCO_UNSAFE("the arena is not Sync: one thread at a time allocates, and no reference to its cursor leaves a call")
  mutable std::byte *limit_ = nullptr; ///< End of `head_`.
};

template <> struct allocator_traits<arena_allocator_tag> {
  using context_type = arena_allocator_context;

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

using arena_allocator = allocator<arena_allocator_tag>;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "arena_allocator.ipp"
#endif

/** @brief Not Sync: its bump pointer changes through shared access with no lock. Its `ref()` is unsafe. */
template <>
struct RELOCO_UNSAFE("a negative impl: it states what the derivation finds, for the C++ trait too")
    is_sync<arena_allocator_context> : std::false_type {};

} // namespace reloco
