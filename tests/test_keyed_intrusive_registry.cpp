// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/default_allocator.hpp>
#include <reloco/keyed_intrusive_registry.hpp>
#include <reloco/send_sync.hpp>
#include <reloco/spin_lock.hpp>

#include "scoped_threads.hpp"

#include <array>
#include <atomic>
#include <string>

namespace {
struct int_tag {};
struct string_tag {};
} // namespace

TEST(KeyedIntrusiveRegistryTest, GetOrCreateThenFind) {
  using registry_type = reloco::keyed_intrusive_registry<int, int, int_tag>;
  std::array<registry_type::node *, 8> buckets{};
  registry_type registry(reloco::span<registry_type::node *>(buckets.data(), buckets.size()));

  auto created = registry.get_or_create(1, reloco::default_allocator(), 42);
  ASSERT_TRUE(created.has_value());
  EXPECT_EQ(created.value(), 42);
  EXPECT_EQ(registry.size(), 1u);

  auto found = registry.try_find(1);
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found.value(), 42);

  // Second get_or_create for the same key returns the existing value, not a fresh default.
  auto again = registry.get_or_create(1, reloco::default_allocator(), 999);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(again.value(), 42);
  EXPECT_EQ(registry.size(), 1u);
}

TEST(KeyedIntrusiveRegistryTest, TryFindMissingFails) {
  using registry_type = reloco::keyed_intrusive_registry<int, int, int_tag>;
  std::array<registry_type::node *, 8> buckets{};
  registry_type registry(reloco::span<registry_type::node *>(buckets.data(), buckets.size()));

  auto found = registry.try_find(1);
  ASSERT_FALSE(found.has_value());
  EXPECT_EQ(found.error(), reloco::error::not_found);
}

TEST(KeyedIntrusiveRegistryTest, SetCreatesThenOverwrites) {
  using registry_type = reloco::keyed_intrusive_registry<std::string, int, string_tag>;
  std::array<registry_type::node *, 8> buckets{};
  registry_type registry(reloco::span<registry_type::node *>(buckets.data(), buckets.size()));

  ASSERT_TRUE(registry.set(1, "one", reloco::default_allocator()).has_value());
  auto found = registry.try_find(1);
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found.value(), "one");

  ASSERT_TRUE(registry.set(1, "uno", reloco::default_allocator()).has_value());
  auto again = registry.try_find(1);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(again.value(), "uno");
  EXPECT_EQ(registry.size(), 1u);
}

TEST(KeyedIntrusiveRegistryTest, EraseRemovesAndDeallocates) {
  using registry_type = reloco::keyed_intrusive_registry<int, int, int_tag>;
  std::array<registry_type::node *, 8> buckets{};
  registry_type registry(reloco::span<registry_type::node *>(buckets.data(), buckets.size()));

  ASSERT_TRUE(registry.get_or_create(1, reloco::default_allocator(), 1).has_value());
  ASSERT_TRUE(registry.get_or_create(2, reloco::default_allocator(), 2).has_value());
  EXPECT_EQ(registry.size(), 2u);

  ASSERT_TRUE(registry.erase(1).has_value());
  EXPECT_EQ(registry.size(), 1u);
  EXPECT_FALSE(registry.try_find(1).has_value());
  EXPECT_TRUE(registry.try_find(2).has_value());

  // Erasing an already-absent key fails.
  auto second_erase = registry.erase(1);
  ASSERT_FALSE(second_erase.has_value());
  EXPECT_EQ(second_erase.error(), reloco::error::not_found);
}

TEST(KeyedIntrusiveRegistryTest, MultipleKeysCoexistAcrossBucketChains) {
  using registry_type = reloco::keyed_intrusive_registry<int, int, int_tag>;
  std::array<registry_type::node *, 4> buckets{};
  registry_type registry(reloco::span<registry_type::node *>(buckets.data(), buckets.size()));

  for (int i = 0; i < 20; ++i)
    ASSERT_TRUE(registry.get_or_create(i, reloco::default_allocator(), i * 10).has_value());
  EXPECT_EQ(registry.size(), 20u);

  for (int i = 0; i < 20; ++i) {
    auto found = registry.try_find(i);
    ASSERT_TRUE(found.has_value()) << "key=" << i;
    EXPECT_EQ(found.value(), i * 10);
  }

  for (int i = 0; i < 20; ++i)
    ASSERT_TRUE(registry.erase(i).has_value());
  EXPECT_EQ(registry.size(), 0u);
}

TEST(KeyedIntrusiveRegistryTest, RehashGrowsBucketArrayAndPreservesEntries) {
  using registry_type = reloco::keyed_intrusive_registry<int, int, int_tag>;
  std::array<registry_type::node *, 2> small_buckets{};
  std::array<registry_type::node *, 16> big_buckets{};
  registry_type registry(reloco::span<registry_type::node *>(small_buckets.data(), small_buckets.size()));

  for (int i = 0; i < 10; ++i)
    ASSERT_TRUE(registry.get_or_create(i, reloco::default_allocator(), i).has_value());

  std::size_t suggested = registry.suggest_bucket_count_for_insert(0, 1, 1000);
  EXPECT_GE(suggested, 10u);

  ASSERT_TRUE(registry.rehash(reloco::span<registry_type::node *>(big_buckets.data(), big_buckets.size())).has_value());
  EXPECT_EQ(registry.bucket_count(), 16u);
  EXPECT_EQ(registry.size(), 10u);

  for (int i = 0; i < 10; ++i) {
    auto found = registry.try_find(i);
    ASSERT_TRUE(found.has_value()) << "key=" << i;
    EXPECT_EQ(found.value(), i);
  }
}

TEST(KeyedIntrusiveRegistryTest, LoadFactorPermilleTracksSizeOverBuckets) {
  using registry_type = reloco::keyed_intrusive_registry<int, int, int_tag>;
  std::array<registry_type::node *, 4> buckets{};
  registry_type registry(reloco::span<registry_type::node *>(buckets.data(), buckets.size()));

  EXPECT_EQ(registry.load_factor_permille(), 0u);
  ASSERT_TRUE(registry.get_or_create(1, reloco::default_allocator(), 1).has_value());
  ASSERT_TRUE(registry.get_or_create(2, reloco::default_allocator(), 2).has_value());
  EXPECT_EQ(registry.load_factor_permille(), 500u); // 2 elements / 4 buckets == 500 permille.
}

TEST(KeyedIntrusiveRegistryTest, UsableWithASpinLock) {
  using registry_type = reloco::keyed_intrusive_registry<int, int, int_tag, reloco::spin_lock>;
  std::array<registry_type::node *, 8> buckets{};
  registry_type registry(reloco::span<registry_type::node *>(buckets.data(), buckets.size()));

  ASSERT_TRUE(registry.get_or_create(1, reloco::default_allocator(), 7).has_value());
  auto found = registry.try_find(1);
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found.value(), 7);
}

using shared_registry = reloco::keyed_intrusive_registry<int, int, int_tag, reloco::spin_lock>;
static_assert(reloco::is_sync_v<shared_registry>);
static_assert(!reloco::is_sync_v<reloco::keyed_intrusive_registry<int, int, int_tag>>); // null_mutex locks nothing

TEST(KeyedIntrusiveRegistryTest, WithRunsUnderTheLock) {
  std::array<shared_registry::node *, 8> buckets{};
  const shared_registry registry(reloco::span<shared_registry::node *>(buckets.data(), buckets.size()));

  auto missing = registry.with(1, [](int &) noexcept {});
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error(), reloco::error::not_found);

  ASSERT_TRUE(registry.with_or_create(1, reloco::default_allocator(), 5, [](int &v) noexcept { ++v; }).has_value());
  ASSERT_TRUE(registry.with_or_create(1, reloco::default_allocator(), 9, [](int &v) noexcept { ++v; }).has_value());
  EXPECT_EQ(registry.with(1, [](int &v) noexcept { return v; }).value(), 7);
  EXPECT_EQ(registry.size(), 1u);
}

TEST(KeyedIntrusiveRegistryTest, ThreadsShareIt) {
  static constexpr int rounds = 2000;
  std::array<shared_registry::node *, 4> buckets{};
  const shared_registry registry(reloco::span<shared_registry::node *>(buckets.data(), buckets.size()));
  std::atomic<int> failures{0};
  with_threads([&](scoped_threads &threads) {
    for (int t = 0; t < 4; ++t) {
      threads.spawn([&registry, &failures] {
        for (int i = 0; i < rounds; ++i) {
          // Key 0 only grows; key 1 is created and erased all the time, so creators race each other and erase.
          if (!registry.with_or_create(0, reloco::default_allocator(), 0, [](int &v) noexcept { ++v; }) ||
              !registry.with_or_create(1, reloco::default_allocator(), 0, [](int &v) noexcept { ++v; }))
            failures.fetch_add(1, std::memory_order_relaxed);
          auto erased = registry.erase(1);
          static_cast<void>(erased); // another thread may have been first
        }
      });
    }
  });
  EXPECT_EQ(failures.load(), 0);
  EXPECT_EQ(registry.with(0, [](int &v) noexcept { return v; }).value(), 4 * rounds);
}

TEST(KeyedIntrusiveRegistryDeathTest, UsingItInsideWithIsCaught) {
  using registry_type = reloco::keyed_intrusive_registry<int, int, int_tag>;
  std::array<registry_type::node *, 4> buckets{};
  const registry_type registry(reloco::span<registry_type::node *>(buckets.data(), buckets.size()));
  ASSERT_TRUE(registry.set(1, 1).has_value());
  EXPECT_DEATH(
      {
        auto r = registry.with(1, [&registry](int &) noexcept {
          auto erased = registry.erase(1);
          static_cast<void>(erased);
        });
        static_cast<void>(r);
      },
      "");
}
