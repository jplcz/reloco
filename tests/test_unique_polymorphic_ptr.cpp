// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>
#include <reloco/allocator.hpp>
#include <reloco/heap_allocator.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/unique_polymorphic_ptr.hpp>

#include <cstddef>
#include <new>
#include <utility>

namespace {

struct padded_tag {};
std::size_t g_freed_bytes = 0;
int g_destroyed = 0;

// Deliberately no virtual destructor.
struct plain_base {
  int base_value = 1;
};

struct plain_derived : plain_base {
  explicit plain_derived(int v) noexcept { extra[0] = v; }
  ~plain_derived() {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      ++g_destroyed;
    }
  }
  RELOCO_UNSAFE("padding that makes the derived object larger; never indexed") int extra[64] {};
};

struct virtual_root {
  int root = 5;
};
struct left : virtual virtual_root {
  int l = 0;
};
struct right : virtual virtual_root {
  int r = 0;
};
struct diamond : left, right {
  ~diamond() {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      ++g_destroyed;
    }
  }
};

} // namespace

template <> struct reloco::allocator_traits<padded_tag> {
  using context_type = void;
  static result<mem_block> allocate(std::size_t bytes, std::size_t alignment) noexcept {
    RELOCO_UNSAFE("test code: pointer fields are set to live objects the test made") {
      auto blk = allocator_traits<heap_allocator_tag>::allocate(reloco::checked_add<std::size_t>(bytes, 16).value(),
                                                                alignment);
      if (!blk)
        return blk;
      return mem_block{blk->ptr, blk->size};
    }
  }
  static void deallocate(void *ptr, std::size_t bytes) noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      g_freed_bytes = bytes;
      RELOCO_UNSAFE(
          "a forwarding test allocator: the block came from the matching allocate, which took it from the heap") {
        allocator_traits<heap_allocator_tag>::deallocate(ptr, bytes);
      }
    }
  }
};

TEST(UniquePolymorphicPtrTest, NonVirtualBaseDestroysDerivedAndFreesAllocatedSize) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    g_destroyed = 0;
    g_freed_bytes = 0;
    reloco::allocator_ref alloc = reloco::allocator<padded_tag>::ref();
    {
      auto p = reloco::unique_polymorphic_ptr<plain_base>::try_allocate<plain_derived>(alloc, 7);
      ASSERT_TRUE(p);
      EXPECT_EQ((*p)->base_value, 1);
    }
    EXPECT_EQ(g_destroyed, 1);
    EXPECT_GE(g_freed_bytes, sizeof(plain_derived) + 16);
  }
}

TEST(UniquePolymorphicPtrTest, VirtualInheritanceUpcastWorks) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    g_destroyed = 0;
    reloco::allocator_ref alloc = reloco::allocator<reloco::heap_allocator_tag>::ref();
    {
      auto p = reloco::unique_polymorphic_ptr<virtual_root>::try_allocate<diamond>(alloc);
      ASSERT_TRUE(p);
      EXPECT_EQ((*p)->root, 5);
    }
    EXPECT_EQ(g_destroyed, 1);
  }
}

TEST(UniquePolymorphicPtrTest, ConvertsFromUniquePtr) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    g_destroyed = 0;
    reloco::allocator_ref alloc = reloco::allocator<reloco::heap_allocator_tag>::ref();
    auto exact = reloco::unique_ptr<plain_derived>::try_allocate(alloc, 3);
    ASSERT_TRUE(exact);
    reloco::unique_polymorphic_ptr<plain_base> base = test_moved(exact);
    EXPECT_FALSE(*exact);
    ASSERT_TRUE(base);
    base.reset();
    EXPECT_FALSE(base);
    EXPECT_EQ(g_destroyed, 1);
  }
}

TEST(UniquePolymorphicPtrTest, AdoptTakesExistingBlock) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    g_destroyed = 0;
    g_freed_bytes = 0;
    reloco::allocator_ref alloc = reloco::allocator<padded_tag>::ref();
    RELOCO_UNSAFE("the block is sized and aligned for plain_derived; the object is built in it and handed to the "
                  "pointer, whose deleter frees it once") {
      auto block = alloc.allocate(sizeof(plain_derived), alignof(plain_derived));
      ASSERT_TRUE(block);
      auto *obj = ::new (block->ptr) plain_derived(2);
      {

        auto owned = reloco::unique_polymorphic_ptr<plain_base>::adopt(alloc, obj, block->size);
        EXPECT_TRUE(owned);
      }
      EXPECT_EQ(g_destroyed, 1);
      EXPECT_EQ(g_freed_bytes, block->size);
    }
  }
}

TEST(UniquePolymorphicPtrTest, DefaultsToExactBaseAndMoves) {
  auto a = reloco::unique_polymorphic_ptr<plain_base>::try_create();
  ASSERT_TRUE(a);
  reloco::unique_polymorphic_ptr<plain_base> b = test_moved(a);
  EXPECT_FALSE(*a);
  EXPECT_TRUE(b);
}
