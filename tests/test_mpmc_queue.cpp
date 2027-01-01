// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_global.hpp"

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/mpmc_queue.hpp>
#include <reloco/scope.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

using reloco::error;

namespace {

struct exhausted_allocator_tag {};

// Counts live instances, so leaks and double destruction show up.
struct tracked {
  static inline int live = 0;
  int value;
  explicit tracked(int v) noexcept : value(v) {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") { ++live; }
  }
  tracked(tracked &&other) noexcept : value(other.value) {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") { ++live; }
  }
  tracked(const tracked &) = delete;
  tracked &operator=(const tracked &) = delete;
  tracked &operator=(tracked &&) = delete;
  ~tracked() {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") { --live; }
  }
};

// Constant-initialized: zeroed cells are an empty queue.
const test_global<reloco::inline_mpmc_queue<int, 4>> static_queue{};

/** @brief Runs something while it is constructed: then its cell is claimed, and not yet filled. */
struct slow_element {
  int value;
  explicit slow_element(int v) noexcept : value(v) {}
  template <typename F> slow_element(int v, F &&meanwhile) noexcept : value(v) { meanwhile(); }
};

} // namespace

template <> struct reloco::allocator_traits<exhausted_allocator_tag> {
  using context_type = void;
  static reloco::result<reloco::mem_block> allocate(std::size_t, std::size_t) noexcept {
    return reloco::unexpected(reloco::error::allocation_failed);
  }
  static void deallocate(void *, std::size_t) noexcept {}
};

class MpmcQueueTest : public ::testing::Test {
protected:
  void SetUp() override {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      tracked::live = 0;
    }
  }
};

TEST_F(MpmcQueueTest, FifoOrderFullAndEmpty) {
  reloco::inline_mpmc_queue<int, 4> q;
  EXPECT_EQ(q.capacity(), 4U);
  EXPECT_TRUE(q.empty_approx());
  auto empty = q.try_pop();
  ASSERT_FALSE(empty);
  EXPECT_EQ(empty.error(), error::container_empty);
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(q.try_push(i));
  }
  EXPECT_EQ(q.size_approx(), 4U);
  auto full = q.try_push(99);
  ASSERT_FALSE(full);
  EXPECT_EQ(full.error(), error::capacity_exceeded);
  for (int i = 0; i < 4; ++i) {
    auto v = q.try_pop();
    ASSERT_TRUE(v);
    EXPECT_EQ(*v, i);
  }
  EXPECT_FALSE(q.try_pop());
}

TEST_F(MpmcQueueTest, WrapsAroundManyTimes) {
  reloco::inline_mpmc_queue<std::uint32_t, 8> q;
  std::uint32_t next_in = 0;
  std::uint32_t next_out = 0;
  for (int round = 0; round < 1000; ++round) {
    const int burst = 1 + round % 8;
    for (int i = 0; i < burst; ++i) {
      ASSERT_TRUE(q.try_push(next_in++));
    }
    for (int i = 0; i < burst; ++i) {
      auto v = q.try_pop();
      ASSERT_TRUE(v);
      EXPECT_EQ(*v, next_out++);
    }
  }
  EXPECT_TRUE(q.empty_approx());
}

TEST_F(MpmcQueueTest, StaticQueueIsUsableWithoutConstruction) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    ASSERT_TRUE(static_queue.get().try_push(7));
    auto v = static_queue.get().try_pop();
    ASSERT_TRUE(v);
    EXPECT_EQ(*v, 7);
  }
}

TEST_F(MpmcQueueTest, NonTrivialElementsAreMovedAndDestroyed) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    {
      reloco::inline_mpmc_queue<tracked, 4> q;
      ASSERT_TRUE(q.try_emplace(1));
      ASSERT_TRUE(q.try_push(tracked(2)));
      ASSERT_TRUE(q.try_emplace(3));
      EXPECT_EQ(tracked::live, 3);
      {
        auto v = q.try_pop();
        ASSERT_TRUE(v);
        EXPECT_EQ(v->value, 1);
        EXPECT_EQ(tracked::live, 3); // the popped copy, plus two queued
      }
      EXPECT_EQ(tracked::live, 2);
    } // the queue destroys what it still holds
    EXPECT_EQ(tracked::live, 0);
  }
}

TEST_F(MpmcQueueTest, OutlineQueueRoundsDownAndResetsCells) {
  reloco::array<reloco::mpmc_queue_cell<int>, 7> storage{};
  storage[0].sequence.store(12345); // garbage the constructor must clear
  reloco::outline_mpmc_queue<int> q(reloco::span<reloco::mpmc_queue_cell<int>>(storage.data(), storage.size()));
  EXPECT_EQ(q.capacity(), 4U);
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(q.try_push(i));
  }
  EXPECT_FALSE(q.try_push(4));
  auto v = q.try_pop();
  ASSERT_TRUE(v);
  EXPECT_EQ(*v, 0);
}

TEST_F(MpmcQueueTest, OutlineQueueWithTooFewCellsIsUnusable) {
  reloco::array<reloco::mpmc_queue_cell<int>, 1> storage{};
  reloco::outline_mpmc_queue<int> q(reloco::span<reloco::mpmc_queue_cell<int>>(storage.data(), storage.size()));
  EXPECT_EQ(q.capacity(), 0U);
  EXPECT_EQ(q.try_push(1).error(), error::invalid_argument);
  EXPECT_EQ(q.try_pop().error(), error::invalid_argument);
}

TEST_F(MpmcQueueTest, HeapQueueInitialization) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    reloco::heap_mpmc_queue<tracked> q;
    EXPECT_EQ(q.capacity(), 0U);
    EXPECT_EQ(q.try_emplace(1).error(), error::invalid_argument);
    ASSERT_TRUE(q.try_initialize(5));
    EXPECT_EQ(q.capacity(), 8U);
    EXPECT_EQ(q.try_initialize(16).error(), error::invalid_argument);
    ASSERT_TRUE(q.try_emplace(1));
    ASSERT_TRUE(q.try_emplace(2));
    EXPECT_EQ(tracked::live, 2);
  }
}

TEST_F(MpmcQueueTest, HeapQueueLeavesNothingBehind) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    {
      reloco::heap_mpmc_queue<tracked> q;
      ASSERT_TRUE(q.try_initialize(0));
      EXPECT_EQ(q.capacity(), 2U);
      ASSERT_TRUE(q.try_emplace(1));
    }
    EXPECT_EQ(tracked::live, 0);
  }
}

TEST_F(MpmcQueueTest, HeapQueueReportsAllocationFailureAndOverflow) {
  reloco::allocator<exhausted_allocator_tag> alloc;
  reloco::heap_mpmc_queue<int> q(alloc.ref());
  EXPECT_EQ(q.try_initialize(16).error(), error::allocation_failed);
  EXPECT_EQ(q.capacity(), 0U);
  reloco::heap_mpmc_queue<int> huge;
  EXPECT_EQ(huge.try_initialize(~std::size_t{0} / 2).error(), error::integer_overflow);
}

// Every value pushed is popped exactly once, and each consumer sees each producer's values in order.
TEST_F(MpmcQueueTest, ManyProducersManyConsumers) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    static constexpr unsigned producers = 4; // static: lambdas read it uncaptured (MSVC requires that)
    static constexpr unsigned consumers = 4;
    static constexpr std::uint32_t per_producer = 50000;
    reloco::heap_mpmc_queue<std::uint64_t> q;
    ASSERT_TRUE(q.try_initialize(64));

    std::atomic<std::uint32_t> popped{0};
    std::vector<std::vector<std::uint8_t>> seen(producers, std::vector<std::uint8_t>(per_producer, 0));
    std::atomic<bool> order_ok{true};
    auto threads_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
      std::vector<reloco::scoped_join_handle<void>> threads; // a dropped handle joins: keep them to run together
      for (unsigned p = 0; p < producers; ++p) {
        {
          auto h = s.spawn([&q, p]() noexcept {
            for (std::uint32_t i = 0; i < per_producer; ++i) {
              const std::uint64_t value = (std::uint64_t{p} << 32) | i;
              while (!q.try_push(value)) {
                std::this_thread::yield();
              }
            }
          });
          ASSERT_TRUE(h.has_value());
          threads.push_back(std::move(*h));
        }
      }
      for (unsigned c = 0; c < consumers; ++c) {
        {
          auto h = s.spawn([&q, &popped, &seen, &order_ok]() noexcept {
            std::vector<std::int64_t> last(producers, -1);
            while (popped.load(std::memory_order_relaxed) < producers * per_producer) {
              auto v = q.try_pop();
              if (!v) {
                std::this_thread::yield();
                continue;
              }
              const auto p = static_cast<std::size_t>(*v >> 32);
              const auto i = static_cast<std::uint32_t>(*v);
              if (static_cast<std::int64_t>(i) <= last[p]) {
                order_ok.store(false);
              }
              last[p] = i;
              seen[p][i] = static_cast<std::uint8_t>(seen[p][i] + 1); // each index is popped by one thread only
              popped.fetch_add(1, std::memory_order_relaxed);
            }
          });
          ASSERT_TRUE(h.has_value());
          threads.push_back(std::move(*h));
        }
      }
    });
    ASSERT_TRUE(threads_scope.has_value());
    EXPECT_TRUE(order_ok.load());
    for (unsigned p = 0; p < producers; ++p) {
      for (std::uint32_t i = 0; i < per_producer; ++i) {
        ASSERT_EQ(seen[p][i], 1) << "producer " << p << " value " << i;
      }
    }
    EXPECT_TRUE(q.empty_approx());
  }
}

TEST_F(MpmcQueueTest, APopSaysEmptyWhileTheCellThatIsNextIsBeingFilled) {
  const reloco::inline_mpmc_queue<slow_element, 4> q;
  ASSERT_TRUE(q.try_emplace(1, [&q]() noexcept {
    EXPECT_TRUE(q.try_push(slow_element(2)).has_value()); // another thread, which is faster
    EXPECT_EQ(q.try_pop().error(), reloco::error::container_empty);
  }));
  const auto first = q.try_pop();
  const auto second = q.try_pop();
  ASSERT_TRUE(first && second);
  EXPECT_EQ(first->value, 1);
  EXPECT_EQ(second->value, 2);
}
