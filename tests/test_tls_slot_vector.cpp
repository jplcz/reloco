// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "scoped_threads.hpp"
#include "test_cell.hpp"

#include <gtest/gtest.h>
#include <reloco/default_allocator.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/scope.hpp>
#include <reloco/spin_lock.hpp>
#include <reloco/tls_slot_vector.hpp>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace {
struct int_tag {};
struct string_tag {};
struct other_int_tag {};

// A distinct trait Tag so this file's tls_local_slots doesn't share
// thread_local storage with any other translation unit's tests.
struct test_traits_tag {};
using local_slots = reloco::tls_local_slots<>;
using tagged_local_slots =
    reloco::tls_local_slots<reloco::null_mutex, reloco::bucket_growth::doubling_then_ratio, test_traits_tag>;

constexpr auto value_of = [](int &v) noexcept { return v; };

static_assert(reloco::is_sync_v<reloco::tls_slot_vector<reloco::spin_lock>>);
static_assert(!reloco::is_sync_v<reloco::tls_slot_vector<>>);
} // namespace

template <> struct reloco::tls_local_state_traits<test_traits_tag> {
  [[nodiscard]] static void *get() noexcept { return ptr_; }
  static void set(void *ptr RELOCO_REQUIRE_STATIC) noexcept { ptr_ = ptr; }

private:
  static inline thread_local void *ptr_ = nullptr;
};

TEST(TlsSlotVectorTest, GetOrCreateThenFind) {
  reloco::tls_slot_vector<> vec;
  auto created = vec.get_or_create<int, int_tag>(42);
  ASSERT_TRUE(created.has_value());
  EXPECT_EQ(created.value(), 42);

  auto found = vec.try_find<int, int_tag>();
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found.value(), 42);

  // Second get_or_create returns the existing value, not a fresh default.
  auto again = vec.get_or_create<int, int_tag>(999);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(again.value(), 42);
}

TEST(TlsSlotVectorTest, TryFindMissingFails) {
  reloco::tls_slot_vector<> vec;
  auto found = vec.try_find<int, other_int_tag>();
  ASSERT_FALSE(found.has_value());
  EXPECT_EQ(found.error(), reloco::error::not_found);
}

TEST(TlsSlotVectorTest, SetCreatesThenOverwrites) {
  reloco::tls_slot_vector<> vec;
  auto set_one = vec.set<std::string, string_tag>("one");
  ASSERT_TRUE(set_one.has_value());
  auto found = vec.try_find<std::string, string_tag>();
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found.value(), "one");

  auto set_uno = vec.set<std::string, string_tag>("uno");
  ASSERT_TRUE(set_uno.has_value());
  found = vec.try_find<std::string, string_tag>();
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found.value(), "uno");
}

TEST(TlsSlotVectorTest, EraseRemovesValue) {
  reloco::tls_slot_vector<> vec;
  auto created = vec.get_or_create<int, int_tag>(7);
  ASSERT_TRUE(created.has_value());
  auto erased = vec.erase<int, int_tag>();
  ASSERT_TRUE(erased.has_value());
  auto missing = vec.try_find<int, int_tag>();
  EXPECT_FALSE(missing.has_value());

  auto second_erase = vec.erase<int, int_tag>();
  ASSERT_FALSE(second_erase.has_value());
  EXPECT_EQ(second_erase.error(), reloco::error::not_found);
}

TEST(TlsSlotVectorTest, DistinctTagsGetDistinctSlots) {
  const test_cell<reloco::tls_slot_vector<>> vec{};
  auto created_int = vec->get_or_create<int, int_tag>(1);
  ASSERT_TRUE(created_int.has_value());
  auto created_string = vec->get_or_create<std::string, string_tag>("a");
  ASSERT_TRUE(created_string.has_value());
  auto created_other_int = vec->get_or_create<int, other_int_tag>(2);
  ASSERT_TRUE(created_other_int.has_value());

  auto found_int = vec->try_find<int, int_tag>();
  auto found_string = vec->try_find<std::string, string_tag>();
  auto found_other_int = vec->try_find<int, other_int_tag>();
  EXPECT_EQ(found_int.value(), 1);
  EXPECT_EQ(found_string.value(), "a");
  EXPECT_EQ(found_other_int.value(), 2);
}

TEST(TlsSlotVectorTest, ClearRunsDestructorsAndAllowsReuse) {
  static std::atomic<int> destroyed_count{0};
  struct tracked {
    tracked() = default;
    tracked(const tracked &) = default;
    ~tracked() { destroyed_count.fetch_add(1); }
  };
  struct tracked_tag {};

  {
    reloco::tls_slot_vector<> vec;
    auto created = vec.get_or_create<tracked, tracked_tag>();
    ASSERT_TRUE(created.has_value());
    // get_or_create()'s by-value parameters (the T{} default argument, an
    // intermediate copy) already destroyed a few temporaries by this
    // point -- only the *stored* slot value is still live, so compare a
    // before/after delta across clear() rather than an absolute count.
    int before_clear = destroyed_count.load();
    vec.clear();
    EXPECT_EQ(destroyed_count.load() - before_clear, 1); // exactly the one live, linked slot value.
    // clear() is safe to call again once already empty (a no-op: no
    // further destructor runs).
    vec.clear();
    EXPECT_EQ(destroyed_count.load() - before_clear, 1);
  }
}

TEST(TlsSlotVectorTest, AllocatorAccessorMatchesConstruction) {
  reloco::allocator_ref alloc = reloco::default_allocator();
  reloco::tls_slot_vector<> vec(alloc);
  // No operator== on allocator_ref -- verify indirectly: an object
  // allocated through vec's own get_or_create() is reachable and
  // correctly torn down via vec.allocator(), exercised by clear() in
  // the destructor at scope exit.
  auto created = vec.get_or_create<int, int_tag>(1);
  ASSERT_TRUE(created.has_value());
  EXPECT_EQ(created.value(), 1);
}

TEST(TlsSlotVectorTest, ReserveGrowsCapacityUpFront) {
  reloco::tls_slot_vector<> vec;
  ASSERT_TRUE(vec.reserve(8).has_value());

  // get_or_create() for a slot within the reserved capacity must not
  // need to grow again -- exercised indirectly here (a real regression
  // would show up as an allocator failure/incorrect value, not directly
  // observable capacity), the point being reserve() itself succeeds and
  // subsequent use behaves exactly like it would without reserve().
  auto created = vec.get_or_create<int, int_tag>(7);
  ASSERT_TRUE(created.has_value());
  EXPECT_EQ(created.value(), 7);
}

TEST(TlsSlotVectorTest, ReserveOfZeroIsANoOp) {
  reloco::tls_slot_vector<> vec;
  EXPECT_TRUE(vec.reserve(0).has_value());
}

TEST(TlsSlotVectorTest, GetOrCreateAndSetDoNotDeadlockUnderSpinLock) {
  // Regression test: get_or_create()/set() must never call into the
  // allocator while holding lock_ -- previously ensure_capacity() ran
  // entirely under the caller's lock_.lock()/unlock() pair, so growing
  // (which allocates) happened locked. A blocking allocator or a
  // preemption-disabled caller sharing this same instance would have
  // deadlocked/panicked; a plain spin_lock here at least proves the
  // "unlock, allocate, relock" discipline actually holds by running
  // clean under RELOCO_CAPABILITY lock-order annotations/TSan.
  reloco::tls_slot_vector<reloco::spin_lock> vec;
  auto created = vec.get_or_create<int, int_tag>(11);
  ASSERT_TRUE(created.has_value());
  EXPECT_EQ(created.value(), 11);

  auto was_set = vec.set<int, other_int_tag>(22);
  ASSERT_TRUE(was_set.has_value());
  auto found = vec.try_find<int, other_int_tag>();
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found.value(), 22);
}

TEST(TlsSlotVectorTest, WithLendsTheValue) {
  const reloco::tls_slot_vector<> vec;
  auto missing = vec.with<int, int_tag>(value_of);
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error(), reloco::error::not_found);

  ASSERT_TRUE((vec.with_or_create<int, int_tag>(5, [](int &v) noexcept { ++v; })).has_value());
  ASSERT_TRUE((vec.with_or_create<int, int_tag>(9, [](int &v) noexcept { ++v; })).has_value());
  EXPECT_EQ((vec.with<int, int_tag>(value_of).value()), 7);
}

TEST(TlsSlotVectorTest, WithMayUseOtherSlots) {
  const reloco::tls_slot_vector<> vec;
  auto sum = vec.with_or_create<int, int_tag>(1, [&vec](int &outer) noexcept {
    // Creating the inner value may move the slot array; the outer value stays where it is.
    auto inner = vec.with_or_create<int, other_int_tag>(20, value_of);
    outer += inner.value_or(0);
    return outer;
  });
  ASSERT_TRUE(sum.has_value());
  EXPECT_EQ(*sum, 21);
  EXPECT_EQ((vec.with<int, int_tag>(value_of).value()), 21);
}

TEST(TlsSlotVectorTest, ThreadsShareItWithAReaper) {
  static constexpr int rounds = 2000;
  const reloco::tls_slot_vector<reloco::spin_lock> vec;
  std::atomic<int> failures{0};
  with_threads([&](scoped_threads &threads) {
    for (int t = 0; t < 3; ++t) {
      threads.spawn([&vec, &failures] {
        for (int i = 0; i < rounds; ++i) {
          if (!vec.with_or_create<int, int_tag>(0, [](int &v) noexcept { ++v; }) || !vec.set<int, other_int_tag>(i))
            failures.fetch_add(1, std::memory_order_relaxed);
          auto erased = vec.erase<int, other_int_tag>();
          static_cast<void>(erased); // another thread may have been first
        }
      });
    }
    threads.spawn([&vec] {
      for (int i = 0; i < rounds; ++i)
        vec.clear(); // frees the slot array while the others grow it
    });
  });
  EXPECT_EQ(failures.load(), 0);
}

TEST(TlsSlotVectorDeathTest, UsingTheLentSlotIsCaught) {
  const reloco::tls_slot_vector<> vec;
  ASSERT_TRUE((vec.set<int, int_tag>(1).has_value()));
  EXPECT_DEATH(static_cast<void>(
                   vec.with<int, int_tag>([&vec](int &) noexcept { static_cast<void>(vec.erase<int, int_tag>()); })),
               "");
  EXPECT_DEATH(static_cast<void>(vec.with<int, int_tag>([&vec](int &) noexcept { vec.clear(); })), "");
}

TEST(TlsLocalSlotsTest, GetOrCreateThenFindPerThread) {
  auto created = local_slots::with_or_create<int, int_tag>(42, value_of);
  ASSERT_TRUE(created.has_value());
  EXPECT_EQ(created.value(), 42);

  auto found = local_slots::with<int, int_tag>(value_of);
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found.value(), 42);

  local_slots::clear_current();
  auto missing = local_slots::with<int, int_tag>(value_of);
  EXPECT_FALSE(missing.has_value());
}

TEST(TlsLocalSlotsTest, TryFindMissingFailsBeforeAnyCreate) {
  auto missing = local_slots::with<int, other_int_tag>(value_of);
  EXPECT_FALSE(missing.has_value());
  // clear_current() is a harmless no-op when nothing was ever created.
  local_slots::clear_current();
}

TEST(TlsLocalSlotsTest, DistinctThreadsGetIndependentValues) {
  std::atomic<int> failures{0};
  auto threads_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    std::vector<reloco::scoped_join_handle<void>> threads; // a dropped handle joins: keep them to run together
    for (int i = 0; i < 16; ++i) {
      {
        auto h = s.spawn([i, &failures]() noexcept {
          auto created = local_slots::with_or_create<int, int_tag>(i, value_of);
          if (!created || created.value() != i) {
            ++failures;
            return;
          }
          auto found = local_slots::with<int, int_tag>(value_of);
          if (!found || found.value() != i) {
            ++failures;
            return;
          }
          local_slots::clear_current();
          if (local_slots::with<int, int_tag>(value_of).has_value())
            ++failures;
        });
        ASSERT_TRUE(h.has_value());
        threads.push_back(std::move(*h));
      }
    }
  });
  ASSERT_TRUE(threads_scope.has_value());
  EXPECT_EQ(failures.load(), 0);
}

TEST(TlsLocalSlotsTest, CustomTraitsTagIsIndependentStorage) {
  auto set_result = tagged_local_slots::set<int, int_tag>(5);
  ASSERT_TRUE(set_result.has_value());
  auto found = tagged_local_slots::with<int, int_tag>(value_of);
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found.value(), 5);
  tagged_local_slots::clear_current();
}

TEST(TlsLocalSlotsDeathTest, ClearingWhileLentIsCaught) {
  ASSERT_TRUE((local_slots::set<int, int_tag>(1).has_value()));
  EXPECT_DEATH(static_cast<void>(local_slots::with<int, int_tag>([](int &) noexcept { local_slots::clear_current(); })),
               "");
  local_slots::clear_current();
}
