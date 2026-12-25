// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file arena_allocator.ipp @brief Out-of-line bodies for
 * `arena_allocator_context` (see arena_allocator.hpp). Included from
 * arena_allocator.hpp itself, guarded on RELOCO_SHARED_PROVIDE_DEFINITIONS
 * (see reloco/detail/compat.hpp). Never included directly. */

inline void arena_allocator_context::free_block(detail::arena_block *block) noexcept {
  RELOCO_UNSAFE("Returns a block this arena took from the upstream, once, after nothing in it is used.") {
    detail::unpoison_memory_region(block, block->size);
    upstream_.deallocate(block, block->size);
  }
}

inline void arena_allocator_context::enter(detail::arena_block *block) const noexcept {
  head_ = block;
  cursor_ = payload(block);
  limit_ = block_end(block);
}

RELOCO_API result<mem_block> arena_allocator_context::allocate(std::size_t bytes,
                                                               std::size_t alignment) const noexcept {
  RELOCO_UNSAFE(
      "Bump-allocates inside a block this arena owns; the new block is linked before anything is handed out.") {
    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
      return reloco::unexpected(error::invalid_argument);
    if (head_ != nullptr) {
      void *at = cursor_;
      std::size_t space = static_cast<std::size_t>(limit_ - cursor_);
      if (std::align(alignment, bytes, at, space) != nullptr) {
        cursor_ = static_cast<std::byte *>(at) + bytes;
        detail::unpoison_memory_region(at, bytes);
        return mem_block{at, bytes};
      }
    }

    // A new block: the usual size, or one sized for this request alone, whichever is larger.
    constexpr std::size_t header = sizeof(detail::arena_block);
    const std::size_t slack = alignment > alignof(std::max_align_t) ? alignment - 1 : 0;
    if (bytes > SIZE_MAX - header - slack)
      return reloco::unexpected(error::allocation_failed);
    std::size_t size = header + bytes + slack;
    if (size < block_size_)
      size = block_size_;
    auto raw = upstream_.allocate(size, alignof(std::max_align_t));
    if (!raw)
      return reloco::unexpected(raw.error());
    auto *block = static_cast<detail::arena_block *>(raw->ptr);
    block->prev = head_;
    block->size = raw->size;
    block->depth = head_ != nullptr ? head_->depth + 1 : 1;
    detail::poison_memory_region(payload(block), raw->size - header);
    enter(block);

    void *at = cursor_;
    std::size_t space = static_cast<std::size_t>(limit_ - cursor_);
    void *aligned = std::align(alignment, bytes, at, space);
    RELOCO_ASSERT(aligned != nullptr, "arena_allocator: a fresh block cannot hold the request it was sized for");
    cursor_ = static_cast<std::byte *>(aligned) + bytes;
    detail::unpoison_memory_region(aligned, bytes);
    return mem_block{aligned, bytes};
  }
}

RELOCO_API void arena_allocator_context::deallocate(void *ptr, std::size_t bytes) const noexcept {
  RELOCO_UNSAFE("this function's contract: ptr is a block this arena returned, with its size; only the last block is "
                "reclaimed, when it ends at cursor_ in the current block") {
    auto *start = static_cast<std::byte *>(ptr);

    if (head_ != nullptr && start + bytes == cursor_ && start >= payload(head_)) {
      cursor_ = start;
      detail::poison_memory_region(start, bytes);
    }
  }
}

RELOCO_API result<std::size_t> arena_allocator_context::expand_in_place(void *ptr, std::size_t old_size,
                                                                        std::size_t new_size) const noexcept {
  RELOCO_UNSAFE("this function's contract: ptr is a live block this arena returned; it grows only when it ends at "
                "cursor_ and fits before limit_") {
    auto *start = static_cast<std::byte *>(ptr);

    if (head_ != nullptr && start + old_size == cursor_ && new_size >= old_size &&
        new_size - old_size <= static_cast<std::size_t>(limit_ - cursor_)) {
      detail::unpoison_memory_region(cursor_, new_size - old_size);
      cursor_ = start + new_size;
      return new_size;
    }

    return reloco::unexpected(error::allocation_failed);
  }
}

RELOCO_API result<mem_block> arena_allocator_context::reallocate(void *ptr, std::size_t old_size, std::size_t new_size,
                                                                 std::size_t alignment) const noexcept { RELOCO_UNSAFE("callers pass null or a live block this allocator returned, with its size, and use only the result afterwards") {
  if (ptr == nullptr)
    return allocate(new_size, alignment);
  RELOCO_UNSAFE(
      "this function's contract: ptr is null (handled above) or a live block this arena returned, with its size") {
    auto *start = static_cast<std::byte *>(ptr);
    if (new_size <= old_size) {

      deallocate(start + new_size, old_size - new_size);
      // gives the tail back when this is the newest allocation
      return mem_block{ptr, new_size};
    }
    if (auto grown = expand_in_place(ptr, old_size, new_size); grown)
      return mem_block{ptr, *grown};
    auto moved = allocate(new_size, alignment);
    if (!moved)
      return moved;

    std::memcpy(moved->ptr, ptr, old_size);

    // The old allocation is left in place: it is no longer the newest, so freeing it would do nothing.
    return moved;
  }
}
}

RELOCO_API void arena_allocator_context::rewind(arena_mark m) noexcept {
  RELOCO_UNSAFE("the blocks linked from head_ through prev are live blocks this arena took from upstream; each block "
                "deeper than the mark is freed once") {
    while (head_ != nullptr && head_->depth > m.blocks) {

      detail::arena_block *prev = head_->prev;
      free_block(head_);
      head_ = prev;
    }
  }
  if (head_ == nullptr) {
    RELOCO_ASSERT(m.blocks == 0, "arena_allocator::rewind: mark from another arena, or already released");
    cursor_ = nullptr;
    limit_ = nullptr;
    return;
  }
  RELOCO_UNSAFE("head_ is not null here, and is a live block of this arena") {
    RELOCO_ASSERT(head_->depth == m.blocks, "arena_allocator::rewind: mark from another arena, or already reset");
  }
  limit_ = block_end(head_);
  RELOCO_UNSAFE("head_ is not null here; limit_ was just set to its end, so the difference is its payload size") {
    RELOCO_ASSERT(m.offset <= static_cast<std::size_t>(limit_ - payload(head_)),
                  "arena_allocator::rewind: mark is out of range");
  }
  RELOCO_UNSAFE("m.offset was asserted to lie within the current block's payload") {
    std::byte *at = payload(head_) + m.offset;
    detail::poison_memory_region(at, static_cast<std::size_t>(limit_ - at));
    cursor_ = at;
  }
}

RELOCO_API void arena_allocator_context::reset() noexcept {
  if (head_ == nullptr)
    return;
  RELOCO_UNSAFE("the blocks linked from head_ through prev are live blocks this arena took from upstream; older blocks "
                "are freed once and head_ kept") {
    detail::arena_block *older = head_->prev;
    while (older != nullptr) {

      detail::arena_block *prev = older->prev;
      free_block(older);
      older = prev;
    }
    head_->prev = nullptr;
    head_->depth = 1;
    enter(head_);
    detail::poison_memory_region(cursor_, static_cast<std::size_t>(limit_ - cursor_));
  }
}

RELOCO_API void arena_allocator_context::release() noexcept {
  while (head_ != nullptr) {
    RELOCO_UNSAFE("the blocks linked from head_ through prev are live blocks this arena took from upstream; each is "
                  "freed once, as the arena releases everything") {
      detail::arena_block *prev = head_->prev;
      free_block(head_);
      head_ = prev;
    }
  }
  cursor_ = nullptr;
  limit_ = nullptr;
}

RELOCO_API std::size_t arena_allocator_context::bytes_reserved() const noexcept {
  std::size_t total = 0;
  RELOCO_UNSAFE("the blocks linked from head_ through prev are live blocks this arena took from upstream") {
    for (const detail::arena_block *block = head_; block != nullptr; block = block->prev)
      total += block->size;
  }
  return total;
}

RELOCO_API std::size_t arena_allocator_context::block_count() const noexcept {
  std::size_t count = 0;
  RELOCO_UNSAFE("the blocks linked from head_ through prev are live blocks this arena took from upstream") {
    for (const detail::arena_block *block = head_; block != nullptr; block = block->prev)
      ++count;
  }
  return count;
}
