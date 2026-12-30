// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// radix_map.hpp: a sparse map read without locks.

#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/radix_map.hpp>

#include <limits>
#include <map>
#include <random>
#include <vector>

namespace {

using reloco::error;

constexpr std::size_t largest = std::numeric_limits<std::size_t>::max();

struct counted {
  explicit counted(std::size_t v) noexcept : value(v) { ++alive; }
  counted(counted &&other) noexcept : value(other.value) { ++alive; }
  counted(const counted &) = delete;
  counted &operator=(const counted &) = delete;
  counted &operator=(counted &&) = delete;
  ~counted() { --alive; }
  std::size_t value;
  static inline std::atomic<int> alive{0};
};

// Succeeds `budget` times, then fails; `blocks` are not given back yet.
struct radix_budget_tag {
  static inline std::atomic<int> budget{0};
  static inline std::atomic<int> blocks{0};
};

} // namespace

template <> struct reloco::allocator_traits<radix_budget_tag> {
  using context_type = void;

  static reloco::result<reloco::mem_block> allocate(std::size_t bytes, std::size_t align) noexcept {
    if (radix_budget_tag::budget.fetch_sub(1) <= 0) {
      return reloco::unexpected(reloco::error::allocation_failed);
    }
    ++radix_budget_tag::blocks;
    RELOCO_UNSAFE("forwards to the default allocator; deallocate below gets only blocks this returned") {
      return reloco::default_allocator().allocate(bytes, align);
    }
  }
  static void deallocate(void *p, std::size_t bytes) noexcept {
    --radix_budget_tag::blocks;
    RELOCO_UNSAFE("p came from the matching allocate, with its size, and is freed once") {
      reloco::default_allocator().deallocate(p, bytes);
    }
  }
};

namespace {

TEST(RadixMapTest, LeavesNothingBehindWhenMemoryRunsOut) {
  {
    const reloco::epoch_collector collector{reloco::allocator_ref(radix_budget_tag{})};
    const reloco::radix_map<std::size_t> map(collector);
    radix_budget_tag::budget = 2;
    ASSERT_TRUE(map.try_insert(5, 5)); // the value and one node
    collector.collect();
    ASSERT_EQ(radix_budget_tag::blocks.load(), 2);
    for (const std::size_t key : {largest, std::size_t{1} << 20U, std::size_t{64}}) {
      int needed = 0;
      for (bool done = false; !done; ++needed) { // one allocation more each time
        radix_budget_tag::budget = needed;
        const auto r = map.try_insert(key, key);
        done = static_cast<bool>(r);
        if (!done) {
          EXPECT_EQ(r.error(), error::allocation_failed);
          collector.collect();
          ASSERT_EQ(radix_budget_tag::blocks.load(), 2) << key << ' ' << needed;
          EXPECT_EQ(map.size(), 1U);
        }
      }
      EXPECT_GT(needed, 3);
      EXPECT_TRUE(map.erase(key)); // back to a single node
      collector.collect();
      EXPECT_EQ(radix_budget_tag::blocks.load(), 2);
    }
    radix_budget_tag::budget = 1; // for the handle
    const auto handle = collector.try_register();
    ASSERT_TRUE(handle);
    const auto guard = handle->pin();
    const auto found = map.find(guard, 5);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(*found, 5U);
  }
  EXPECT_EQ(radix_budget_tag::blocks.load(), 0);
}

TEST(RadixMapTest, FindsWhatIsThere) {
  const reloco::epoch_collector collector;
  const auto handle = collector.try_register();
  ASSERT_TRUE(handle);
  {
    const reloco::radix_map<counted> map(collector);
    const std::vector<std::size_t> keys{0, 1, 63, 64, 65, 4095, 4096, 1U << 20U, largest - 1U, largest};
    {
      const auto guard = handle->pin();
      EXPECT_FALSE(map.find(guard, 0).has_value());
      EXPECT_FALSE(map.next(guard, 0).has_value());
    }
    for (const std::size_t k : keys) {
      ASSERT_TRUE(map.try_insert(k, counted(k)));
      EXPECT_EQ(map.try_insert(k, counted(1)).error(), error::already_exists);
    }
    EXPECT_EQ(map.size(), keys.size());
    {
      const auto guard = handle->pin();
      for (const std::size_t k : keys) {
        const auto found = map.find(guard, k);
        ASSERT_TRUE(found.has_value());
        EXPECT_EQ(found->value, k);
      }
      for (const std::size_t k : {std::size_t{2}, std::size_t{66}, std::size_t{4097}, largest / 2U, largest - 2U}) {
        EXPECT_FALSE(map.find(guard, k).has_value());
      }
      std::vector<std::size_t> seen;
      for (auto e = map.next(guard, 0); e.has_value(); e = map.next(guard, e->key + 1U)) {
        EXPECT_EQ(e->key, e->value->value);
        seen.push_back(e->key);
        if (e->key == largest) {
          break;
        }
      }
      EXPECT_EQ(seen, keys);
    }
    ASSERT_TRUE(map.try_insert_or_assign(64, counted(7)));
    {
      const auto guard = handle->pin();
      EXPECT_EQ(map.find(guard, 64)->value, 7U);
    }
    for (const std::size_t k : keys) {
      EXPECT_TRUE(map.erase(k));
      EXPECT_FALSE(map.erase(k));
    }
    EXPECT_TRUE(map.empty());
    ASSERT_TRUE(map.try_insert(12, counted(12))); // for the destructor
    ASSERT_TRUE(map.try_insert(largest, counted(13)));
  }
  while (collector.pending() != 0) {
    collector.collect();
  }
  EXPECT_EQ(counted::alive.load(), 0);
}

TEST(RadixMapTest, LikeAMap) {
  RELOCO_UNSAFE("test code: iterators and indexes stay within the live containers the test made") {
    const reloco::epoch_collector collector;
    const auto handle = collector.try_register();
    ASSERT_TRUE(handle);
    const reloco::radix_map<std::size_t> map(collector);
    std::map<std::size_t, std::size_t> model;
    std::mt19937_64 random(11);
    for (std::size_t i = 0; i < 60'000; ++i) {
      // Keys of every size, so that the tree grows and shrinks.
      const std::size_t key = static_cast<std::size_t>(random()) >> (random() % 64U) & ~std::size_t{0x30};
      switch (random() % (i % 20'000 < 10'000 ? 4U : 8U)) {
      case 0:
        EXPECT_EQ(static_cast<bool>(map.try_insert(key, i)), model.emplace(key, i).second);
        break;
      case 1:
        ASSERT_TRUE(map.try_insert_or_assign(key, i));
        model.insert_or_assign(key, i);
        break;
      case 2: {
        const auto guard = handle->pin();
        const auto found = map.find(guard, key);
        const auto expected = model.find(key);
        ASSERT_EQ(found.has_value(), expected != model.end());
        if (found.has_value()) {
          EXPECT_EQ(*found, expected->second);
        }
        break;
      }
      case 3: {
        const auto guard = handle->pin();
        const auto found = map.next(guard, key);
        const auto expected = model.lower_bound(key);
        ASSERT_EQ(found.has_value(), expected != model.end());
        if (found.has_value()) {
          EXPECT_EQ(found->key, expected->first);
          EXPECT_EQ(*found->value, expected->second);
        }
        break;
      }
      default: {
        const auto expected = model.lower_bound(key);
        const std::size_t victim = expected == model.end() ? key : expected->first;
        EXPECT_EQ(map.erase(victim), model.erase(victim) != 0);
      }
      }
      ASSERT_EQ(map.size(), model.size());
    }
  }
}

TEST(RadixMapTest, ReadersNeverSeeFreedValues) {
  struct pair {
    std::size_t key;
    std::size_t copy;
  };
  static constexpr std::size_t keys = 5000;
  static constexpr int rounds = 30'000;
  const reloco::epoch_collector collector;
  const reloco::radix_map<pair> map(collector);
  std::atomic<int> writers{2};
  std::atomic<int> wrong{0};
  with_threads([&](scoped_threads &threads) {
    for (unsigned t = 0; t < 2; ++t) {
      threads.spawn([&, t]() noexcept {
        std::mt19937 random(t);
        for (int i = 0; i < rounds; ++i) {
          const std::size_t key = random() % (i % 1000 < 500 ? 70U : keys);
          if (random() % 2U == 0) {
            (void)map.try_insert_or_assign(key, pair{key, key});
          } else {
            (void)map.erase(key);
          }
        }
        --writers;
      });
      threads.spawn([&, t]() noexcept {
        const auto handle = collector.try_register();
        std::mt19937 random(std::mt19937::result_type{t} + 10U);
        while (handle && writers.load() != 0) {
          const auto guard = handle->pin();
          const std::size_t key = random() % keys;
          if (const auto found = map.find(guard, key); found.has_value() && (found->key != key || found->copy != key)) {
            ++wrong;
          }
          if (const auto found = map.next(guard, key);
              found.has_value() && (found->key < key || found->value->key != found->key)) {
            ++wrong;
          }
        }
      });
    }
  });
  EXPECT_EQ(wrong.load(), 0);
}

} // namespace
