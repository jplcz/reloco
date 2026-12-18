// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// RELOCO_TLS_DECLARE/RELOCO_TLS_DEFINE, RELOCO_PER_CPU_DECLARE/
// RELOCO_PER_CPU_DEFINE, the singleton pairs and RELOCO_TLS_SLOT_INDEX_DECLARE/
// RELOCO_TLS_SLOT_INDEX_DEFINE: a consumer translation unit (this file) that only
// sees the declarations must use the very slot the owner (owner.cpp)
// defines. Built once per RELOCO_TLS_MODEL, plus once under RELOCO_SHARED
// with owner.cpp as the RELOCO_SHARED_BUILD unit (see CMakeLists.txt's
// jplcz_reloco_slot_ownership_*_tests). Both units are linked into one
// executable, so this checks the macros' expansion, ownership and linkage
// under every model; keeping one slot across *separately linked* shared
// objects additionally relies on the default visibility the declaration
// gives the owner's definition (see detail/slot_instance.hpp).

#include "slots.hpp"

#include <gtest/gtest.h>
#include <reloco/park.hpp>
#include <reloco/scope.hpp>
#include <reloco/thread.hpp>

#include <cstdint>
#include <utility>

#if RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_THREAD_LOCAL
#define SLOT_OWNERSHIP_MODEL ThreadLocal
#elif RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_SINGLE
#define SLOT_OWNERSHIP_MODEL Single
#elif RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_PTHREAD
#define SLOT_OWNERSHIP_MODEL Pthread
#else
#error "test_slot_ownership.cpp: unhandled RELOCO_TLS_MODEL"
#endif

#if defined(RELOCO_SHARED)
#define SLOT_OWNERSHIP_CONFIG Shared
#else
#define SLOT_OWNERSHIP_CONFIG HeaderOnly
#endif

#define SLOT_OWNERSHIP_CAT3_(a, b, c) a##_##b##_##c
#define SLOT_OWNERSHIP_CAT3(a, b, c) SLOT_OWNERSHIP_CAT3_(a, b, c)
#define SLOT_OWNERSHIP_SUITE SLOT_OWNERSHIP_CAT3(SlotOwnershipTest, SLOT_OWNERSHIP_MODEL, SLOT_OWNERSHIP_CONFIG)

namespace {

using pointer_slot = reloco::tls_provider<int *, slot_ownership::pointer_tag>;
using value_slot = reloco::tls_provider<std::int32_t, slot_ownership::value_tag>;
using record_slot = reloco::tls_provider<slot_ownership::record, slot_ownership::record_tag>;
using cpu_slot = reloco::per_cpu_provider<slot_ownership::cpu_block, slot_ownership::cpu_tag>;

} // namespace

TEST(SLOT_OWNERSHIP_SUITE, PointerSetHereIsReadByOwner) {
  int target = 0;
  ASSERT_TRUE(pointer_slot::set(&target).has_value());
  EXPECT_EQ(&target, slot_ownership::owner_pointer());
  ASSERT_TRUE(pointer_slot::set(nullptr).has_value());
  EXPECT_EQ(nullptr, slot_ownership::owner_pointer());
}

TEST(SLOT_OWNERSHIP_SUITE, SmallValueSetHereIsReadByOwner) {
  ASSERT_TRUE(value_slot::set(42).has_value());
  EXPECT_EQ(42, slot_ownership::owner_value());
}

TEST(SLOT_OWNERSHIP_SUITE, NonTrivialValueSetHereIsReadByOwner) {
  slot_ownership::record r;
  r.values[0] = 7;
  ASSERT_TRUE(record_slot::set(r).has_value());
  EXPECT_EQ(7, slot_ownership::owner_record());
}

TEST(SLOT_OWNERSHIP_SUITE, PerCpuBlockIsTheOwners) {
  {
    const slot_ownership::no_migration pinned;
    cpu_slot::get().hits = 3;
  }
  EXPECT_EQ(3, slot_ownership::owner_cpu_hits());
}

TEST(SLOT_OWNERSHIP_SUITE, SingletonIsTheOwners) {
  RELOCO_UNSAFE("tests run on one thread, holding the instance only through this pointer") {
    auto instance = reloco::fallible_singleton<slot_ownership::settings>::instance();
    ASSERT_TRUE(instance.has_value());
    (*instance)->level = 4;
    EXPECT_EQ(*instance, slot_ownership::owner_settings());
    EXPECT_EQ(4, slot_ownership::owner_settings()->level);
  }
}

TEST(SLOT_OWNERSHIP_SUITE, AtomicSingletonIsTheOwners) {
  RELOCO_UNSAFE("tests run on one thread, holding the instance only through this pointer") {
    auto instance = reloco::atomic_fallible_singleton<slot_ownership::registry>::instance();
    ASSERT_TRUE(instance.has_value());
    EXPECT_EQ(*instance, slot_ownership::owner_registry());
  }
}

TEST(SLOT_OWNERSHIP_SUITE, SlotIndexIsTheOwners) {
  using index = reloco::tls_slot_index<std::int64_t, slot_ownership::index_tag>;
  EXPECT_EQ(index::get(), slot_ownership::owner_slot_index());
}

#if RELOCO_TLS_MODEL != RELOCO_TLS_MODEL_SINGLE
// Ownership must not change thread-locality: another thread sees its own,
// default-initialized slot, both through the declaration and the owner.
TEST(SLOT_OWNERSHIP_SUITE, OtherThreadSeesItsOwnSlot) {
  ASSERT_TRUE(value_slot::set(5).has_value());
  std::int32_t seen_by_owner = -2;
  auto worker_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto worker = s.spawn([&seen_by_owner]() noexcept { seen_by_owner = slot_ownership::owner_value(); });
    ASSERT_TRUE(worker.has_value());
    std::move(*worker).join();
  });
  ASSERT_TRUE(worker_scope.has_value());
  EXPECT_EQ(0, seen_by_owner);
  EXPECT_EQ(5, slot_ownership::owner_value());
}
#endif

// park.hpp's parker: behind the RELOCO_API detail::current_thread_parker()
// (park.ipp), owned by reloco_compile.hpp (owner.cpp) under RELOCO_SHARED -- either way an unpark token stored
// through this thread's handle must be the one park() consumes.
TEST(SLOT_OWNERSHIP_SUITE, ParkConsumesTokenFromCurrentHandle) {
  reloco::this_thread::current().unpark();
  reloco::this_thread::park(); // returns at once: the token above is pending
  SUCCEED();
}
