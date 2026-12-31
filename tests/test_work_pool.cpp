// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// work_pool.hpp: every element once, whatever the sizes, the number of threads and the nesting.

#include "given_allocator.hpp"
#include "scoped_threads.hpp"

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/error.hpp>
#include <reloco/random.hpp>
#include <reloco/span.hpp>
#include <reloco/sync_atomic.hpp>
#include <reloco/unique_ptr.hpp>
#include <reloco/vector.hpp>
#include <reloco/work_pool.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>

namespace {

using reloco::error;
using reloco::span;

reloco::vector<std::uint32_t> numbers(std::size_t n, std::uint64_t seed, std::uint64_t below) {
  reloco::xoshiro256ss random(seed);
  reloco::vector<std::uint32_t> all;
  EXPECT_TRUE(all.try_reserve(n));
  for (std::size_t i = 0; i < n; ++i) {
    EXPECT_TRUE(all.try_push_back(static_cast<std::uint32_t>(reloco::uniform_below(random, below))));
  }
  return all;
}

class WorkPool : public ::testing::TestWithParam<std::size_t> {
protected:
  void SetUp() override { ASSERT_TRUE(pool.start(GetParam())); }
  reloco::work_pool pool;
};
INSTANTIATE_TEST_SUITE_P(Threads, WorkPool, ::testing::Values(0U, 1U, 3U, 8U));

TEST_P(WorkPool, EachElementOnce) {
  for (const std::size_t n : {0U, 1U, 2U, 7U, 100U, 10001U}) {
    for (const std::size_t grain : {0U, 1U, 3U, 5000U, 20000U}) {
      reloco::vector<int> all;
      ASSERT_TRUE(all.try_resize(n));
      pool.for_each(span<int>(all), [](int &v) noexcept { ++v; }, grain);
      pool.for_chunks(span<int>(all), grain + 1, [](std::size_t index, span<int> some) noexcept {
        for (int &v : some) {
          v += index < 100000 ? 1 : 0;
        }
      });
      for (const int v : all) {
        ASSERT_EQ(v, 2);
      }
    }
  }
}
TEST_P(WorkPool, Ranges) {
  for (const std::size_t n : {0U, 1U, 999U}) {
    reloco::sync_atomic<std::size_t> sum{0};
    pool.for_range(
        n,
        [&sum](std::size_t begin, std::size_t end) noexcept {
          for (std::size_t i = begin; i < end; ++i) {
            sum.fetch_add(i + 1, std::memory_order_relaxed);
          }
        },
        10);
    EXPECT_EQ(sum.load(std::memory_order_relaxed), n * (n + 1) / 2);
  }
}
TEST_P(WorkPool, StopsAtAnError) {
  reloco::sync_atomic<int> ran{0};
  const auto r = pool.for_range(
      1000000,
      [&ran](std::size_t begin, std::size_t) noexcept -> reloco::result<void> {
        ran.fetch_add(1, std::memory_order_relaxed);
        if (begin == 5) {
          return reloco::unexpected(error::invalid_argument);
        }
        return {};
      },
      1);
  EXPECT_EQ(r.error(), error::invalid_argument);
  EXPECT_LT(ran.load(std::memory_order_relaxed), 1000000);
  const auto good = numbers(100, 1, 10);
  EXPECT_TRUE(
      pool.for_each(span<const std::uint32_t>(good), [](const std::uint32_t &v) noexcept -> reloco::result<void> {
        if (v < 10) {
          return {};
        }
        return reloco::unexpected(error::out_of_bounds);
      }));
}
TEST_P(WorkPool, Reduce) {
  for (const std::size_t n : {0U, 1U, 31U, 32U, 33U, 5000U}) {
    const auto all = numbers(n, n, 1000);
    std::uint64_t want = 0;
    for (const std::uint32_t v : all) {
      want = want * 3 + v; // the order counts
    }
    struct part {
      std::uint64_t value{0};
      std::uint64_t scale{1}; // 3 to the number of elements
    };
    const part got = pool.reduce(
        span<const std::uint32_t>(all), part(),
        [](part p, const std::uint32_t &v) noexcept { return part{p.value * 3 + v, p.scale * 3}; },
        [](part a, part b) noexcept { return part{a.value * b.scale + b.value, a.scale * b.scale}; });
    EXPECT_EQ(got.value, want);
  }
}
std::uint64_t fibonacci(const reloco::work_pool &pool, unsigned n) noexcept {
  if (n < 2) {
    return n;
  }
  const auto [a, b] = pool.join([&pool, n]() noexcept { return fibonacci(pool, n - 1); },
                                [&pool, n]() noexcept { return fibonacci(pool, n - 2); });
  return a + b;
}
TEST_P(WorkPool, JoinNests) {
  EXPECT_EQ(fibonacci(pool, 16), 987U);
  int a = 0;
  int b = 0;
  pool.join([&a]() noexcept { a = 1; }, [&b]() noexcept { b = 2; });
  EXPECT_EQ(a + b, 3);
  auto made = pool.join([]() noexcept { return reloco::unique_ptr<int>::try_create(5); }, // not copied
                        []() noexcept { return 6; });
  ASSERT_TRUE(made.first);
  EXPECT_EQ(**made.first + made.second, 11);
}
TEST_P(WorkPool, LoopsInLoops) {
  reloco::sync_atomic<int> n{0};
  const reloco::work_pool &p = pool;
  pool.for_range(
      20,
      [&n, &p](std::size_t, std::size_t) noexcept {
        p.for_range(
            20, [&n](std::size_t begin, std::size_t end) noexcept { n.fetch_add(static_cast<int>(end - begin)); }, 1);
      },
      1);
  EXPECT_EQ(n.load(), 400);
}
TEST_P(WorkPool, Sort) {
  struct item {
    std::uint32_t key;
    std::uint32_t place;
  };
  for (const std::size_t n : {0U, 1U, 2U, 1023U, 1024U, 1025U, 4097U, 100000U}) {
    for (const std::uint64_t below : {3U, 1000000U}) {
      const auto keys = numbers(n, n, below);
      reloco::vector<item> all;
      reloco::vector<item> scratch;
      ASSERT_TRUE(all.try_resize(n));
      ASSERT_TRUE(scratch.try_resize(n));
      std::uint64_t sum = 0;
      for (std::uint32_t i = 0; i < n; ++i) {
        all[i] = {keys[i], i};
        sum += keys[i];
      }
      pool.sort(span<item>(all), span<item>(scratch),
                [](const item &a, const item &b) noexcept { return a.key < b.key; });
      for (std::size_t i = 0; i < n; ++i) {
        ASSERT_EQ(all[i].key, keys[all[i].place]);
        ASSERT_TRUE(i == 0 || all[i - 1].key < all[i].key ||
                    (all[i - 1].key == all[i].key && all[i - 1].place < all[i].place)); // so each is there once
        sum -= all[i].key;
      }
      EXPECT_EQ(sum, 0U);
    }
  }
}
TEST_P(WorkPool, SortMovesOnly) {
  constexpr std::size_t n = 5000;
  reloco::vector<reloco::unique_ptr<int>> all;
  reloco::vector<reloco::unique_ptr<int>> scratch;
  ASSERT_TRUE(scratch.try_resize(n));
  for (const std::uint32_t v : numbers(n, 5, 1000)) {
    auto one = reloco::unique_ptr<int>::try_create(static_cast<int>(v));
    ASSERT_TRUE(one);
    ASSERT_TRUE(all.try_push_back(std::move(*one)));
  }
  pool.sort(span<reloco::unique_ptr<int>>(all), span<reloco::unique_ptr<int>>(scratch),
            [](const reloco::unique_ptr<int> &a, const reloco::unique_ptr<int> &b) noexcept { return *a < *b; });
  for (std::size_t i = 1; i < n; ++i) {
    ASSERT_LE(*all[i - 1], *all[i]);
  }
}
TEST_P(WorkPool, SeveralCallers) {
  reloco::sync_atomic<int> wrong{0};
  const reloco::work_pool &p = pool;
  with_threads([&p, &wrong](scoped_threads &threads) {
    for (int t = 0; t < 4; ++t) {
      threads.spawn([&p, &wrong]() noexcept {
        reloco::array<int, 64> mine{};
        for (int round = 0; round < 500; ++round) {
          p.for_each(mine.as_span(), [](int &v) noexcept { ++v; }, 4);
          for (const int v : mine) {
            if (v != round + 1) {
              wrong.fetch_add(1);
            }
          }
        }
      });
    }
  });
  EXPECT_EQ(wrong.load(), 0);
}
TEST(WorkPoolThreads, OnlyStartAllocates) {
  constexpr int mine = 81;
  reloco::work_pool pool;
  blocks_left<mine> = 3;
  const bool started = pool.start(20, given_allocator<mine>()).has_value();
#if defined(RELOCO_THREAD_BACKEND_PTHREAD)
  EXPECT_FALSE(started);
#else
  EXPECT_TRUE(started); // std::thread has memory of its own
#endif
  blocks_left<mine> = -1;
  reloco::array<int, 100> all{};
  pool.for_each(all.as_span(), [](int &v) noexcept { ++v; }, 1);
  pool.stop();
  EXPECT_EQ(pool.parallelism(), 1U);
  pool.for_each(all.as_span(), [](int &v) noexcept { ++v; }, 1); // by the caller alone
  for (const int v : all) {
    EXPECT_EQ(v, 2);
  }
}

} // namespace
