// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/allocator.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/fallible_singleton.hpp>
#include <reloco/heap_allocator.hpp>
#include <reloco/scope.hpp>

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace {

struct plain_widget {
  int value = 42;
  static inline int construct_count = 0;
  plain_widget() noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      ++construct_count;
    }
  }
};

struct creatable_widget {
  int value;
  static inline bool should_fail = false;
  static reloco::result<creatable_widget> try_create() noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      if (should_fail)
        return reloco::unexpected(reloco::error::invalid_argument);
      return creatable_widget{7};
    }
  }
};

struct allocating_widget {
  int value;
  static reloco::result<allocating_widget> try_allocate(reloco::allocator_ref) noexcept { return allocating_widget{9}; }
};

struct constructing_widget {
  int value = 0;
  static inline int construct_calls = 0;
  reloco::result<void> try_construct() noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      ++construct_calls;
      value = 11;
      return {};
    }
  }
};

struct alignas(64) wide_widget {
  int value = 5;
};

} // namespace

TEST(FallibleSingletonTest, ConstructsOnceOnFirstCall) {
  RELOCO_UNSAFE(
      "the test holds the instance only through these pointers, on one thread, and writes through none of them") {
    plain_widget::construct_count = 0;
    auto res1 = reloco::fallible_singleton<plain_widget>::instance();
    ASSERT_TRUE(res1);
    auto res2 = reloco::fallible_singleton<plain_widget>::instance();
    ASSERT_TRUE(res2);
    EXPECT_EQ(*res1, *res2);
    EXPECT_EQ(plain_widget::construct_count, 1);
  }
}

TEST(FallibleSingletonTest, TryCreateTierIsUsed) {
  RELOCO_UNSAFE(
      "the test holds the instance only through these pointers, on one thread, and writes through none of them") {
    creatable_widget::should_fail = false;
    auto res = reloco::fallible_singleton<creatable_widget>::instance();
    ASSERT_TRUE(res);
    EXPECT_EQ((*res)->value, 7);
  }
}

TEST(FallibleSingletonTest, TryAllocateTierReceivesGivenAllocator) {
  RELOCO_UNSAFE(
      "the test holds the instance only through these pointers, on one thread, and writes through none of them") {
    auto res = reloco::fallible_singleton<allocating_widget>::instance(reloco::default_allocator());
    ASSERT_TRUE(res);
    EXPECT_EQ((*res)->value, 9);
  }
}

TEST(FallibleSingletonTest, TryConstructTierIsUsedExactlyOnce) {
  RELOCO_UNSAFE(
      "the test holds the instance only through these pointers, on one thread, and writes through none of them") {
    constructing_widget::construct_calls = 0;
    auto res1 = reloco::fallible_singleton<constructing_widget>::instance();
    ASSERT_TRUE(res1);
    auto res2 = reloco::fallible_singleton<constructing_widget>::instance();
    ASSERT_TRUE(res2);
    EXPECT_EQ((*res1)->value, 11);
    EXPECT_EQ(constructing_widget::construct_calls, 1);
  }
}

TEST(FallibleSingletonTest, HonorsOverAlignedType) {
  RELOCO_UNSAFE(
      "the test holds the instance only through these pointers, on one thread, and writes through none of them") {
    auto res = reloco::fallible_singleton<wide_widget>::instance();
    ASSERT_TRUE(res);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(*res) % alignof(wide_widget), 0u);
  }
}

TEST(AtomicFallibleSingletonTest, ConstructsOnce) {
  RELOCO_UNSAFE(
      "the test holds the instance only through these pointers, on one thread, and writes through none of them") {
    auto res1 = reloco::atomic_fallible_singleton<plain_widget>::instance();
    ASSERT_TRUE(res1);
    auto res2 = reloco::atomic_fallible_singleton<plain_widget>::instance();
    ASSERT_TRUE(res2);
    EXPECT_EQ(*res1, *res2);
  }
}

TEST(AtomicFallibleSingletonTest, RetriesAfterConstructionFailure) {
  RELOCO_UNSAFE(
      "the test holds the instance only through these pointers, on one thread, and writes through none of them") {
    creatable_widget::should_fail = true;
    auto res1 = reloco::atomic_fallible_singleton<creatable_widget>::instance();
    EXPECT_FALSE(res1);

    creatable_widget::should_fail = false;
    auto res2 = reloco::atomic_fallible_singleton<creatable_widget>::instance();
    ASSERT_TRUE(res2);
    EXPECT_EQ((*res2)->value, 7);
  }
}

TEST(AtomicFallibleSingletonTest, ConcurrentFirstCallsConstructExactlyOnce) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    using singleton = reloco::atomic_fallible_singleton<constructing_widget>;
    constructing_widget::construct_calls = 0;

    std::atomic<constructing_widget *> seen{nullptr};
    std::atomic<bool> mismatch{false};
    auto threads_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
      std::vector<reloco::scoped_join_handle<void>> threads; // a dropped handle joins: keep them to run together

      for (int i = 0; i < 16; ++i) {
        {
          auto h = s.spawn([&]() noexcept {
            RELOCO_UNSAFE("only the address is compared; nothing writes through it") {
              auto res = singleton::instance();
              if (!res)
                return;
              auto *expected = seen.exchange(*res);
              if (expected != nullptr && expected != *res)
                mismatch.store(true);
            }
          });
          ASSERT_TRUE(h.has_value());
          threads.push_back(std::move(*h));
        }
      }
    });
    ASSERT_TRUE(threads_scope.has_value());

    EXPECT_FALSE(mismatch.load());
    EXPECT_EQ(constructing_widget::construct_calls, 1);
  }
}
