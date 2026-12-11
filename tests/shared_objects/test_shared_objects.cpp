// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// Real shared objects (DLLs on Windows): the core library owns reloco's own
// state (reloco_compile.hpp) and every slot in so_slots.hpp; plugins a and b
// and this program are RELOCO_SHARED consumers built with
// -fvisibility=hidden. Each test sets state through one module and reads it
// through another, so a slot, singleton or cookie that split per module
// fails here instead of silently in production.

#include "so_plugin.hpp"
#include "so_slots.hpp"

#include <gtest/gtest.h>
#include <reloco/fault_injection.hpp>
#include <reloco/instant.hpp>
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
  int target = 0;
  a_set_pointer(&target);
  EXPECT_EQ(&target, b_get_pointer());
  a_set_pointer(nullptr);
  EXPECT_EQ(nullptr, b_get_pointer());
}

TEST(SO_TEST_SUITE, RecordSlotIsShared) {
  a_set_record(9);
  EXPECT_EQ(9, b_get_record());
}

TEST(SO_TEST_SUITE, SlotStaysPerThread) {
  a_set_record(11);
  std::int64_t seen = -2;
  int *seen_pointer = nullptr;
  int marker = 0;
  a_set_pointer(&marker);
  auto worker = reloco::spawn([&seen, &seen_pointer]() noexcept {
    seen = b_get_record();
    seen_pointer = b_get_pointer();
  });
  ASSERT_TRUE(worker.has_value());
  std::move(*worker).join();
  EXPECT_EQ(1, seen); // the record's default, not this thread's 11
  EXPECT_EQ(nullptr, seen_pointer);
  a_set_pointer(nullptr);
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
  int target = 0;
  EXPECT_EQ(&target, b_unmask(a_mask(&target)));
}

TEST(SO_TEST_SUITE, UnparkThroughOneModuleWakesParkInAnother) {
  reloco::optional<reloco::thread_handle> handle;
  std::atomic<bool> ready{false};
  std::atomic<bool> woke_in_time{false};
  auto worker = reloco::spawn([&]() noexcept {
    a_current_thread(&handle);
    ready.store(true, std::memory_order_release);
    // Woken by the unpark below long before the timeout, unless plugin b
    // parks on a different parker than the handle plugin a handed out. The
    // unpark may also land first; then the pending token returns at once.
    const auto start = reloco::instant::now();
    (void)b_park_for(5000);
    woke_in_time.store(reloco::instant::now() - start < reloco::duration::from_millis(4000), std::memory_order_release);
  });
  ASSERT_TRUE(worker.has_value());
  while (!ready.load(std::memory_order_acquire))
    reloco::this_thread::yield();
  handle->unpark();
  std::move(*worker).join();
  EXPECT_TRUE(woke_in_time.load(std::memory_order_acquire));
}

TEST(SO_TEST_SUITE, RegisteredTypeIdIsShared) {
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

TEST(SO_TEST_SUITE, FaultArmedHereFiresInPlugin) {
  int fires = 0;
  auto hook = [&fires](int &value) noexcept {
    ++fires;
    value = 7;
  };
  reloco::fault_injector<so_test::cross_module_fault, int> injector(hook);
  EXPECT_EQ(7, a_fire_fault(1));
  EXPECT_EQ(7, b_fire_fault(2));
  EXPECT_EQ(2, fires);
}
