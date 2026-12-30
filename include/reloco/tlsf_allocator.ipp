// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file tlsf_allocator.ipp @brief Out-of-line bodies for
 * `tlsf_allocator_context` (see tlsf_allocator.hpp). Included from
 * tlsf_allocator.hpp itself, guarded on RELOCO_SHARED_PROVIDE_DEFINITIONS
 * (see reloco/detail/compat.hpp). Never included directly. */

// Size classes: first level = power of two, second level = sl_count linear steps within it. Sizes below small_size
// all share first level 0, split into steps of `unit`.
inline tlsf_allocator_context::mapping tlsf_allocator_context::map_insert(std::size_t size) noexcept {
  if (size < small_size)
    return mapping{0, static_cast<unsigned>(size >> unit_log2)};
  const unsigned top = 63U - leading_zeros(static_cast<std::uint64_t>(size));
  const auto sl = static_cast<unsigned>((size >> (top - sl_log2)) ^ sl_count);
  return mapping{top - (fl_shift - 1U), sl};
}

// The class to search for @p size: rounded up to the next class start, so every block found there is big enough.
inline optional<tlsf_allocator_context::mapping> tlsf_allocator_context::map_search(std::size_t size) noexcept {
  if (size >= small_size) {
    const unsigned top = 63U - leading_zeros(static_cast<std::uint64_t>(size));
    const std::size_t round = (std::size_t{1} << (top - sl_log2)) - 1;
    if (size > SIZE_MAX - round)
      return nullopt;
    size += round;
  }
  const mapping m = map_insert(size);
  if (m.fl >= fl_count)
    return nullopt;
  return m;
}

inline void tlsf_allocator_context::insert_free(detail::tlsf_block *b) const noexcept {
  RELOCO_UNSAFE("callers pass a free block of this context that is in no free list") {
    const mapping m = map_insert(size_of(b));
    detail::tlsf_block *head = heads_[m.fl][m.sl];
    b->size |= free_bit;
    b->prev_free = nullptr;
    b->next_free = head;
    if (head != nullptr)
      head->prev_free = b;
    heads_[m.fl][m.sl] = b;
    fl_bitmap_ |= std::uint64_t{1} << m.fl;
    sl_bitmap_[m.fl] |= 1U << m.sl;
    free_bytes_ += size_of(b);
  }
}

inline void tlsf_allocator_context::remove_free(detail::tlsf_block *b) const noexcept {
  RELOCO_UNSAFE("callers pass a block in one of this context's free lists") {
    const mapping m = map_insert(size_of(b));
    if (b->prev_free != nullptr)
      b->prev_free->next_free = b->next_free;
    else
      heads_[m.fl][m.sl] = b->next_free;
    if (b->next_free != nullptr)
      b->next_free->prev_free = b->prev_free;
    if (heads_[m.fl][m.sl] == nullptr) {
      sl_bitmap_[m.fl] &= ~(1U << m.sl);
      if (sl_bitmap_[m.fl] == 0)
        fl_bitmap_ &= ~(std::uint64_t{1} << m.fl);
    }
    b->size &= ~free_bit;
    free_bytes_ -= size_of(b);
  }
}

// A free block of at least @p size, removed from its list, or null. Two bitmap scans, no list walk.
inline detail::tlsf_block *tlsf_allocator_context::find_free(std::size_t size) const noexcept {
  const auto m = map_search(size);
  if (!m)
    return nullptr;
  unsigned fl = m->fl;
  std::uint32_t sl_map = sl_bitmap_[fl] & (~std::uint32_t{0} << m->sl);
  if (sl_map == 0) {
    const std::uint64_t fl_map = saturating_sum(fl, 1U) < 64 ? fl_bitmap_ & (~std::uint64_t{0} << (fl + 1)) : 0;
    if (fl_map == 0)
      return nullptr;
    fl = trailing_zeros(fl_map);
    sl_map = sl_bitmap_[fl];
  }
  const unsigned sl = trailing_zeros(sl_map);
  detail::tlsf_block *b = heads_[fl][sl];
  RELOCO_UNSAFE(
      "the bitmap says list [fl][sl] is not empty, so b is the head of a free list of this context (asserted)") {
    RELOCO_ASSERT(b != nullptr && size_of(b) >= size, "tlsf: bitmap and free lists disagree");
  }
  RELOCO_UNSAFE("b is the head of a free list of this context (asserted above), as remove_free requires") {
    remove_free(b);
  }
  return b;
}

// Merges free block @p b (not in a list) with free physical neighbours; returns the merged block, still unlisted.
inline detail::tlsf_block *tlsf_allocator_context::merge_free(detail::tlsf_block *b) const noexcept {
  RELOCO_UNSAFE("callers pass a free block of this context that is in no free list") {
    detail::tlsf_block *prev = b->prev_phys;
    if (prev != nullptr && is_free(prev)) {
      remove_free(prev);
      prev->size = size_of(prev) + header_size + size_of(b);
      b = prev;
      next_phys(b)->prev_phys = b;
    }
    detail::tlsf_block *next = next_phys(b);
    if (is_free(next)) {
      remove_free(next);
      b->size = size_of(b) + header_size + size_of(next);
      next_phys(b)->prev_phys = b;
    }
    return b;
  }
}

// Shrinks used block @p b to @p size payload bytes when the rest can form a block of its own, freeing the rest.
inline void tlsf_allocator_context::split_tail(detail::tlsf_block *b, std::size_t size) const noexcept {
  RELOCO_UNSAFE("callers pass a used block of this context") {
    const std::size_t have = size_of(b);
    if (have < saturating_sum(size, header_size, min_block))
      return; // the tail is split off only when it can form a block of its own

    auto *rest = block_at(payload(b) + size);
    rest->prev_phys = b;
    rest->size = have - size - header_size;
    b->size = size;
    next_phys(rest)->prev_phys = rest;
    insert_free(merge_free(rest));
  }
}

inline result<mem_block> tlsf_allocator_context::allocate_once(std::size_t size, std::size_t alignment) const noexcept {
  if (alignment <= unit) {
    detail::tlsf_block *b = find_free(size);
    if (b == nullptr)
      return reloco::unexpected(error::allocation_failed);
    RELOCO_UNSAFE("b is a used block of this context, just taken from a free list (and then trimmed)") {
      split_tail(b, size);
      return mem_block{payload(b), size_of(b)};
    }
  }

  // Over-aligned: take enough for the worst padding, then split the padding off the front as a free block.
  const std::size_t gap_min = header_size + min_block;
  if (size > SIZE_MAX - alignment - gap_min)
    return reloco::unexpected(error::allocation_failed);
  detail::tlsf_block *b = find_free(size + alignment + gap_min);
  if (b == nullptr)
    return reloco::unexpected(error::allocation_failed);
  const auto start = reinterpret_cast<std::uintptr_t>(payload(b));
  std::uintptr_t aligned = (start + alignment - 1) & ~(static_cast<std::uintptr_t>(alignment) - 1);
  if (aligned != start && aligned - start < gap_min)
    aligned = (start + gap_min + alignment - 1) & ~(static_cast<std::uintptr_t>(alignment) - 1);
  const auto gap = static_cast<std::size_t>(aligned - start);
  if (gap != 0) {
    RELOCO_UNSAFE("gap is below the size of b, so the moved header lies inside b") {
      auto *moved = block_at(payload(b) + gap - header_size);
      moved->prev_phys = b;
      moved->size = size_of(b) - gap;
      b->size = gap - header_size;
      next_phys(moved)->prev_phys = moved;
      insert_free(merge_free(b)); // the block before b is never free, so this only lists it
      b = moved;
    }
  }
  RELOCO_UNSAFE("b is a used block of this context, just taken from a free list (and then trimmed)") {
    split_tail(b, size);
    return mem_block{payload(b), size_of(b)};
  }
}

inline result<void> tlsf_allocator_context::grow(std::size_t size, std::size_t alignment) const noexcept {
  RELOCO_UNSAFE("Takes a new pool from the upstream; this context owns it and returns it in release().") {
    if (!upstream_)
      return reloco::unexpected(error::allocation_failed);
    // A pool whose single block lands in a class that map_search(size + padding) will look in.
    std::size_t need = size;
    if (alignment > unit) {
      if (need > SIZE_MAX - alignment - header_size - min_block)
        return reloco::unexpected(error::allocation_failed);
      need += alignment + header_size + min_block;
    }
    if (need >= small_size) {
      const unsigned top = 63U - leading_zeros(static_cast<std::uint64_t>(need));
      const std::size_t round = std::size_t{1} << (top - sl_log2);
      if (need > SIZE_MAX - round)
        return reloco::unexpected(error::allocation_failed);
      need += round;
    }
    if (need > SIZE_MAX - pool_overhead)
      return reloco::unexpected(error::allocation_failed);
    std::size_t bytes = need + pool_overhead;
    if (bytes < grow_size_)
      bytes = grow_size_;
    auto raw = upstream_->allocate(bytes, alignof(std::max_align_t));
    if (!raw)
      return reloco::unexpected(raw.error());
    add_region(static_cast<std::byte *>(raw->ptr), raw->size, true);
    return {};
  }
}

inline void tlsf_allocator_context::add_region(std::byte *start, std::size_t bytes, bool owned) const noexcept {
  RELOCO_UNSAFE("callers pass bytes of writable memory at start that nothing else uses while this context lives") {
    auto *pool = static_cast<detail::tlsf_pool *>(static_cast<void *>(start));
    pool->next = pools_;
    pool->bytes = bytes;
    pool->owned = owned;
    pools_ = pool;

    constexpr std::size_t pool_header = (sizeof(detail::tlsf_pool) + unit - 1) / unit * unit;
    // the region holds bytes bytes; the pool header and the first and end blocks fit in it, as add_pool checked

    auto *first = block_at(start + pool_header);
    std::size_t usable = (bytes - pool_header - 2 * header_size) / unit * unit;
    if (usable > max_block)
      usable = max_block;
    first->prev_phys = nullptr;
    first->size = usable;
    detail::tlsf_block *end = next_phys(first);
    end->prev_phys = first;
    end->size = 0; // used, size 0: stops merging at the end of the pool
    insert_free(first);
  }
}

inline void tlsf_allocator_context::take(tlsf_allocator_context &other) noexcept {
  upstream_ = other.upstream_;
  grow_size_ = other.grow_size_;
  fl_bitmap_ = std::exchange(other.fl_bitmap_, 0);
  sl_bitmap_ = other.sl_bitmap_;
  heads_ = other.heads_;
  pools_ = std::exchange(other.pools_, nullptr);
  free_bytes_ = std::exchange(other.free_bytes_, 0);
  other.sl_bitmap_ = {};
  other.heads_ = {};
}

RELOCO_API result<void> tlsf_allocator_context::add_pool(span<std::byte> memory) noexcept {
  RELOCO_UNSAFE("Lays the pool and block headers out inside memory the caller gave for exactly that use.") {
    auto start = reinterpret_cast<std::uintptr_t>(memory.data());
    const std::uintptr_t aligned = (start + unit - 1) & ~(static_cast<std::uintptr_t>(unit) - 1);
    const auto skip = static_cast<std::size_t>(aligned - start);
    if (memory.size() < skip || memory.size() - skip < pool_overhead + min_block)
      return reloco::unexpected(error::invalid_argument);
    add_region(memory.data() + skip, memory.size() - skip, false);
    return {};
  }
}

RELOCO_API result<mem_block> tlsf_allocator_context::allocate(std::size_t bytes, std::size_t alignment) const noexcept {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0)
    return reloco::unexpected(error::invalid_argument);
  if (bytes > SIZE_MAX - unit)
    return reloco::unexpected(error::allocation_failed);
  std::size_t size = round_up(bytes);
  if (size < min_block)
    size = min_block;
  if (auto got = allocate_once(size, alignment))
    return got;
  if (auto grown = grow(size, alignment); !grown)
    return reloco::unexpected(grown.error());
  return allocate_once(size, alignment);
}

RELOCO_API void tlsf_allocator_context::deallocate(void *ptr, std::size_t) const noexcept {
  RELOCO_UNSAFE("callers pass a block this allocator returned, with its size, and do not use it afterwards") {
    if (ptr == nullptr)
      return;
    detail::tlsf_block *b = block_of(ptr);
    RELOCO_UNSAFE("this function's contract: ptr is a live block of this context, so b is its header") {
      RELOCO_ASSERT(!is_free(b), "tlsf_allocator: double free");
    }
    RELOCO_UNSAFE("this function's contract: ptr is a live block of this context, and it is not free (asserted above): "
                  "merging and listing it frees it once") {
      insert_free(merge_free(b));
    }
  }
}

RELOCO_API result<std::size_t> tlsf_allocator_context::expand_in_place(void *ptr, std::size_t,
                                                                       std::size_t new_size) const noexcept {
  RELOCO_UNSAFE("callers pass a live block this allocator returned, with its current size") {
    detail::tlsf_block *b = block_of(ptr);
    if (new_size > SIZE_MAX - unit)
      return reloco::unexpected(error::allocation_failed);
    const std::size_t want = round_up(new_size) < min_block ? min_block : round_up(new_size);
    RELOCO_UNSAFE("this function's contract: ptr is a live block of this context, so b is its header") {
      if (size_of(b) >= want)
        return size_of(b);
    }
    detail::tlsf_block *next = next_phys(b);
    RELOCO_UNSAFE("this function's contract: ptr is a live block of this context; next is its physical neighbour (a "
                  "sentinel ends every pool), removed from its free list before being absorbed") {
      if (!is_free(next) || saturating_sum(size_of(b), header_size, size_of(next)) < want)
        return reloco::unexpected(error::allocation_failed);
      remove_free(next);
      b->size = size_of(b) + header_size + size_of(next);
      next_phys(b)->prev_phys = b;
    }
    RELOCO_UNSAFE("this function's contract: ptr is a live block of this context, resized above") {
      split_tail(b, want);
      return size_of(b);
    }
  }
}

RELOCO_API result<mem_block> tlsf_allocator_context::reallocate(void *ptr, std::size_t old_size, std::size_t new_size,
                                                                std::size_t alignment) const noexcept {
  RELOCO_UNSAFE(
      "callers pass null or a live block this allocator returned, with its size, and use only the result afterwards") {
    if (ptr == nullptr)
      return allocate(new_size, alignment);
    detail::tlsf_block *b = block_of(ptr);
    RELOCO_UNSAFE("this function's contract: ptr is a live block of this context, so b is its header") {
      if (new_size <= size_of(b)) {
        const std::size_t want = round_up(new_size) < min_block ? min_block : round_up(new_size);
        split_tail(b, want);
        return mem_block{ptr, size_of(b)};
      }
    }
    RELOCO_UNSAFE("this function's contract: ptr is a live block of this context, as expand_in_place requires") {
      if (auto grown = expand_in_place(ptr, old_size, new_size))
        return mem_block{ptr, *grown};
    }
    auto moved = allocate(new_size, alignment);
    if (!moved)
      return moved;
    RELOCO_UNSAFE("this function's contract: ptr is a live block of this context; moved holds at least new_size bytes, "
                  "and keep is at most both sizes") {
      const std::size_t keep = old_size < size_of(b) ? old_size : size_of(b);

      std::memcpy(moved->ptr, ptr, keep);

      deallocate(ptr, old_size);
      return moved;
    }
  }
}

RELOCO_API void tlsf_allocator_context::release() noexcept {
  RELOCO_UNSAFE("Returns the owned pools to the upstream, once; every allocation from them has ended.") {
    detail::tlsf_pool *pool = pools_;
    pools_ = nullptr;
    while (pool != nullptr) {
      detail::tlsf_pool *next = pool->next;
      if (pool->owned && upstream_)
        upstream_->deallocate(pool, pool->bytes);
      pool = next;
    }
    fl_bitmap_ = 0;
    sl_bitmap_ = {};
    heads_ = {};
    free_bytes_ = 0;
  }
}

RELOCO_API std::size_t tlsf_allocator_context::pool_count() const noexcept {
  std::size_t count = 0;
  RELOCO_UNSAFE("pools_ links the pools this context took from upstream, each live until release()") {
    for (const detail::tlsf_pool *pool = pools_; pool != nullptr; pool = pool->next)
      ++count;
  }
  return count;
}

RELOCO_API std::size_t tlsf_allocator_context::usable_size(const void *ptr) const noexcept {
  RELOCO_UNSAFE("this function's contract: ptr is a live block of this context") { return size_of(block_of(ptr)); }
}
