// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// concurrent_hash_map.hpp: against std::map, with threads, and without memory.

#include "given_allocator.hpp"
#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/concurrent_hash_map.hpp>
#include <reloco/epoch_reclaim.hpp>
#include <reloco/error.hpp>
#include <reloco/inline_string.hpp>
#include <reloco/random.hpp>
#include <reloco/string_view.hpp>
#include <reloco/sync_atomic.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <utility>

namespace {

using reloco::error;
using map_type = reloco::concurrent_hash_map<std::uint32_t, std::uint64_t>;

template <typename T> struct bad_hash { // everything in four places
  std::size_t operator()(const T &v) const noexcept { return static_cast<std::size_t>(v) % 4; }
};

struct counted {
  explicit counted(int v) noexcept : value(v) { ++alive; }
  counted(counted &&other) noexcept : value(other.value) { ++alive; }
  counted(const counted &) = delete;
  counted &operator=(const counted &) = delete;
  counted &operator=(counted &&) = delete;
  ~counted() { --alive; }
  int value;
  static inline std::atomic<int> alive{0};
};

TEST(ConcurrentHashMap, Basics) {
  const reloco::epoch_collector collector;
  const map_type m(collector);
  const auto thread = collector.try_register();
  ASSERT_TRUE(thread);
  const auto pin = thread->pin();
  EXPECT_TRUE(m.empty());
  EXPECT_FALSE(m.find(pin, 1U).has_value());
  EXPECT_FALSE(m.erase(1U));
  ASSERT_TRUE(m.try_insert(1, 10));
  EXPECT_EQ(m.try_insert(1, 11).error(), error::already_exists);
  const auto first = m.find(pin, 1U);
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(m.try_insert_or_assign(1, 12));
  EXPECT_EQ(*first, 10U); // still there for this pin
  EXPECT_EQ(m.find(pin, 1U), 12U);
  EXPECT_EQ(m.size(), 1U);
  ASSERT_TRUE(m.try_update(pin, 1, [](const std::uint64_t &old) noexcept { return old + 1; }));
  EXPECT_EQ(m.find(pin, 1U), 13U);
  EXPECT_EQ(m.try_update(pin, 2, [](const std::uint64_t &old) noexcept { return old; }).error(), error::not_found);
  EXPECT_EQ(m.try_update(pin, 1,
                         [](const std::uint64_t &) noexcept -> reloco::result<std::uint64_t> {
                           return reloco::unexpected(error::invalid_argument);
                         })
                .error(),
            error::invalid_argument);
  EXPECT_FALSE(m.erase_if(1U, [](const std::uint64_t &v) noexcept { return v == 5; }));
  EXPECT_TRUE(m.erase_if(1U, [](const std::uint64_t &v) noexcept { return v == 13; }));
  EXPECT_FALSE(m.contains(pin, 1U));
  EXPECT_TRUE(m.empty());
  const auto made = m.try_get_or_insert_with(pin, 7, []() noexcept { return std::uint64_t{70}; });
  ASSERT_TRUE(made);
  EXPECT_EQ(*made, 70U);
  const auto again = m.try_get_or_insert_with(pin, 7, []() noexcept { return std::uint64_t{71}; });
  ASSERT_TRUE(again);
  EXPECT_EQ(*again, 70U);
  EXPECT_EQ(m.try_get_or_insert_with(
                 pin, 8,
                 []() noexcept -> reloco::result<std::uint64_t> { return reloco::unexpected(error::invalid_argument); })
                .error(),
            error::invalid_argument);
  EXPECT_EQ(m.size(), 1U);
}
TEST(ConcurrentHashMap, TextByView) {
  using name = reloco::inline_string<15>;
  struct text_hash {
    std::size_t operator()(reloco::string_view s) const noexcept { return reloco::hash<reloco::string_view>()(s); }
    std::size_t operator()(const name &s) const noexcept { return (*this)(s.view()); }
  };
  struct text_equal {
    bool operator()(const name &a, reloco::string_view b) const noexcept { return a.view() == b; }
    bool operator()(const name &a, const name &b) const noexcept { return a.view() == b.view(); }
  };
  const reloco::epoch_collector collector;
  const reloco::concurrent_hash_map<name, int, text_hash, text_equal, 1> m(collector);
  const auto thread = collector.try_register();
  ASSERT_TRUE(thread);
  const auto pin = thread->pin();
  auto one = name::try_create("one");
  ASSERT_TRUE(one);
  ASSERT_TRUE(m.try_insert(std::move(*one), 1));
  EXPECT_EQ(m.find(pin, reloco::string_view("one")), 1);
  EXPECT_FALSE(m.contains(pin, reloco::string_view("two")));
  EXPECT_TRUE(m.erase(reloco::string_view("one")));
}
template <typename Map> void like_a_map(std::uint64_t seed, std::uint32_t keys, int rounds) {
  reloco::xoshiro256ss random(seed);
  const reloco::epoch_collector collector;
  const Map m(collector);
  const auto thread = collector.try_register();
  ASSERT_TRUE(thread);
  std::map<std::uint32_t, std::uint64_t> model;
  for (int round = 0; round < rounds; ++round) {
    const auto pin = thread->pin();
    const auto key = static_cast<std::uint32_t>(reloco::uniform_below(random, keys));
    const auto value = static_cast<std::uint64_t>(round);
    switch (reloco::uniform_below(random, 8)) {
    case 0:
    case 1:
    case 2:
      ASSERT_EQ(m.try_insert(key, value).has_value(), model.emplace(key, value).second);
      break;
    case 3:
      ASSERT_TRUE(m.try_insert_or_assign(key, value));
      model[key] = value;
      break;
    case 4:
      if (round % 512 == 0) {
        m.clear();
        model.clear();
      }
      break;
    default:
      ASSERT_EQ(m.erase(key), model.erase(key) != 0);
      break;
    }
    ASSERT_EQ(m.size(), model.size());
    const auto found = m.find(pin, key);
    ASSERT_EQ(found.has_value(), model.count(key) != 0);
    if (found.has_value()) {
      ASSERT_EQ(*found, model.at(key));
    }
    if (round % 256 == 0) {
      std::map<std::uint32_t, std::uint64_t> seen;
      m.for_each(pin, [&seen](const std::uint32_t &k, const std::uint64_t &v) noexcept { seen.emplace(k, v); });
      ASSERT_EQ(seen, model);
    }
  }
}
TEST(ConcurrentHashMap, LikeAMap) {
  like_a_map<map_type>(1, 1000, 60000);
  like_a_map<
      reloco::concurrent_hash_map<std::uint32_t, std::uint64_t, reloco::hash<std::uint32_t>, std::equal_to<>, 1>>(
      2, 40, 30000);
  like_a_map<reloco::concurrent_hash_map<std::uint32_t, std::uint64_t, bad_hash<std::uint32_t>>>(3, 60, 30000);
}
TEST(ConcurrentHashMap, FreesAll) {
  {
    const reloco::epoch_collector collector;
    const reloco::concurrent_hash_map<int, counted> m(collector);
    for (int i = 0; i < 1000; ++i) {
      ASSERT_TRUE(m.try_insert(i, counted(i)));
      ASSERT_TRUE(m.try_insert_or_assign(i / 2, counted(-i)));
    }
    EXPECT_FALSE(m.try_insert(5, counted(5)));
    for (int i = 0; i < 300; ++i) {
      EXPECT_TRUE(m.erase(i));
    }
    collector.collect();
    EXPECT_EQ(counted::alive, 700);
    m.clear();
    collector.collect();
    EXPECT_EQ(counted::alive, 0);
    ASSERT_TRUE(m.try_insert(1, counted(1)));
  }
  EXPECT_EQ(counted::alive, 0);
}
TEST(ConcurrentHashMap, KeepsItsSize) { // erased places are used again, or left behind
  constexpr int mine = 79;
  const reloco::epoch_collector collector(given_allocator<mine>());
  const reloco::concurrent_hash_map<std::uint32_t, int, reloco::hash<std::uint32_t>, std::equal_to<>, 1> m(collector);
  for (std::uint32_t i = 0; i < 10; ++i) {
    ASSERT_TRUE(m.try_insert(i, 1));
  }
  ASSERT_TRUE(m.erase(3U)); // its place stays, for the same key
  ASSERT_TRUE(m.try_insert(3, 0));
  const int before = blocks_given<mine>;
  for (int i = 0; i < 1000; ++i) {
    ASSERT_TRUE(m.erase(3U));
    ASSERT_TRUE(m.try_insert(3, i));
  }
  EXPECT_EQ(blocks_given<mine> - before, 1000); // no table
  for (std::uint32_t i = 100; i < 5000; ++i) {
    ASSERT_TRUE(m.try_insert(i, 1));
    ASSERT_TRUE(m.erase(i));
  }
  EXPECT_EQ(m.size(), 10U);
}
TEST(ConcurrentHashMap, NoMemory) {
  constexpr int mine = 80;
  const reloco::epoch_collector collector(given_allocator<mine>());
  const reloco::concurrent_hash_map<std::uint32_t, int, reloco::hash<std::uint32_t>, std::equal_to<>, 1> m(collector);
  int failures = 0;
  for (std::uint32_t i = 0; i < 200; ++i) {
    bool done = false;
    for (int blocks = 0; blocks < 4 && !done; ++blocks) {
      blocks_left<mine> = blocks;
      const auto r = m.try_insert(i, 1);
      blocks_left<mine> = -1;
      done = r.has_value();
      if (!done) {
        ++failures;
        ASSERT_EQ(r.error(), error::allocation_failed);
        ASSERT_EQ(m.size(), i);
      }
    }
    ASSERT_TRUE(done);
  }
  EXPECT_GT(failures, 200); // the entry each time, and now and then the table
  blocks_left<mine> = 0;
  for (std::uint32_t i = 0; i < 200; ++i) { // which needs none
    EXPECT_TRUE(m.erase(i));
  }
  blocks_left<mine> = -1;
}

// Values are twice the key plus a multiple of 2^32, so that a wrong one is seen.
constexpr std::uint64_t value_of(std::uint32_t key, std::uint64_t round) {
  return round << 32U | key * std::uint64_t{2};
}

TEST(ConcurrentHashMap, Threads) {
  const reloco::epoch_collector collector;
  const map_type m(collector);
  reloco::sync_atomic<int> wrong{0};
  reloco::sync_atomic<int> writers{4};
  with_threads([&collector, &m, &wrong, &writers](scoped_threads &threads) {
    for (std::uint32_t t = 0; t < 4; ++t) {
      threads.spawn([&collector, &m, &wrong, &writers, t]() noexcept { // each its own keys, in the same parts
        const auto thread = collector.try_register();
        for (std::uint32_t i = 0; thread && i < 20000; ++i) {
          const std::uint32_t key = i * 7 % 500 * 4 + t;
          const auto pin = thread->pin();
          const bool there = m.contains(pin, key);
          const bool ok = there ? m.erase(key) : m.try_insert(key, value_of(key, i)).has_value();
          if (!ok || m.contains(pin, key) == there) {
            wrong.fetch_add(1, std::memory_order_relaxed);
          }
        }
        writers.fetch_sub(1, std::memory_order_acq_rel);
      });
    }
    for (std::uint32_t t = 0; t < 4; ++t) {
      threads.spawn([&collector, &m, &wrong, &writers, t]() noexcept {
        const auto thread = collector.try_register();
        std::uint32_t key = t;
        while (thread && writers.load(std::memory_order_acquire) != 0) {
          const auto pin = thread->pin();
          key = (key + 13) % 2000;
          const auto found = m.find(pin, key);
          if (found.has_value() && (*found & 0xFFFFFFFFU) != value_of(key, 0)) {
            wrong.fetch_add(1, std::memory_order_relaxed);
          }
          if (key < 13) {
            m.for_each(pin, [&wrong](const std::uint32_t &k, const std::uint64_t &v) noexcept {
              if ((v & 0xFFFFFFFFU) != value_of(k, 0)) {
                wrong.fetch_add(1, std::memory_order_relaxed);
              }
            });
          }
        }
      });
    }
  });
  EXPECT_EQ(wrong.load(std::memory_order_relaxed), 0);
}
TEST(ConcurrentHashMap, ThreadsOnTheSameKeys) {
  const reloco::epoch_collector collector;
  const map_type m(collector);
  reloco::sync_atomic<int> made{0};
  reloco::sync_atomic<int> wrong{0};
  with_threads([&collector, &m, &made, &wrong](scoped_threads &threads) {
    for (int t = 0; t < 4; ++t) {
      threads.spawn([&collector, &m, &made, &wrong]() noexcept {
        const auto thread = collector.try_register();
        for (std::uint32_t i = 0; thread && i < 10000; ++i) {
          const auto pin = thread->pin();
          const std::uint32_t key = i % 100;
          const auto count = m.try_get_or_insert_with(pin, key, []() noexcept { return std::uint64_t{0}; });
          const auto added = m.try_update(pin, key, [](const std::uint64_t &n) noexcept { return n + 1; });
          if (!count || !added) {
            wrong.fetch_add(1, std::memory_order_relaxed);
          }
          if (m.try_insert(1000 + i, 0)) { // one of the four
            made.fetch_add(1, std::memory_order_relaxed);
          }
        }
      });
    }
  });
  EXPECT_EQ(wrong.load(std::memory_order_relaxed), 0);
  EXPECT_EQ(made.load(std::memory_order_relaxed), 10000);
  const auto thread = collector.try_register();
  ASSERT_TRUE(thread);
  const auto pin = thread->pin();
  for (std::uint32_t key = 0; key < 100; ++key) {
    ASSERT_EQ(m.find(pin, key), 400U); // none was lost
  }
}

} // namespace
