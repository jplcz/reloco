// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include "reloco/heap_allocator.hpp"
#include "reloco/malloc_allocator.hpp"
#include "reloco/mutex.hpp"
#include "reloco/spin_lock.hpp"

#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <type_traits>

namespace reloco {
namespace {

// Tracks every allocate/deallocate call made against an upstream so tests
// can verify malloc_allocator actually returns idle arenas to it.
class TrackingUpstream {
public:
  static int live_allocations;

  [[nodiscard]] static result<mem_block> allocate(std::size_t bytes, std::size_t alignment) noexcept {
    RELOCO_UNSAFE("a forwarding test allocator: it hands the heap's block on unchanged") {
      auto res = allocator<heap_allocator_tag>::ref().allocate(bytes, alignment);
      if (res)
        ++live_allocations;
      return res;
    }
  }

  static void deallocate(void *ptr, std::size_t bytes) noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      --live_allocations;
      RELOCO_UNSAFE("the block came from the matching allocate, with its size, and is freed once") {
        allocator<heap_allocator_tag>::ref().deallocate(ptr, bytes);
      }
    }
  }
};

int TrackingUpstream::live_allocations = 0;

struct tracking_upstream_tag {};

} // namespace

template <> struct allocator_traits<tracking_upstream_tag> {
  using context_type = void;

  [[nodiscard]] static result<mem_block> allocate(std::size_t bytes, std::size_t alignment) noexcept {
    return TrackingUpstream::allocate(bytes, alignment);
  }

  static void deallocate(void *ptr, std::size_t bytes) noexcept { TrackingUpstream::deallocate(ptr, bytes); }
};

namespace {

allocator_ref heap_ref() { return allocator<heap_allocator_tag>::ref(); }

allocator_ref tracking_ref() { return allocator<tracking_upstream_tag>::ref(); }

class MallocAllocatorTest : public ::testing::Test {
protected:
  void SetUp() override {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      TrackingUpstream::live_allocations = 0;
    }
  }

  static constexpr std::size_t default_arena_bytes = 4096;

  malloc_allocator<> heap{heap_ref(), default_arena_bytes};
  allocator_ref ref;

  MallocAllocatorTest() : ref{test_ref(heap)} {}
};

TEST_F(MallocAllocatorTest, IsNeitherCopyableNorMovable) {
  static_assert(!std::is_copy_constructible_v<malloc_allocator<>>);
  static_assert(!std::is_move_constructible_v<malloc_allocator<>>);
  static_assert(!std::is_copy_assignable_v<malloc_allocator<>>);
  static_assert(!std::is_move_assignable_v<malloc_allocator<>>);
}

TEST_F(MallocAllocatorTest, CapabilitiesDetectedCorrectly) {
  EXPECT_TRUE(ref.can_expand_in_place());
  EXPECT_TRUE(ref.can_reallocate());
  EXPECT_FALSE(ref.can_advise());
}

TEST_F(MallocAllocatorTest, BasicMallocFreeRoundTrip) {
  RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                "block only within its size while it is live") {
    auto res = heap.malloc(64);
    ASSERT_TRUE(res.has_value());
    EXPECT_NE(res->ptr, nullptr);
    EXPECT_GE(res->size, 64U);
    std::memset(res->ptr, 0xAB, 64);
    heap.free(res->ptr);
  }
}

TEST_F(MallocAllocatorTest, AllocatedBlocksAreDistinctAndWritable) {
  RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                "block only within its size while it is live") {
    auto a = heap.malloc(32);
    auto b = heap.malloc(48);
    ASSERT_TRUE(a.has_value());
    ASSERT_TRUE(b.has_value());
    EXPECT_NE(a->ptr, b->ptr);
    std::memset(a->ptr, 0x11, 32);
    std::memset(b->ptr, 0x22, 48);
    EXPECT_EQ(static_cast<unsigned char *>(a->ptr)[0], 0x11);
    EXPECT_EQ(static_cast<unsigned char *>(b->ptr)[0], 0x22);
    heap.free(a->ptr);
    heap.free(b->ptr);
  }
}

TEST_F(MallocAllocatorTest, MemalignHonorsVariousAlignments) {
  for (std::size_t alignment : {8U, 16U, 32U, 64U, 128U, 256U}) {
    RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                  "block only within its size while it is live") {
      auto res = heap.memalign(alignment, 24);
      ASSERT_TRUE(res.has_value()) << "alignment " << alignment;
      EXPECT_EQ(reinterpret_cast<std::uintptr_t>(res->ptr) % alignment, 0U);
      heap.free(res->ptr);
    }
  }
}

TEST_F(MallocAllocatorTest, MemalignHonorsOverMaxAlignAlignment) {
  // Request an alignment well beyond alignof(std::max_align_t) to ensure
  // the back-offset trick correctly handles large alignment slack too.
  constexpr std::size_t big_alignment = 512;
  RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                "block only within its size while it is live") {
    auto res = heap.memalign(big_alignment, 16);
    ASSERT_TRUE(res.has_value());
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(res->ptr) % big_alignment, 0U);
    heap.free(res->ptr);
  }
}

TEST_F(MallocAllocatorTest, ReallocGrowsInPlaceViaForwardCoalescing) {
  RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                "block only within its size while it is live") {
    auto a = heap.malloc(32);
    auto b = heap.malloc(32);
    ASSERT_TRUE(a.has_value());
    ASSERT_TRUE(b.has_value());
    void *a_ptr = a->ptr;
    heap.free(b->ptr); // frees the block immediately after `a`, enabling in-place growth

    auto grown = heap.realloc(a_ptr, 48);
    ASSERT_TRUE(grown.has_value());
    EXPECT_EQ(grown->ptr, a_ptr); // should not have moved
    heap.free(grown->ptr);
  }
}

TEST_F(MallocAllocatorTest, ReallocGrowsByMovingWhenNoRoom) {
  RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                "block only within its size while it is live") {
    auto a = heap.malloc(32);
    auto b = heap.malloc(32);
    ASSERT_TRUE(a.has_value());
    ASSERT_TRUE(b.has_value());
    std::memset(a->ptr, 0x55, 32);
    void *a_ptr = a->ptr;

    // `b` is still live immediately after `a`, so growth must move the block.
    auto grown = heap.realloc(a_ptr, default_arena_bytes); // much bigger than remaining arena room
    ASSERT_TRUE(grown.has_value());
    EXPECT_NE(grown->ptr, a_ptr);
    EXPECT_EQ(static_cast<unsigned char *>(grown->ptr)[0], 0x55);
    EXPECT_EQ(static_cast<unsigned char *>(grown->ptr)[31], 0x55);

    heap.free(grown->ptr);
    heap.free(b->ptr);
  }
}

TEST_F(MallocAllocatorTest, FailedExpandInPlaceLeavesTheBlockAsItWas) {
  // a, a free gap, then c in use: growing a past the gap must fail and change nothing. It used to keep the gap
  // (without its footer), so freeing c coalesced backward into the gap and the next allocation landed inside a.
  RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                "block only within its size while it is live") {
    auto a = heap.malloc(32);
    auto b = heap.malloc(32);
    auto c = heap.malloc(32);
    ASSERT_TRUE(a.has_value() && b.has_value() && c.has_value());
    heap.free(b->ptr);

    EXPECT_FALSE(ref.expand_in_place(a->ptr, a->size, a->size + 1000).has_value());
    auto same = ref.expand_in_place(a->ptr, a->size, a->size);
    ASSERT_TRUE(same.has_value());
    EXPECT_EQ(*same, a->size);

    heap.free(c->ptr);
    auto d = heap.malloc(64);
    ASSERT_TRUE(d.has_value());
    std::memset(a->ptr, 0xA5, a->size);
    std::memset(d->ptr, 0x5A, d->size);
    // Growing a in place now must not reach d.
    EXPECT_FALSE(ref.expand_in_place(a->ptr, a->size, a->size + 64).has_value());
    heap.free(a->ptr);
    EXPECT_EQ(static_cast<unsigned char *>(d->ptr)[0], 0x5A);
    heap.free(d->ptr);
  }
}

TEST_F(MallocAllocatorTest, ReallocShrinks) {
  RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                "block only within its size while it is live") {
    auto a = heap.malloc(128);
    ASSERT_TRUE(a.has_value());
    std::memset(a->ptr, 0x77, 128);

    auto shrunk = heap.realloc(a->ptr, 16);
    ASSERT_TRUE(shrunk.has_value());
    EXPECT_GE(shrunk->size, 16U);
    EXPECT_EQ(static_cast<unsigned char *>(shrunk->ptr)[0], 0x77);
    heap.free(shrunk->ptr);
  }
}

TEST_F(MallocAllocatorTest, ReallocNullPointerActsLikeMalloc) {
  RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                "block only within its size while it is live") {
    auto res = heap.realloc(nullptr, 24);
    ASSERT_TRUE(res.has_value());
    EXPECT_NE(res->ptr, nullptr);
    heap.free(res->ptr);
  }
}

TEST_F(MallocAllocatorTest, FreeOfNullPointerIsNoOp) {
  RELOCO_UNSAFE("freeing null is the documented no-op") { heap.free(nullptr); }
}

TEST_F(MallocAllocatorTest, CoalescingAllowsReuseOfCombinedFreedSpace) {
  RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                "block only within its size while it is live") {
    auto a = heap.malloc(64);
    auto b = heap.malloc(64);
    ASSERT_TRUE(a.has_value());
    ASSERT_TRUE(b.has_value());
    heap.free(a->ptr);
    heap.free(b->ptr); // adjacent free blocks must merge back together

    // A request needing roughly the combined size of both prior blocks
    // should succeed purely from the coalesced free space, without
    // triggering a new arena (verified indirectly via the tracking test
    // below; here we just confirm it doesn't fail/crash).
    auto c = heap.malloc(100);
    ASSERT_TRUE(c.has_value());
    heap.free(c->ptr);
  }
}

TEST(MallocAllocatorArenaTest, FullyFreedArenaIsReturnedToUpstream) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    TrackingUpstream::live_allocations = 0;
    {
      malloc_allocator<> heap(tracking_ref(), 4096);
      RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                    "block only within its size while it is live") {
        auto a = heap.malloc(64);
        auto b = heap.malloc(64);
        ASSERT_TRUE(a.has_value());
        ASSERT_TRUE(b.has_value());
        EXPECT_EQ(TrackingUpstream::live_allocations, 1); // one arena so far

        heap.free(a->ptr);
        EXPECT_EQ(TrackingUpstream::live_allocations, 1); // arena still partly in use

        heap.free(b->ptr);
        EXPECT_EQ(TrackingUpstream::live_allocations, 0);
      } // arena fully idle: returned
    }
    EXPECT_EQ(TrackingUpstream::live_allocations, 0);
  }
}

TEST(MallocAllocatorArenaTest, DestructorReleasesAllRemainingArenas) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    TrackingUpstream::live_allocations = 0;
    {
      malloc_allocator<> heap(tracking_ref(), 4096);
      RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                    "block only within its size while it is live") {
        auto a = heap.malloc(64);
        ASSERT_TRUE(a.has_value());
        EXPECT_EQ(TrackingUpstream::live_allocations, 1);
      }
      // Intentionally leak `a` within this scope; the destructor must still
      // return the whole arena to upstream.
    }
    EXPECT_EQ(TrackingUpstream::live_allocations, 0);
  }
}

TEST(MallocAllocatorArenaTest, RefillsWithAdditionalArenaWhenExhausted) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds; the test runs on one thread, and its "
                "file-level state is touched only by it") {
    TrackingUpstream::live_allocations = 0;
    malloc_allocator<> heap(tracking_ref(), 256);

    constexpr int count = 64;
    void *ptrs[count];
    for (int i = 0; i < count; ++i) {
      RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                    "block only within its size while it is live") {
        auto res = heap.malloc(16);
        ASSERT_TRUE(res.has_value()) << "allocation " << i << " failed";
        ptrs[i] = res->ptr;
      }
    }
    EXPECT_GT(TrackingUpstream::live_allocations, 1); // must have refilled at least once

    for (int i = 0; i < count; ++i) {
      for (int j = i + 1; j < count; ++j) {
        RELOCO_UNSAFE("i and j are below count, the number of filled entries of ptrs") { EXPECT_NE(ptrs[i], ptrs[j]); }
      }
    }
    for (void *p : ptrs) {
      RELOCO_UNSAFE("each pointer came from this heap's malloc and is freed once") { heap.free(p); }
    }
    EXPECT_EQ(TrackingUpstream::live_allocations, 0);
  }
}

TEST_F(MallocAllocatorTest, WorksWithMutexLock) {
  malloc_allocator<mutex> mtx_heap(heap_ref(), default_arena_bytes);
  RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                "block only within its size while it is live") {
    auto res = mtx_heap.malloc(32);
    ASSERT_TRUE(res.has_value());
    mtx_heap.free(res->ptr);
  }
}

TEST_F(MallocAllocatorTest, WorksWithSpinLock) {
  malloc_allocator<spin_lock> spin_heap(heap_ref(), default_arena_bytes);
  RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                "block only within its size while it is live") {
    auto res = spin_heap.malloc(32);
    ASSERT_TRUE(res.has_value());
    spin_heap.free(res->ptr);
  }
}

TEST_F(MallocAllocatorTest, WorksThroughTypeErasedAllocatorRef) {
  RELOCO_UNSAFE("the test frees only blocks this allocator returned, with their size, once each, and touches each "
                "block only within its size while it is live") {
    auto res = ref.allocate(40, 8);
    ASSERT_TRUE(res.has_value());
    ref.deallocate(res->ptr, res->size);
  }
}

// The header, the padding and the footer are added to what is asked for: once that wrapped, a block of a few bytes was
// handed out for a request of nearly everything.
TEST_F(MallocAllocatorTest, RefusesSizesThatDoNotFitWithTheHeader) {
  RELOCO_UNSAFE("nothing is allocated") {
    for (const std::size_t bytes : {SIZE_MAX, SIZE_MAX - 8, SIZE_MAX - 40, SIZE_MAX - 64, SIZE_MAX - 128}) {
      for (const std::size_t alignment : {std::size_t{8}, std::size_t{16}, std::size_t{256}}) {
        EXPECT_FALSE(ref.allocate(bytes, alignment).has_value()) << SIZE_MAX - bytes << ' ' << alignment;
      }
    }
  }
}

} // namespace
} // namespace reloco
