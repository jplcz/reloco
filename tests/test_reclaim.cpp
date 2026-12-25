// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/arc_swap.hpp>
#include <reloco/epoch_reclaim.hpp>
#include <reloco/scope.hpp>

#include <atomic>
#include <cstdint>
#include <utility>
#include <vector>

namespace {

using reloco::arc_swap;
using reloco::epoch_collector;
using reloco::epoch_ptr;
using reloco::error;
using reloco::shared_ptr;

// Two halves that always match, and a count of the live ones. A reader of freed or half-written memory sees a mismatch.
class pair_value {
public:
  explicit pair_value(std::uint64_t v) noexcept : a_(v), b_(~v) { live.fetch_add(1); }
  pair_value(pair_value &&other) noexcept : a_(other.a_), b_(other.b_) { live.fetch_add(1); }
  pair_value(const pair_value &) = delete;
  pair_value &operator=(const pair_value &) = delete;
  pair_value &operator=(pair_value &&) = delete;
  ~pair_value() {
    a_ = 0;
    b_ = 0;
    live.fetch_sub(1);
  }
  [[nodiscard]] std::uint64_t get() const noexcept { return a_; }
  [[nodiscard]] bool whole() const noexcept { return a_ == ~b_; }

  static inline std::atomic<int> live{0};

private:
  std::uint64_t a_;
  std::uint64_t b_;
};

shared_ptr<pair_value> shared(std::uint64_t v) {
  auto made = reloco::try_create_combined_shared<pair_value>(v);
  EXPECT_TRUE(made);
  return std::move(*made);
}

std::uint64_t value_of(const shared_ptr<pair_value> &p) { return p->get(); }

TEST(ArcSwap, ReplacesAndKeepsWhatIsHeld) {
  {
    const arc_swap<pair_value> current(shared(1));
    const auto first = current.load();
    current.store(shared(2));
    EXPECT_EQ(first->get(), 1U);
    EXPECT_EQ(value_of(current.load()), 2U);
    EXPECT_EQ(first.use_count(), 1U);
    EXPECT_EQ(value_of(current.swap(shared(3))), 2U);
    EXPECT_EQ(pair_value::live.load(), 2);

    EXPECT_EQ(current.compare_store(first, shared(4)).error(), error::try_again);
    EXPECT_TRUE(current.compare_store(current.load(), shared(4)));
    EXPECT_EQ(value_of(current.load()), 4U);
    EXPECT_TRUE(current.update([](const shared_ptr<pair_value> &now) noexcept {
      return reloco::try_create_combined_shared<pair_value>(now->get() + 1);
    }));
    EXPECT_EQ(value_of(current.load()), 5U);
    EXPECT_EQ(current
                  .update([](const shared_ptr<pair_value> &) noexcept -> reloco::result<shared_ptr<pair_value>> {
                    return reloco::unexpected(error::io_error);
                  })
                  .error(),
              error::io_error);
    current.store(nullptr);
    EXPECT_FALSE(current.load());
  }
  EXPECT_EQ(pair_value::live.load(), 0);
}

TEST(ArcSwap, ReadersAndWritersRace) {
  static constexpr int writers = 2;
  static constexpr int rounds = 3000;
  {
    const arc_swap<pair_value> current(shared(0));
    std::atomic<int> writing{writers};
    const auto ran = reloco::scope([&](reloco::thread_scope &threads) noexcept {
      std::vector<reloco::scoped_join_handle<void>> all;
      for (int t = 0; t < 4; ++t) {
        auto reader = threads.spawn([&current, &writing]() noexcept {
          std::uint64_t last = 0;
          while (writing.load() != 0) {
            const auto now = current.load();
            EXPECT_TRUE(now->whole());
            EXPECT_GE(now->get(), last); // values only grow, so a reader never goes back
            last = now->get();
          }
        });
        ASSERT_TRUE(reader);
        all.push_back(std::move(*reader));
      }
      for (int t = 0; t < writers; ++t) {
        auto writer = threads.spawn([&current, &writing]() noexcept {
          for (int i = 0; i < rounds; ++i) {
            EXPECT_TRUE(current.update([](const shared_ptr<pair_value> &now) noexcept {
              return reloco::try_create_combined_shared<pair_value>(now->get() + 1);
            }));
          }
          writing.fetch_sub(1);
        });
        ASSERT_TRUE(writer);
        all.push_back(std::move(*writer));
      }
    });
    ASSERT_TRUE(ran);
    EXPECT_EQ(value_of(current.load()), std::uint64_t{writers} * rounds); // no update was lost
  }
  EXPECT_EQ(pair_value::live.load(), 0);
}

TEST(EpochReclaim, FreesOnlyWhatNobodyCanRead) {
  {
    const epoch_collector collector;
    const auto value = epoch_ptr<pair_value>::try_create(collector, pair_value(1));
    ASSERT_TRUE(value);
    const auto &current = value.value();
    auto handle = collector.try_register();
    ASSERT_TRUE(handle);
    const auto &reader = handle.value();
    {
      const auto guard = reader.pin();
      const auto seen = current.load(guard);
      ASSERT_TRUE(seen);
      EXPECT_TRUE(current.try_store(pair_value(2)));
      for (int i = 0; i < 5; ++i) {
        collector.collect();
      }
      EXPECT_EQ(collector.pending(), 1U);
      EXPECT_EQ(pair_value::live.load(), 2);
      EXPECT_TRUE(seen->whole());
      EXPECT_EQ(seen->get(), 1U);
      const auto inner = reader.pin(); // guards may overlap
      EXPECT_EQ(current.load(inner)->get(), 2U);
    }
    collector.collect();
    EXPECT_EQ(collector.pending(), 0U);
    EXPECT_EQ(pair_value::live.load(), 1);

    const auto guard = reader.pin();
    EXPECT_TRUE(current.try_update(guard, [](reloco::optional<const pair_value &> now) noexcept {
      return reloco::result<pair_value>(pair_value(now->get() + 10));
    }));
    EXPECT_EQ(current.load(guard)->get(), 12U);
    current.reset();
    EXPECT_FALSE(current.load(guard));
    EXPECT_EQ(collector.pending(), 2U); // left for the collector's destructor
  }
  EXPECT_EQ(pair_value::live.load(), 0);
}

TEST(EpochReclaim, CollectsByItself) {
  const epoch_collector collector;
  const epoch_ptr<pair_value> current(collector);
  for (std::uint64_t i = 0; i < 1000; ++i) {
    ASSERT_TRUE(current.try_store(pair_value(i)));
    EXPECT_LE(collector.pending(), 64U);
  }
}

#if GTEST_HAS_DEATH_TEST
TEST(EpochReclaimDeathTest, RejectsAGuardOfAnotherCollector) {
  const epoch_collector one;
  const epoch_collector other;
  const epoch_ptr<pair_value> current(one);
  const auto handle = other.try_register();
  ASSERT_TRUE(handle);
  const auto &stranger = handle.value();
  EXPECT_DEATH(
      {
        const auto guard = stranger.pin();
        (void)current.load(guard);
      },
      "another collector");
}
#endif

TEST(EpochReclaim, ReadersAndWritersRace) {
  static constexpr int writers = 2;
  static constexpr int rounds = 5000;
  {
    const epoch_collector collector;
    const auto made = epoch_ptr<pair_value>::try_create(collector, pair_value(0));
    ASSERT_TRUE(made);
    const auto &current = made.value();
    std::atomic<int> writing{writers};
    const auto ran = reloco::scope([&](reloco::thread_scope &threads) noexcept {
      std::vector<reloco::scoped_join_handle<void>> all;
      for (int t = 0; t < 4; ++t) {
        auto reader = threads.spawn([&collector, &current, &writing]() noexcept {
          while (writing.load() != 0) {
            const auto handle = collector.try_register(); // threads come and go
            ASSERT_TRUE(handle);
            const auto &here = handle.value();
            std::uint64_t last = 0;
            for (int i = 0; i < 100; ++i) {
              const auto guard = here.pin();
              const auto now = current.load(guard);
              ASSERT_TRUE(now);
              EXPECT_TRUE(now->whole());
              EXPECT_GE(now->get(), last);
              last = now->get();
            }
          }
        });
        ASSERT_TRUE(reader);
        all.push_back(std::move(*reader));
      }
      for (int t = 0; t < writers; ++t) {
        auto writer = threads.spawn([&collector, &current, &writing]() noexcept {
          const auto handle = collector.try_register();
          ASSERT_TRUE(handle);
          const auto &here = handle.value();
          for (int i = 0; i < rounds; ++i) {
            const auto guard = here.pin();
            EXPECT_TRUE(current.try_update(guard, [](reloco::optional<const pair_value &> now) noexcept {
              return reloco::result<pair_value>(pair_value(now->get() + 1));
            }));
          }
          writing.fetch_sub(1);
        });
        ASSERT_TRUE(writer);
        all.push_back(std::move(*writer));
      }
    });
    ASSERT_TRUE(ran);
    const auto handle = collector.try_register();
    ASSERT_TRUE(handle);
    const auto &here = handle.value();
    const auto guard = here.pin();
    EXPECT_EQ(current.load(guard)->get(), std::uint64_t{writers} * rounds);
  }
  EXPECT_EQ(pair_value::live.load(), 0);
}

} // namespace
