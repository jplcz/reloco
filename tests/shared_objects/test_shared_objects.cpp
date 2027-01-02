// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// Real shared objects (DLLs on Windows): the core library owns reloco's own
// state (reloco_compile.hpp) and every slot in so_slots.hpp; plugins a and b
// and this program are RELOCO_SHARED consumers built with
// -fvisibility=hidden. Each test sets state through one module and reads it
// through another, so a slot, singleton or cookie that split per module
// fails here instead of silently in production.

#include "../test_cell.hpp"

#include "so_plugin.hpp"
#include "so_slots.hpp"

#include <gtest/gtest.h>
#include <reloco/fault_injection.hpp>
#include <reloco/guarded_mutex.hpp>
#include <reloco/instant.hpp>
#include <reloco/scope.hpp>
#include <reloco/thread.hpp>

#include <atomic>
#include <cstdint>
#include <utility>

#if RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_THREAD_LOCAL && RELOCO_TYPE_ID_BY_NAME && !defined(_WIN32)
#define SO_TEST_SUITE SharedObjectsTest_ThreadLocalByName
#elif RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_THREAD_LOCAL
#define SO_TEST_SUITE SharedObjectsTest_ThreadLocal
#elif RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_PTHREAD
#define SO_TEST_SUITE SharedObjectsTest_Pthread
#else
#error "test_shared_objects.cpp: unhandled RELOCO_TLS_MODEL"
#endif

TEST(SO_TEST_SUITE, PointerSlotIsShared) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    int target = 0;
    a_set_pointer(&target);
    EXPECT_EQ(&target, b_get_pointer());
    a_set_pointer(nullptr);
    EXPECT_EQ(nullptr, b_get_pointer());
  }
}

TEST(SO_TEST_SUITE, RecordSlotIsShared) {
  a_set_record(9);
  EXPECT_EQ(9, b_get_record());
}

TEST(SO_TEST_SUITE, SlotStaysPerThread) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    a_set_record(11);
    int marker = 0;
    a_set_pointer(&marker);
    // The worker borrows nothing: it hands back what it saw.
    auto worker = reloco::spawn([]() noexcept { return std::make_pair(b_get_record(), b_get_pointer() == nullptr); });
    ASSERT_TRUE(worker.has_value());
    const auto [seen, pointer_is_null] = std::move(*worker).join();
    EXPECT_EQ(1, seen); // the record's default, not this thread's 11
    EXPECT_TRUE(pointer_is_null);
    a_set_pointer(nullptr);
  }
}

TEST(SO_TEST_SUITE, PerCpuBlockIsShared) {
  const std::int64_t first = a_bump_cpu();
  EXPECT_EQ(first + 1, b_bump_cpu());
}

TEST(SO_TEST_SUITE, SingletonsAreShared) {
  const std::int64_t first = a_bump_singleton();
  EXPECT_EQ(first + 1, b_bump_singleton());
  const std::int64_t entries = a_bump_registry();
  EXPECT_EQ(entries + 1, b_bump_registry());
}

TEST(SO_TEST_SUITE, SlotIndexAndTableAreShared) {
  EXPECT_EQ(a_slot_index(), b_slot_index());
  const std::int64_t first = a_add_local_slot(5);
  EXPECT_EQ(first + 1, b_add_local_slot(1));
}

TEST(SO_TEST_SUITE, MaskedPointerCrossesModules) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    int target = 0;
    EXPECT_EQ(&target, b_unmask(a_mask(&target)));
  }
}

TEST(SO_TEST_SUITE, UnparkThroughOneModuleWakesParkInAnother) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    // Written by the worker, read here: inside the lock that guards it, as Rust's Mutex<Option<Thread>>.
    reloco::guarded_mutex<reloco::optional<reloco::thread_handle>> handle;
    std::atomic<bool> ready{false};
    std::atomic<bool> woke_in_time{false};
    auto worker_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
      auto worker = s.spawn([&]() noexcept {
        {
          auto g = handle.lock();
          a_current_thread(&*g);
        }
        ready.store(true, std::memory_order_release);
        // Woken by the unpark below long before the timeout, unless plugin b
        // parks on a different parker than the handle plugin a handed out. The
        // unpark may also land first; then the pending token returns at once.
        const auto start = reloco::instant::now();
        (void)b_park_for(5000);
        woke_in_time.store(reloco::instant::now() - start < reloco::duration::from_millis(4000),
                           std::memory_order_release);
      });
      ASSERT_TRUE(worker.has_value());
      while (!ready.load(std::memory_order_acquire))
        reloco::this_thread::yield();
      {
        auto g = handle.lock();
        ASSERT_TRUE(g->has_value());
        RELOCO_UNSAFE("g holds a value: checked above") { (*g)->unpark(); }
      }
      std::move(*worker).join();
    });
    ASSERT_TRUE(worker_scope.has_value());
    EXPECT_TRUE(woke_in_time.load(std::memory_order_acquire));
  }
}

TEST(SO_TEST_SUITE, RegisteredTypeIdIsShared) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call") {
    reloco::type_id a_shared, a_local, a_ref, b_shared, b_local, b_ref;
    a_type_ids(&a_shared, &a_local, &a_ref);
    b_type_ids(&b_shared, &b_local, &b_ref);
    EXPECT_NE(a_local, a_ref);
    EXPECT_EQ(reloco::type_id_of<so_test::cross_module_fault>(), a_shared);
    EXPECT_EQ(a_shared, b_shared);
    EXPECT_EQ(a_shared.hash(), b_shared.hash());
#if RELOCO_TYPE_ID_BY_NAME
    EXPECT_EQ(a_local, b_local);
    EXPECT_EQ(a_local.hash(), b_local.hash());
    EXPECT_EQ(a_ref, b_ref); // qualified forms of a registered type match across modules too
    EXPECT_EQ(a_ref.hash(), b_ref.hash());
#else
    EXPECT_NE(a_local, b_local); // two TU-local types: address identity keeps them apart
#endif
  }
}

TEST(SO_TEST_SUITE, FaultArmedHereFiresInPlugin) {
  const test_cell<int> fires{0};
  auto hook = [&fires](int &value) noexcept {
    ++*fires;
    value = 7;
  };
  reloco::fault_injector<so_test::cross_module_fault, int> injector(hook);
  EXPECT_EQ(7, a_fire_fault(1));
  EXPECT_EQ(7, b_fire_fault(2));
  EXPECT_EQ(2, *fires);
}

// RELOCO_FAULT_FAIL in a plugin, and the one list of such points for the whole program.
TEST(SO_TEST_SUITE, FaultPointsOfPluginsAreListed) {
  const auto count = [] {
    std::uint64_t points = 0;
    std::uint64_t failed = 0;
    for (auto at = reloco::fault_record::first(); at.has_value(); at = at->next()) {
      if (reloco::string_view(at->site().tag) == "so_test::cross_module_failure") {
        ++points;
        failed += at->failed();
      }
    }
    return std::pair(points, failed);
  };
  EXPECT_TRUE(a_can_fail());
  EXPECT_EQ(std::pair(std::uint64_t{2}, std::uint64_t{0}), count());
  {
    auto hook = [](bool &fails, reloco::error &, const reloco::fault_site &) noexcept { fails = true; };
    reloco::fault_injector<so_test::cross_module_failure, bool, reloco::error, const reloco::fault_site> injector(hook);
    EXPECT_FALSE(a_can_fail());
    EXPECT_FALSE(b_can_fail());
  }
  EXPECT_TRUE(b_can_fail());
  EXPECT_EQ(std::pair(std::uint64_t{2}, std::uint64_t{2}), count());
}
