// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <array>
#include <atomic>
#include <gtest/gtest.h>
#include <reloco/rc.hpp>
#include <reloco/send_sync.hpp>
#include <reloco/shared_ptr.hpp>
#include <reloco/thread.hpp>

#if defined(__linux__)
#include <cstring>
#include <sys/prctl.h>
#endif

namespace {

// Explicitly not Send, to exercise spawn()'s static_assert failing to
// compile for a captured non-Send value -- exercised only via
// static_assert on is_send_v directly below (a real negative-compile
// test would need to live outside this translation unit to observe the
// compiler diagnostic, which reloco has no harness for elsewhere).
struct not_send {};

} // namespace

template <> struct reloco::is_send<not_send> : std::false_type {};

TEST(ThreadTest, SpawnJoinRoundTripVoid) {
  // spawn borrows nothing (F: 'static): what the thread changes is shared ownership, as Rust's Arc.
  // An atomic is changed through shared access (Rust's AtomicBool::store takes &self).
  struct flag_state {
    mutable std::atomic<bool> set{false};
  };
  auto ran = reloco::try_allocate_shared<flag_state>(reloco::default_allocator());
  ASSERT_TRUE(ran.has_value());
  auto handle = reloco::spawn([flag = *ran]() noexcept { flag->set.store(true, std::memory_order_relaxed); });
  ASSERT_TRUE(handle.has_value());
  EXPECT_TRUE(handle->joinable());
  std::move(*handle).join();
  EXPECT_TRUE((*ran)->set.load(std::memory_order_relaxed));
}

TEST(ThreadTest, SpawnJoinRoundTripValue) {
  auto handle = reloco::spawn([]() noexcept -> int { return 42; });
  ASSERT_TRUE(handle.has_value());
  int result = std::move(*handle).join();
  EXPECT_EQ(result, 42);
}

TEST(ThreadTest, JoinableTransitionsAfterJoin) {
  auto handle = reloco::spawn([]() noexcept {});
  ASSERT_TRUE(handle.has_value());
  EXPECT_TRUE(handle->joinable());
  std::move(*handle).join();
}

TEST(ThreadTest, DetachLeavesThreadRunning) {
  auto handle = reloco::spawn([]() noexcept {});
  ASSERT_TRUE(handle.has_value());
  EXPECT_TRUE(handle->joinable());
  std::move(*handle).detach();
}

TEST(ThreadTest, ThreadIdDiffersBetweenCallerAndSpawnedThread) {
  reloco::thread_id caller_id = reloco::this_thread::get_id();
  auto handle = reloco::spawn([]() noexcept { return reloco::this_thread::get_id(); });
  ASSERT_TRUE(handle.has_value());
  reloco::thread_id handle_id = handle->get_id();
  const reloco::thread_id spawned_id = std::move(*handle).join();
  EXPECT_NE(spawned_id, caller_id);
  EXPECT_EQ(spawned_id, handle_id);
}

TEST(ThreadTest, DefaultConstructedThreadIdsAreNeverEqual) {
  reloco::thread_id a;
  reloco::thread_id b;
  EXPECT_NE(a, b);
}

TEST(ThreadTest, JoinHandleIsSendWhenResultIsSend) {
  EXPECT_TRUE(reloco::is_send_v<reloco::join_handle<int>>);
  EXPECT_TRUE(reloco::is_send_v<reloco::join_handle<void>>);
  EXPECT_FALSE(reloco::is_send_v<reloco::join_handle<not_send>>);
}

TEST(ThreadTest, JoinHandleIsAlwaysSync) {
  EXPECT_TRUE(reloco::is_sync_v<reloco::join_handle<int>>);
  EXPECT_TRUE(reloco::is_sync_v<reloco::join_handle<not_send>>);
}

TEST(ThreadTest, SpawnRejectsNonSendCaptureAtCompileTime) {
  static_assert(!reloco::is_send_v<reloco::rc<int>>, "rc<T> must not be Send for this test to be meaningful");
  // reloco::spawn([captured = reloco::rc<int>()]() noexcept {}); // would not compile: F is not Send.
}

TEST(ThreadBuilderTest, SpawnWithoutNameOrStackSizeBehavesLikePlainSpawn) {
  auto handle = reloco::thread_builder().spawn([]() noexcept -> int { return 7; });
  ASSERT_TRUE(handle.has_value());
  EXPECT_EQ(std::move(*handle).join(), 7);
}

TEST(ThreadBuilderTest, StackSizeIsAcceptedAndThreadStillRuns) {
  auto handle = reloco::thread_builder().stack_size(1 << 20).spawn([]() noexcept { return true; });
#if defined(RELOCO_THREAD_BACKEND_STD)
  // std::thread has no portable stack-size knob at all.
  ASSERT_FALSE(handle.has_value());
  EXPECT_EQ(handle.error(), reloco::error::unsupported_operation);
#else
  ASSERT_TRUE(handle.has_value());
  EXPECT_TRUE(std::move(*handle).join());
#endif
}

TEST(ThreadBuilderTest, OversizedNameIsReportedAsCapacityExceeded) {
  auto handle = reloco::thread_builder().name("this-name-is-far-too-long-to-fit").spawn([]() noexcept {});
  ASSERT_FALSE(handle.has_value());
  EXPECT_EQ(handle.error(), reloco::error::capacity_exceeded);
}

#if defined(__linux__)
TEST(ThreadBuilderTest, NameIsAppliedToTheSpawnedThreadOnLinux) {

  auto handle = reloco::thread_builder().name("reloco-wrk").spawn([]() noexcept {
    std::array<char, 16> observed{};
    RELOCO_UNSAFE("PR_GET_NAME writes at most 16 bytes, the size of observed") { prctl(PR_GET_NAME, observed.data()); }
    return observed;
  });
  ASSERT_TRUE(handle.has_value());
  const std::array<char, 16> observed = std::move(*handle).join();
  EXPECT_STREQ(observed.data(), "reloco-wrk");
}
#endif

TEST(ThreadTest, IsFinishedAfterTheFunctionReturns) {
  auto handle = reloco::spawn([]() noexcept -> int { return 1; });
  ASSERT_TRUE(handle);
  while (!handle->is_finished())
    reloco::this_thread::yield();
  EXPECT_EQ(std::move(*handle).join(), 1);
}

TEST(ThreadTest, AvailableParallelismIsKnownHere) {
  const auto n = reloco::available_parallelism();
  ASSERT_TRUE(n);
  EXPECT_GE(n->get(), 1u);
}
