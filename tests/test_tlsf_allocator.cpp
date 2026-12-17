// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/random.hpp>
#include <reloco/tlsf_allocator.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

struct pool_memory {
  alignas(std::max_align_t) std::byte bytes[64 * 1024];
  reloco::span<std::byte> span() { return reloco::span<std::byte>(bytes, sizeof(bytes)); }
};

bool aligned_to(const void *p, std::size_t a) { return reinterpret_cast<std::uintptr_t>(p) % a == 0; }

struct live_block {
  void *ptr;
  std::size_t size;
  unsigned char fill;
};

} // namespace

TEST(TlsfAllocatorTest, FixedPoolAllocateFreeAndCoalesce) {
  static pool_memory memory;
  reloco::tlsf_allocator_context ctx;
  EXPECT_FALSE(ctx.allocate(16, 8).has_value()); // no pool yet, no upstream
  ASSERT_TRUE(ctx.add_pool(memory.span()).has_value());
  EXPECT_EQ(1u, ctx.pool_count());
  const std::size_t all_free = ctx.free_bytes();
  EXPECT_GT(all_free, 60u * 1024);

  auto a = ctx.allocate(100, 8);
  auto b = ctx.allocate(1000, 8);
  auto c = ctx.allocate(1, 1);
  ASSERT_TRUE(a.has_value() && b.has_value() && c.has_value());
  EXPECT_GE(a->size, 100u);
  EXPECT_TRUE(aligned_to(a->ptr, alignof(std::max_align_t)));
  EXPECT_LT(ctx.free_bytes(), all_free);
  RELOCO_UNSAFE("@@REASON@@") {
    std::memset(a->ptr, 0x11, a->size);
    std::memset(b->ptr, 0x22, b->size);
  }

  // Free in an order that needs both-side merging; everything must coalesce back into one block.
  ctx.deallocate(a->ptr, a->size);
  ctx.deallocate(c->ptr, c->size);
  ctx.deallocate(b->ptr, b->size);
  EXPECT_EQ(all_free, ctx.free_bytes()); // every split costs a header, so equality means fully merged
  // Only a merged pool holds 90% of it in one block. (Exactly all_free may not fit: TLSF searches the size class
  // above the request, trading a little memory for constant time.)
  auto whole = ctx.allocate(all_free / 10 * 9, 8);
  ASSERT_TRUE(whole.has_value());
  ctx.deallocate(whole->ptr, whole->size);
}

TEST(TlsfAllocatorTest, OverAlignedRequests) {
  static pool_memory memory;
  reloco::tlsf_allocator_context ctx;
  ASSERT_TRUE(ctx.add_pool(memory.span()).has_value());
  const std::size_t all_free = ctx.free_bytes();
  std::vector<reloco::mem_block> blocks;
  for (std::size_t align : {64U, 256U, 4096U, 32U}) {
    auto m = ctx.allocate(48, align);
    ASSERT_TRUE(m.has_value()) << align;
    EXPECT_TRUE(aligned_to(m->ptr, align)) << align;
    RELOCO_UNSAFE("@@REASON@@") { std::memset(m->ptr, 0x5A, 48); }
    blocks.push_back(*m);
  }
  for (const auto &m : blocks)
    ctx.deallocate(m.ptr, m.size);
  EXPECT_EQ(all_free, ctx.free_bytes());
  EXPECT_EQ(reloco::error::invalid_argument, ctx.allocate(8, 3).error());
}

TEST(TlsfAllocatorTest, ExpandInPlaceAndReallocateKeepContents) {
  static pool_memory memory;
  reloco::tlsf_allocator_context ctx;
  ASSERT_TRUE(ctx.add_pool(memory.span()).has_value());
  auto a = ctx.allocate(64, 8);
  ASSERT_TRUE(a.has_value());
  RELOCO_UNSAFE("@@REASON@@") { std::memset(a->ptr, 0x33, 64); }
  // Nothing follows a: it can grow in place.
  auto grown = ctx.expand_in_place(a->ptr, 64, 512);
  ASSERT_TRUE(grown.has_value());
  EXPECT_GE(*grown, 512u);
  EXPECT_EQ(ctx.usable_size(a->ptr), *grown);

  auto blocker = ctx.allocate(32, 8); // sits right after a
  ASSERT_TRUE(blocker.has_value());
  EXPECT_FALSE(ctx.expand_in_place(a->ptr, *grown, *grown + 1024).has_value());
  auto moved = ctx.reallocate(a->ptr, *grown, 4096, 8);
  ASSERT_TRUE(moved.has_value());
  EXPECT_NE(a->ptr, moved->ptr);
  const auto *bytes = static_cast<const unsigned char *>(moved->ptr);
  RELOCO_UNSAFE("@@REASON@@") {
    for (std::size_t i = 0; i < 64; ++i)
      ASSERT_EQ(0x33, bytes[i]);
  }
  auto shrunk = ctx.reallocate(moved->ptr, moved->size, 100, 8);
  ASSERT_TRUE(shrunk.has_value());
  EXPECT_EQ(moved->ptr, shrunk->ptr);
  EXPECT_LT(shrunk->size, 4096u);
  ctx.deallocate(shrunk->ptr, shrunk->size);
  ctx.deallocate(blocker->ptr, blocker->size);
}

TEST(TlsfAllocatorTest, GrowsFromUpstreamAndReleasesPools) {
  reloco::tlsf_allocator_context ctx(reloco::default_allocator(), 4096);
  EXPECT_EQ(0u, ctx.pool_count());
  auto small = ctx.allocate(100, 8);
  ASSERT_TRUE(small.has_value());
  EXPECT_EQ(1u, ctx.pool_count());
  auto big = ctx.allocate(100000, 8); // larger than grow_size: gets a pool sized for it
  ASSERT_TRUE(big.has_value());
  EXPECT_EQ(2u, ctx.pool_count());
  RELOCO_UNSAFE("@@REASON@@") { std::memset(big->ptr, 0x44, 100000); }
  ctx.deallocate(big->ptr, big->size);
  ctx.deallocate(small->ptr, small->size);
  ctx.release();
  EXPECT_EQ(0u, ctx.pool_count());
  EXPECT_EQ(0u, ctx.free_bytes());
}

TEST(TlsfAllocatorTest, BacksAVectorThroughAllocatorRef) {
  reloco::tlsf_allocator heap{reloco::tlsf_allocator_context(reloco::default_allocator(), 8192)};
  reloco::vector<std::uint64_t> v(heap.ref());
  for (std::uint64_t i = 0; i < 5000; ++i)
    ASSERT_TRUE(v.try_push_back(i * i).has_value());
  for (std::uint64_t i = 0; i < 5000; ++i)
    ASSERT_EQ(i * i, v[i]);
}

TEST(TlsfAllocatorTest, RandomWorkloadKeepsBlocksIntactAndCoalescesFully) {
  static pool_memory memory;
  reloco::tlsf_allocator_context ctx;
  ASSERT_TRUE(ctx.add_pool(memory.span()).has_value());
  const std::size_t all_free = ctx.free_bytes();
  reloco::xoshiro256ss rng(99);
  std::vector<live_block> live;
  unsigned char next_fill = 1;
  for (int step = 0; step < 20000; ++step) {
    const bool do_alloc = live.empty() || reloco::uniform_below(rng, 100) < 55;
    if (do_alloc) {
      const std::size_t size = 1 + reloco::uniform_below(rng, 700);
      const std::size_t align = std::size_t{1} << reloco::uniform_below(rng, 8);
      auto m = ctx.allocate(size, align);
      if (!m)
        continue; // pool full: fine, frees will follow
      ASSERT_TRUE(aligned_to(m->ptr, align));
      RELOCO_UNSAFE("@@REASON@@") { std::memset(m->ptr, next_fill, size); }
      live.push_back({m->ptr, size, next_fill});
      next_fill = static_cast<unsigned char>(next_fill % 250 + 1);
    } else {
      const std::size_t victim = reloco::uniform_below(rng, live.size());
      const live_block b = live[victim];
      const auto *bytes = static_cast<const unsigned char *>(b.ptr);
      RELOCO_UNSAFE("@@REASON@@") {
        for (std::size_t i = 0; i < b.size; ++i)
          ASSERT_EQ(b.fill, bytes[i]) << "corrupted block at step " << step;
      }
      ctx.deallocate(b.ptr, b.size);
      live[victim] = live.back();
      live.pop_back();
    }
  }
  for (const auto &b : live)
    ctx.deallocate(b.ptr, b.size);
  EXPECT_EQ(all_free, ctx.free_bytes());
}
