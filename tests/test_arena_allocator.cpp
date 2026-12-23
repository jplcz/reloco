// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/arena_allocator.hpp>
#include <reloco/cell.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>

namespace {

// Counts upstream traffic so tests can see blocks come and go.
struct counting_context {
  reloco::cell<int> live{0}; // bumped through shared access (allocator operations take `&self`)
  reloco::cell<int> total{0};
};

struct counting_tag {};

} // namespace

namespace reloco {
template <> struct allocator_traits<counting_tag> {
  using context_type = counting_context;
  static result<mem_block> allocate(value_ref<const context_type> ctx, std::size_t bytes,
                                    std::size_t alignment) noexcept {
    RELOCO_UNSAFE("the counting backend hands out default-allocator blocks; deallocate returns each one exactly once") {
      auto block = default_allocator().allocate(bytes, alignment);
      if (block) {
        ctx->live.set(ctx->live.get() + 1);
        ctx->total.set(ctx->total.get() + 1);
      }
      return block;
    }
  }
  static void deallocate(value_ref<const context_type> ctx, void *ptr, std::size_t bytes) noexcept {
    RELOCO_UNSAFE("test code: unsafe APIs are called under their documented contracts, on objects the test owns") {
      ctx->live.set(ctx->live.get() - 1);
      RELOCO_UNSAFE("the arena returns only blocks this backend allocated, each once") {
        default_allocator().deallocate(ptr, bytes);
      }
    }
  }
};
} // namespace reloco

namespace {

using counting_allocator = reloco::allocator<counting_tag>;

class ArenaAllocatorTest : public ::testing::Test {
protected:
  counting_allocator upstream{counting_context{}};
  reloco::arena_allocator arena;
  reloco::allocator_ref ref;

  RELOCO_UNSAFE("upstream and arena are members declared before what borrows them, so they outlive the handles; the "
                "fixture runs on one thread")
  ArenaAllocatorTest() : arena{reloco::arena_allocator_context(1024, upstream.ref())}, ref{arena.ref()} {}

  int live_blocks() {
    RELOCO_UNSAFE("test code: unsafe APIs are called under their documented contracts, on objects the test owns") {
      return upstream.context()->live.get();
    }
  }
};

TEST_F(ArenaAllocatorTest, AllocatesLazilyAndAligned) {
  EXPECT_EQ(0, live_blocks());
  RELOCO_UNSAFE("the arena owns the blocks; the test only reads addresses and lets the arena release them") {
    auto a = ref.allocate(10, 1);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(1, live_blocks());
    auto b = ref.allocate(16, 64);
    ASSERT_TRUE(b.has_value());
    EXPECT_EQ(0u, reinterpret_cast<std::uintptr_t>(b->ptr) % 64);
    EXPECT_EQ(1, live_blocks());
    EXPECT_TRUE(ref.can_expand_in_place());
  }
}

TEST_F(ArenaAllocatorTest, ChainsBlocksAndGivesLargeRequestsTheirOwn) {
  RELOCO_UNSAFE(
      "the arena owns the blocks, released with the arena; big holds 10000 bytes, so indexes 0 and 9999 are in range") {
    for (int i = 0; i < 20; ++i)
      ASSERT_TRUE(ref.allocate(100, 8).has_value());
  }
  EXPECT_GE(live_blocks(), 2);
  RELOCO_UNSAFE(
      "the arena owns the blocks, released with the arena; big holds 10000 bytes, so indexes 0 and 9999 are in range") {
    const auto big = ref.allocate(10000, 16);
    ASSERT_TRUE(big.has_value());
    auto *bytes = static_cast<std::byte *>(big->ptr);
    bytes[0] = std::byte{1};
    bytes[9999] = std::byte{2};
    EXPECT_EQ(static_cast<std::size_t>(live_blocks()), arena.context()->block_count());
    EXPECT_GE(arena.context()->bytes_reserved(), 10000u);
  }
}

TEST_F(ArenaAllocatorTest, LastAllocationRollsBackAndGrowsInPlace) {
  RELOCO_UNSAFE(
      "the arena allocated a, so expanding and freeing it are valid; the freed tail is only compared by address") {
    auto a = ref.allocate(32, 8);
    ASSERT_TRUE(a.has_value());
    auto grown = ref.expand_in_place(a->ptr, 32, 64);
    ASSERT_TRUE(grown.has_value());
    EXPECT_EQ(64u, *grown);
    ref.deallocate(a->ptr, 64);
    auto again = ref.allocate(8, 8);
    ASSERT_TRUE(again.has_value());
    EXPECT_EQ(a->ptr, again->ptr); // the freed tail was reused
    auto other = ref.allocate(8, 8);
    ASSERT_TRUE(other.has_value());
    EXPECT_FALSE(ref.expand_in_place(again->ptr, 8, 16).has_value());
  } // no longer the last one
}

TEST_F(ArenaAllocatorTest, ResetKeepsOneBlock) {
  RELOCO_UNSAFE("test code: unsafe APIs are called under their documented contracts, on objects the test owns") {
    RELOCO_UNSAFE("the arena owns the blocks and releases them when reset or destroyed") {
      for (int i = 0; i < 40; ++i)
        ASSERT_TRUE(ref.allocate(100, 8).has_value());
    }
    ASSERT_GT(live_blocks(), 1);
    arena.context()->reset();
    EXPECT_EQ(1, live_blocks());
    const int before = upstream.context()->total.get();
    RELOCO_UNSAFE("the arena owns the blocks and releases them when reset or destroyed") {
      for (int i = 0; i < 5; ++i)
        ASSERT_TRUE(ref.allocate(100, 8).has_value());
    }
    EXPECT_EQ(before, upstream.context()->total.get()); // served from the kept block
  }
}

TEST_F(ArenaAllocatorTest, MarkAndRewindFreeLaterBlocks) {
  RELOCO_UNSAFE(
      "the arena owns the blocks; rewind frees the later ones and the test uses only first and next afterwards") {
    auto first = ref.allocate(64, 8);
    ASSERT_TRUE(first.has_value());
    const reloco::arena_mark m = arena.context()->mark();
    for (int i = 0; i < 40; ++i)
      ASSERT_TRUE(ref.allocate(100, 8).has_value());
    ASSERT_GT(live_blocks(), 1);
    arena.context()->rewind(m);
    EXPECT_EQ(1, live_blocks());
    auto next = ref.allocate(8, 8);
    ASSERT_TRUE(next.has_value());
    EXPECT_EQ(static_cast<std::byte *>(first->ptr) + 64, next->ptr);
    arena.context()->rewind(reloco::arena_mark{}); // the empty mark: back to nothing
    EXPECT_EQ(0, live_blocks());
  }
}

TEST_F(ArenaAllocatorTest, ReallocateGrowsInPlaceShrinksAndMoves) {
  ASSERT_TRUE(ref.can_reallocate());
  RELOCO_UNSAFE(
      "each reallocate gets the live block the previous call returned; a holds 16 bytes, so index 0 is in range") {
    auto a = ref.allocate(16, 8);
    ASSERT_TRUE(a.has_value());
    static_cast<unsigned char *>(a->ptr)[0] = 42;
    auto grown = ref.reallocate(a->ptr, 16, 48, 8);
    ASSERT_TRUE(grown.has_value());
    EXPECT_EQ(a->ptr, grown->ptr); // newest allocation: grown in place
    auto shrunk = ref.reallocate(grown->ptr, 48, 8, 8);
    ASSERT_TRUE(shrunk.has_value());
    auto next = ref.allocate(8, 8);
    ASSERT_TRUE(next.has_value());
    EXPECT_EQ(static_cast<std::byte *>(a->ptr) + 8, next->ptr); // the shrunk tail was given back
    auto moved = ref.reallocate(a->ptr, 8, 64, 8);
    ASSERT_TRUE(moved.has_value());
    EXPECT_NE(a->ptr, moved->ptr);
    EXPECT_EQ(42, static_cast<unsigned char *>(moved->ptr)[0]);
  }
}

TEST_F(ArenaAllocatorTest, ReleaseAndDestructorReturnEverything) {
  RELOCO_UNSAFE("test code: unsafe APIs are called under their documented contracts, on objects the test owns") {
    {
      reloco::arena_allocator scoped{reloco::arena_allocator_context(512, upstream.ref())};
      RELOCO_UNSAFE("the arenas own the blocks and release them when released or destroyed") {
        for (int i = 0; i < 10; ++i)
          ASSERT_TRUE(scoped.ref().allocate(200, 8).has_value());
      }
      EXPECT_GT(live_blocks(), 1);
    }
    EXPECT_EQ(0, live_blocks());
    RELOCO_UNSAFE("the arenas own the blocks and release them when released or destroyed") {
      ASSERT_TRUE(ref.allocate(8, 8).has_value());
    }
    arena.context()->release();
    EXPECT_EQ(0, live_blocks());
  }
}

TEST_F(ArenaAllocatorTest, RejectsBadAlignment) {
  RELOCO_UNSAFE("a rejected request returns no block, so there is nothing to free") {
    const auto r = ref.allocate(8, 3);
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(reloco::error::invalid_argument, r.error());
  }
}

TEST_F(ArenaAllocatorTest, BacksAVector) {
  reloco::vector<int> v(ref);
  for (int i = 0; i < 1000; ++i)
    ASSERT_TRUE(v.try_push_back(i).has_value());
  EXPECT_EQ(1000u, v.size());
  EXPECT_EQ(999, v[999]);
}

} // namespace
