// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/allocator.hpp>
#include <reloco/construction_helpers.hpp>
#include <reloco/heap_allocator.hpp>

#include <new>

namespace {

using reloco::construction_helpers;

reloco::allocator_ref heap() { return reloco::allocator<reloco::heap_allocator_tag>::ref(); }

// Tier 1: has_try_construct_v.
struct constructible_widget {
  int value = 0;
  reloco::result<void> try_construct(int v) noexcept {
    if (v < 0)
      return reloco::unexpected(reloco::error::invalid_argument);
    value = v;
    return {};
  }
};

// Tier 2: has_try_allocate_v.
struct allocating_widget {
  int value;
  static reloco::result<allocating_widget> try_allocate(reloco::allocator_ref, int v) noexcept {
    if (v < 0)
      return reloco::unexpected(reloco::error::invalid_argument);
    return allocating_widget{v};
  }
};

// Tier 3: has_try_create_v.
struct creatable_widget {
  int value;
  static reloco::result<creatable_widget> try_create(int v) noexcept {
    if (v < 0)
      return reloco::unexpected(reloco::error::invalid_argument);
    return creatable_widget{v};
  }
};

// Tier 4: plain nothrow constructible, no fallible protocol.
struct plain_widget {
  int value;
  explicit plain_widget(int v) noexcept : value(v) {}
};

// try_clone tier 1: allocator-aware.
struct allocator_aware_clonable_widget {
  int value;
  reloco::result<allocator_aware_clonable_widget> try_clone(reloco::allocator_ref) const noexcept {
    return allocator_aware_clonable_widget{value};
  }
};

// try_clone tier 2: self-contained.
struct self_contained_clonable_widget {
  int value;
  reloco::result<self_contained_clonable_widget> try_clone() const noexcept {
    return self_contained_clonable_widget{value};
  }
};

// try_clone_at tier 1: direct in-place clone.
struct clonable_at_widget {
  int value;
  static reloco::result<void> try_clone_at(reloco::allocator_ref, clonable_at_widget *storage,
                                           const clonable_at_widget &source) noexcept {
    RELOCO_UNSAFE(
        "storage is the uninitialized, suitably aligned slot the clone_at contract hands over, sized for the type") {
      new (storage) clonable_at_widget{source.value};
    }
    return {};
  }
};

// try_clone_at tier 2 (fallback): plain, nothrow copy constructible, no
// try_clone/try_clone_at of its own.
struct plain_clonable_widget {
  int value;
};

} // namespace

TEST(ConstructionHelpersTest, TryConstructUsesInPlaceFallibleTier) {
  RELOCO_UNSAFE(
      "test code: casts recover the type the test stored; fixed test buffers are indexed within their bounds") {
    alignas(constructible_widget) unsigned char storage[sizeof(constructible_widget)];
    auto *ptr = reinterpret_cast<constructible_widget *>(storage);

    RELOCO_UNSAFE("ptr points at local storage aligned and sized for the type, holding no object yet") {
      auto ok = construction_helpers::try_construct(heap(), ptr, 5);
      ASSERT_TRUE(ok);
      EXPECT_EQ(ptr->value, 5);

      auto failed = construction_helpers::try_construct(heap(), ptr, -1);

      ASSERT_FALSE(failed);
      EXPECT_EQ(failed.error(), reloco::error::invalid_argument);
    }
  }
}

TEST(ConstructionHelpersTest, TryConstructUsesAllocateTier) {
  RELOCO_UNSAFE(
      "test code: casts recover the type the test stored; fixed test buffers are indexed within their bounds") {
    alignas(allocating_widget) unsigned char storage[sizeof(allocating_widget)];
    auto *ptr = reinterpret_cast<allocating_widget *>(storage);

    RELOCO_UNSAFE("ptr points at local storage aligned and sized for the type, holding no object yet") {
      auto ok = construction_helpers::try_construct(heap(), ptr, 6);
      ASSERT_TRUE(ok);
      EXPECT_EQ(ptr->value, 6);

      auto failed = construction_helpers::try_construct(heap(), ptr, -1);

      ASSERT_FALSE(failed);
      EXPECT_EQ(failed.error(), reloco::error::invalid_argument);
    }
  }
}

TEST(ConstructionHelpersTest, TryConstructUsesCreateTier) {
  RELOCO_UNSAFE(
      "test code: casts recover the type the test stored; fixed test buffers are indexed within their bounds") {
    alignas(creatable_widget) unsigned char storage[sizeof(creatable_widget)];
    auto *ptr = reinterpret_cast<creatable_widget *>(storage);

    RELOCO_UNSAFE("ptr points at local storage aligned and sized for the type, holding no object yet") {
      auto ok = construction_helpers::try_construct(heap(), ptr, 7);
      ASSERT_TRUE(ok);
      EXPECT_EQ(ptr->value, 7);

      auto failed = construction_helpers::try_construct(heap(), ptr, -1);

      ASSERT_FALSE(failed);
      EXPECT_EQ(failed.error(), reloco::error::invalid_argument);
    }
  }
}

TEST(ConstructionHelpersTest, TryConstructUsesNothrowFallbackTier) {
  RELOCO_UNSAFE(
      "test code: casts recover the type the test stored; fixed test buffers are indexed within their bounds") {
    alignas(plain_widget) unsigned char storage[sizeof(plain_widget)];
    auto *ptr = reinterpret_cast<plain_widget *>(storage);

    RELOCO_UNSAFE("ptr points at local storage aligned and sized for the type, holding no object yet") {
      auto ok = construction_helpers::try_construct(heap(), ptr, 8);

      ASSERT_TRUE(ok);
      EXPECT_EQ(ptr->value, 8);
    }
  }
}

TEST(ConstructionHelpersTest, TryAllocateUsesAllocateTier) {
  auto ok = construction_helpers::try_allocate<allocating_widget>(heap(), 9);
  ASSERT_TRUE(ok);
  EXPECT_EQ(ok->value, 9);

  auto failed = construction_helpers::try_allocate<allocating_widget>(heap(), -1);
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error(), reloco::error::invalid_argument);
}

TEST(ConstructionHelpersTest, TryAllocateUsesCreateTier) {
  auto ok = construction_helpers::try_allocate<creatable_widget>(heap(), 10);
  ASSERT_TRUE(ok);
  EXPECT_EQ(ok->value, 10);
}

TEST(ConstructionHelpersTest, TryAllocateUsesConstructTier) {
  auto ok = construction_helpers::try_allocate<constructible_widget>(heap(), 11);
  ASSERT_TRUE(ok);
  EXPECT_EQ(ok->value, 11);

  auto failed = construction_helpers::try_allocate<constructible_widget>(heap(), -1);
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error(), reloco::error::invalid_argument);
}

TEST(ConstructionHelpersTest, TryAllocateUsesNothrowFallbackTier) {
  auto ok = construction_helpers::try_allocate<plain_widget>(heap(), 12);
  ASSERT_TRUE(ok);
  EXPECT_EQ(ok->value, 12);
}

TEST(ConstructionHelpersTest, TryCloneUsesAllocatorAwareTier) {
  allocator_aware_clonable_widget source{13};
  auto ok = construction_helpers::try_clone(heap(), source);
  ASSERT_TRUE(ok);
  EXPECT_EQ(ok->value, 13);
}

TEST(ConstructionHelpersTest, TryCloneUsesSelfContainedTier) {
  self_contained_clonable_widget source{14};
  auto ok = construction_helpers::try_clone(heap(), source);
  ASSERT_TRUE(ok);
  EXPECT_EQ(ok->value, 14);
}

TEST(ConstructionHelpersTest, TryCloneUsesAllocateTier) {
  allocating_widget source{15};
  auto ok = construction_helpers::try_clone(heap(), source);
  ASSERT_TRUE(ok);
  EXPECT_EQ(ok->value, 15);
}

TEST(ConstructionHelpersTest, TryCloneUsesCreateTier) {
  creatable_widget source{16};
  auto ok = construction_helpers::try_clone(heap(), source);
  ASSERT_TRUE(ok);
  EXPECT_EQ(ok->value, 16);
}

TEST(ConstructionHelpersTest, TryCloneUsesNothrowFallbackTier) {
  plain_clonable_widget source{17};
  auto ok = construction_helpers::try_clone(heap(), source);
  ASSERT_TRUE(ok);
  EXPECT_EQ(ok->value, 17);
}

TEST(ConstructionHelpersTest, TryCloneAtUsesDirectTier) {
  RELOCO_UNSAFE(
      "test code: casts recover the type the test stored; fixed test buffers are indexed within their bounds") {
    alignas(clonable_at_widget) unsigned char storage[sizeof(clonable_at_widget)];
    auto *ptr = reinterpret_cast<clonable_at_widget *>(storage);
    clonable_at_widget source{18};

    RELOCO_UNSAFE("ptr points at local storage aligned and sized for the type, holding no object yet") {
      auto ok = construction_helpers::try_clone_at(heap(), ptr, source);

      ASSERT_TRUE(ok);
      EXPECT_EQ(ptr->value, 18);
    }
  }
}

TEST(ConstructionHelpersTest, TryCloneAtUsesFallbackTier) {
  RELOCO_UNSAFE(
      "test code: casts recover the type the test stored; fixed test buffers are indexed within their bounds") {
    alignas(plain_clonable_widget) unsigned char storage[sizeof(plain_clonable_widget)];
    auto *ptr = reinterpret_cast<plain_clonable_widget *>(storage);
    plain_clonable_widget source{19};

    RELOCO_UNSAFE("ptr points at local storage aligned and sized for the type, holding no object yet") {
      auto ok = construction_helpers::try_clone_at(heap(), ptr, source);

      ASSERT_TRUE(ok);
      EXPECT_EQ(ptr->value, 19);
    }
  }
}
