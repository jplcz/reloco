// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/allocator.hpp>
#include <reloco/cell.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/heap_allocator.hpp>
#include <reloco/int_ops.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>

namespace {

// Stateful example backend: a bump-pointer arena, mirroring
// reloco_legacy's stack_allocator. Exercises expand_in_place while
// deliberately omitting reallocate/advise so the "unsupported operation"
// path is covered too.
struct arena_allocator_context {
  std::byte *buffer;
  std::size_t capacity;
  reloco::cell<std::size_t> offset{0}; // bumped through shared access, as bumpalo's `Cell`
};

struct arena_allocator_tag {};

} // namespace

// Its offset changes through shared access with no lock: not Sync, so allocator_ref takes it only unsafely.
template <>
struct RELOCO_UNSAFE("a negative impl: it states what the derivation finds, for the C++ trait too")
    reloco::is_sync<arena_allocator_context> : std::false_type {};

template <> struct reloco::allocator_traits<arena_allocator_tag> {
  using context_type = arena_allocator_context;

  static reloco::result<reloco::mem_block> allocate(reloco::value_ref<const context_type> ctx, std::size_t bytes,
                                                    std::size_t alignment) noexcept {

    RELOCO_UNSAFE("offset never exceeds capacity, and std::align keeps the block within the space left") {
      void *current = ctx->buffer + ctx->offset.get();
      std::size_t space = ctx->capacity - ctx->offset.get();
      void *aligned = std::align(alignment, bytes, current, space);
      if (!aligned)
        return reloco::unexpected(reloco::error::allocation_failed);
      ctx->offset.set(static_cast<std::size_t>(static_cast<std::byte *>(aligned) - ctx->buffer) + bytes);

      return reloco::mem_block{aligned, bytes};
    }
  }

  static void deallocate(reloco::value_ref<const context_type>, void *, std::size_t) noexcept {}

  static reloco::result<std::size_t> expand_in_place(reloco::value_ref<const context_type> ctx, void *ptr,
                                                     std::size_t old_size, std::size_t new_size) noexcept {

    RELOCO_UNSAFE("ptr + old_size is compared against the end of the last allocation, inside buffer") {
      bool is_last_allocation = static_cast<std::byte *>(ptr) + old_size == ctx->buffer + ctx->offset.get();

      if (is_last_allocation) {
        std::size_t added = new_size - old_size;
        if (reloco::saturating_sum(ctx->offset.get(), added) <= ctx->capacity) {
          ctx->offset.set(ctx->offset.get() + added);
          return new_size;
        }
      }
      return reloco::unexpected(reloco::error::unsupported_operation);
    }
  }
};

TEST(AllocatorTest, HeapBackendAllocatesReallocatesAndDeallocates) {
  reloco::allocator_ref heap = reloco::allocator<reloco::heap_allocator_tag>::ref();

  RELOCO_UNSAFE("the test frees each block it allocates once, through the same allocator, with the size it was given") {
    auto blk = heap.allocate(64, 8);
    ASSERT_TRUE(blk);
    EXPECT_NE(blk->ptr, nullptr);
    EXPECT_EQ(blk->size, 64u);

    ASSERT_TRUE(heap.can_reallocate());
    auto grown = heap.reallocate(blk->ptr, 64, 128, 8);
    ASSERT_TRUE(grown);
    EXPECT_EQ(grown->size, 128u);

    heap.deallocate(grown->ptr, 128);

    EXPECT_FALSE(heap.can_expand_in_place());
    EXPECT_FALSE(heap.can_advise());
  }
}

TEST(AllocatorTest, StatefulArenaBackendViaOwningWrapper) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds; pointer fields are set to live objects "
                "the test made") {
    alignas(64) std::byte storage[256] = {};
    reloco::allocator<arena_allocator_tag> arena{arena_allocator_context{storage, sizeof(storage)}};
    reloco::allocator_ref ref;
    RELOCO_UNSAFE("ref and the arena stay on this thread") { ref = arena.ref(); }

    RELOCO_UNSAFE(
        "the test frees each block it allocates once, through the same allocator, with the size it was given") {
      auto a1 = ref.allocate(16, 8);
      ASSERT_TRUE(a1);

      ASSERT_TRUE(ref.can_expand_in_place());
      auto grown = ref.expand_in_place(a1->ptr, 16, 32);
      ASSERT_TRUE(grown);
      EXPECT_EQ(*grown, 32u);

      EXPECT_FALSE(ref.can_reallocate());
      EXPECT_FALSE(ref.can_advise());

      ref.deallocate(a1->ptr, 32);
    }
  }
}

TEST(AllocatorTest, StatefulBackendCanBindACallerOwnedContextDirectly) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds; pointer fields are set to live objects "
                "the test made") {
    alignas(64) std::byte storage[256] = {};
    arena_allocator_context ctx{storage, sizeof(storage)};
    reloco::allocator_ref ref;
    RELOCO_UNSAFE("ref and ctx stay on this thread") {
      ref = reloco::allocator_ref::unsynchronized(arena_allocator_tag{}, ctx);
    }

    RELOCO_UNSAFE(
        "the test frees each block it allocates once, through the same allocator, with the size it was given") {
      auto a = ref.allocate(8, 8);
      ASSERT_TRUE(a);
      ref.deallocate(a->ptr, 8);
    }
  }
}

TEST(AllocatorTest, DefaultConstructedRefIsInvalid) {
  reloco::allocator_ref ref;
  EXPECT_FALSE(static_cast<bool>(ref));

  RELOCO_UNSAFE("an invalid allocator returns no block, so there is nothing to free") {
    auto blk = ref.allocate(16, 8);

    ASSERT_FALSE(blk);
    EXPECT_EQ(blk.error(), reloco::error::unsupported_operation);
  }
}

TEST(AllocatorTest, DefaultAllocatorIsBackedByTheProcessHeap) {
  reloco::allocator_ref def = reloco::default_allocator();
  ASSERT_TRUE(static_cast<bool>(def));

  RELOCO_UNSAFE("the test frees each block it allocates once, through the same allocator, with the size it was given") {
    auto blk = def.allocate(32, 8);
    ASSERT_TRUE(blk);
    EXPECT_NE(blk->ptr, nullptr);
    def.deallocate(blk->ptr, 32);
  }
}

// Rounded up to the alignment, nearly everything became one small block.
TEST(AllocatorTest, TheHeapRefusesSizesThatNoObjectHas) {
  const reloco::allocator_ref heap = reloco::allocator<reloco::heap_allocator_tag>::ref();
  RELOCO_UNSAFE("the test frees the one block that it allocates, with its size") {
    for (const std::size_t bytes : {SIZE_MAX, SIZE_MAX - 8, SIZE_MAX - 4096, SIZE_MAX / 2 + 1}) {
      for (const std::size_t alignment : {std::size_t{1}, std::size_t{16}, std::size_t{64}, std::size_t{4096}}) {
        EXPECT_FALSE(heap.allocate(bytes, alignment).has_value()) << bytes << ' ' << alignment;
      }
    }
    auto block = heap.allocate(100, 64);
    ASSERT_TRUE(block.has_value());
    const auto larger = heap.reallocate(block->ptr, 100, SIZE_MAX - 8, 64);
    EXPECT_FALSE(larger.has_value());
    if (!larger.has_value()) {
      heap.deallocate(block->ptr, 100);
    }
  }
}
