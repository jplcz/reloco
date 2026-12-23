// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule E4: memory is returned to the allocator that handed it out. Safe code never pairs allocate and deallocate
// itself (they are unsafe-tier functions); containers carry their allocator with their storage, so moving or
// swapping containers built from different allocators moves the allocator along.
//
// Rust:      Box<T, A> and Vec<T, A> keep their allocator; Allocator::deallocate is unsafe.
// Prevents:  freeing into the wrong heap, which corrupts it or frees memory still in use.
// Derived:   calls to unsafe-tier allocation functions outside unsafe code (X1); container operations are checked
//            by running them (the good cases).

#include "rules.hpp"

#include <reloco/arena_allocator.hpp>
#include <reloco/malloc_allocator.hpp>
#include <reloco/value_ref.hpp>
#include <reloco/vector.hpp>

#include <mutex>
#include <utility>

using rules::sink;

// case: bad free_into_another_allocator run
void bad_free_into_another_allocator() {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  reloco::allocator_ref from;
  RELOCO_UNSAFE("the arena and everything built from it stay on this thread") { from = arena.ref(); }
  reloco::allocator_ref to = reloco::default_allocator();
  auto block = from.allocate(64, 8); // expect: reloco-unsafe
  to.deallocate(block->ptr, 64);     // expect: reloco-unsafe
}

// case: good move_assign_across_allocators run
void good_move_assign_across_allocators() {
  reloco::arena_allocator arena{reloco::arena_allocator_context(1024)};
  reloco::allocator_ref ar;
  RELOCO_UNSAFE("the arena and everything built from it stay on this thread") { ar = arena.ref(); }
  reloco::vector<int> a(ar);
  for (int i = 0; i < 8; ++i)
    (void)a.try_push_back(i);
  reloco::vector<int> b;
  (void)b.try_push_back(1);
  b = std::move(a); // b frees its own block into the default allocator and takes the arena along
  for (int i = 0; i < 64; ++i)
    (void)b.try_push_back(i);
  sink(b[0]);
}

// case: good swap_across_allocators run
void good_swap_across_allocators() {
  reloco::malloc_allocator<std::mutex> heap{reloco::default_allocator(), 64 * 1024}; // locked: Sync, safe ref()
  reloco::vector<int> a(heap.ref());
  (void)a.try_push_back(1);
  {
    reloco::vector<int> b;
    (void)b.try_push_back(2);
    std::swap(a, b);
  }
  for (int i = 0; i < 64; ++i)
    (void)a.try_push_back(i);
  sink(a[0]);
}

// case: good raw_block_from_an_unsafe_allocate_needs_no_lifetimebound
// Rust's `unsafe fn alloc(&self, ..) -> *mut u8`: a raw block carries no lifetime, so an allocator trait handing on
// its context's blocks says nothing about the context.
namespace e4 {
struct block_source {
  RELOCO_UNSAFE("callers free the block exactly once, through this source")
  [[nodiscard]] reloco::result<reloco::mem_block> take(std::size_t bytes) const noexcept RELOCO_LIFETIMEBOUND {
    return reloco::mem_block{.ptr = nullptr, .size = bytes};
  }
};
RELOCO_UNSAFE("callers free the block exactly once, through this source")
[[nodiscard]] inline reloco::result<reloco::mem_block> take_from(reloco::value_ref<const block_source> source,
                                                                 std::size_t bytes) noexcept {
  RELOCO_UNSAFE("the block is the caller's to free") { return source->take(bytes); }
}
} // namespace e4
void good_raw_block_from_an_unsafe_allocate_needs_no_lifetimebound() {
  const e4::block_source source;
  RELOCO_UNSAFE("the block is null, nothing to free") {
    sink(e4::take_from(reloco::value_ref(source), 16).has_value());
  }
}
