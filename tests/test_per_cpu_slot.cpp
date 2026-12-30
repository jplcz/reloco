// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// per_cpu_provider<T, Tag> and per_cpu_slot<T>. Compiled once per RELOCO_PER_CPU_MODEL (see CMakeLists.txt's
// jplcz_reloco_per_cpu_*_tests targets); the model-independent checks run in every build.

#include <gtest/gtest.h>
#include <reloco/atomic_context.hpp>
#include <reloco/per_cpu_provider.hpp>
#include <reloco/per_cpu_slot.hpp>
#include <reloco/scope.hpp>
#include <reloco/thread.hpp>

#include <algorithm>
#include <cstdint>
#include <reloco/span.hpp>
#include <type_traits>

namespace {

struct counters {
  std::uint64_t rx = 0;
  std::uint64_t tx = 0;
};

counters make_counters() noexcept { return counters{100, 200}; }

struct block {
  std::uint64_t hits;
  reloco::per_cpu_slot<counters> stats;
};
struct block_tag {};
struct other_tag {};

// What a kernel caller does before touching per-CPU data (disable preemption). Under the hosted per-CPU models a
// thread never changes CPU, so there is nothing to disable: the scope only tells reloco-atomic-context where the
// atomic section is.
struct RELOCO_ATOMIC_SCOPE no_migration {
  no_migration() noexcept {}
  ~no_migration() noexcept {}
  no_migration(const no_migration &) = delete;
  no_migration &operator=(const no_migration &) = delete;
};

} // namespace

TEST(PerCpuSlotTest, AllZeroBytesIsTheEmptyState) {
  reloco::per_cpu_slot<counters> slot{};
  EXPECT_FALSE(slot.is_ready());
  const reloco::span<const decltype(slot)> whole(&slot, 1);
  RELOCO_UNSAFE("the memory of the whole object is looked at, with its padding, which is zero in static memory too") {
    const auto bytes = whole.as_bytes();
    EXPECT_TRUE(std::all_of(bytes.begin(), bytes.end(), [](std::byte b) { return b == std::byte{0}; }));
  }
}

TEST(PerCpuSlotTest, InitBuildsOnceAndAccessIsScoped) {
  reloco::per_cpu_slot<counters> slot;
  slot.init(&make_counters);
  EXPECT_TRUE(slot.is_ready());
  const no_migration pinned;
  slot.with_mut([](counters &c) { c.rx += 1; });
  slot.init(+[]() noexcept { return counters{}; }); // a second init is a no-op
  EXPECT_EQ(slot.with([](const counters &c) { return c.rx; }), 101u);
  EXPECT_EQ(slot.with([](const counters &c) { return c.tx; }), 200u);
}

TEST(PerCpuProviderTest, TheBlockIsZeroFilledAndStable) {
  static_assert(std::is_standard_layout_v<block>);
  const no_migration pinned;
  block &b = reloco::per_cpu_provider<block, block_tag>::get();
  EXPECT_EQ(b.hits, 0u);
  EXPECT_FALSE(b.stats.is_ready());
  b.hits = 5;
  using provider = reloco::per_cpu_provider<block, block_tag>;
  EXPECT_EQ(&provider::get(), &b);
  EXPECT_EQ(provider::get().hits, 5u);
  b.hits = 0;
}

TEST(PerCpuProviderTest, DifferentTagsAreDifferentBlocks) {
  const no_migration pinned;
  auto &a = reloco::per_cpu_provider<std::uint64_t, block_tag>::get();
  auto &b = reloco::per_cpu_provider<std::uint64_t, other_tag>::get();
  EXPECT_NE(&a, &b);
}

TEST(PerCpuProviderTest, GetCpuIsBoundsChecked) {
  using provider = reloco::per_cpu_provider<std::uint64_t, block_tag>;
  ASSERT_GE(provider::cpu_count(), 1u);
  auto first = provider::get_cpu(0);
  ASSERT_TRUE(first.has_value());
  auto past = provider::get_cpu(provider::cpu_count());
  ASSERT_FALSE(past.has_value());
  EXPECT_EQ(past.error(), reloco::error::out_of_bounds);
}

#if (RELOCO_PER_CPU_MODEL == RELOCO_PER_CPU_MODEL_THREAD_LOCAL)
TEST(PerCpuProviderTest, ThreadLocalModelGivesEachThreadItsOwnBlock) {
  struct tag {};
  using provider = reloco::per_cpu_provider<std::uint64_t, tag>;
  {
    const no_migration pinned;
    provider::get() = 11;
  }
  std::uint64_t other = 99;
  auto handle_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto handle = s.spawn([&]() noexcept {
      const no_migration pinned;
      other = provider::get();
    });
    ASSERT_TRUE(handle.has_value());
    std::move(*handle).join();
  });
  ASSERT_TRUE(handle_scope.has_value());
  EXPECT_EQ(other, 0u);
  const no_migration pinned;
  EXPECT_EQ(provider::get(), 11u);
}
#endif
