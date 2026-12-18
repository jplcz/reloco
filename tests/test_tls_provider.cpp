// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/scope.hpp>
#include <reloco/thread.hpp>
#include <reloco/tls_provider.hpp>

#include <atomic>
#include <functional>
#include <string>
#include <type_traits>

namespace {
struct int_tag {};
struct string_tag {};
struct other_int_tag {};

template <typename> constexpr bool is_reference_wrapper_v = false;
template <typename U> constexpr bool is_reference_wrapper_v<std::reference_wrapper<U>> = true;

// tls_provider<T, Tag>::get() returns result<std::reference_wrapper<T>> for
// every model/specialization with genuine addressable per-thread storage
// (every model apart from RELOCO_TLS_MODEL_PTHREAD's raw-pointer/small-
// trivial specializations, which return result<T> by value instead, since
// they have no such storage to reference -- e.g. `int` takes this path
// under RELOCO_TLS_MODEL_PTHREAD specifically). Unwraps either shape to a
// plain T for the tests below.
template <typename Provider> auto get_value() {
  auto result = Provider::get();
  EXPECT_TRUE(result.has_value());
  using value_type = std::decay_t<decltype(*result)>;
  if constexpr (is_reference_wrapper_v<value_type>) {
    return result->get();
  } else {
    return *result;
  }
}
template <typename Provider> auto get_value(reloco::allocator_ref alloc) {
  auto result = Provider::get(alloc);
  EXPECT_TRUE(result.has_value());
  using value_type = std::decay_t<decltype(*result)>;
  if constexpr (is_reference_wrapper_v<value_type>) {
    return result->get();
  } else {
    return *result;
  }
}
} // namespace

TEST(TlsProviderTest, DefaultsToZeroValueBeforeAnySet) {
  using provider = reloco::tls_provider<int, struct default_zero_tag>;
  EXPECT_EQ(get_value<provider>(), 0);
}

TEST(TlsProviderTest, SetThenGetRoundTripsOnTheCallingThread) {
  using provider = reloco::tls_provider<int, int_tag>;
  EXPECT_TRUE(provider::set(42).has_value());
  EXPECT_EQ(get_value<provider>(), 42);
  EXPECT_TRUE(provider::set(7).has_value());
  EXPECT_EQ(get_value<provider>(), 7);
}

TEST(TlsProviderTest, DistinctTagsAreIndependentSlotsForTheSameType) {
  using a = reloco::tls_provider<int, struct tag_a>;
  using b = reloco::tls_provider<int, struct tag_b>;
  ASSERT_TRUE(a::set(1).has_value());
  ASSERT_TRUE(b::set(2).has_value());
  EXPECT_EQ(get_value<a>(), 1);
  EXPECT_EQ(get_value<b>(), 2);
}

TEST(TlsProviderTest, WorksWithNonTrivialTypes) {
  using provider = reloco::tls_provider<std::string, string_tag>;
  EXPECT_TRUE(get_value<provider>().empty());
  ASSERT_TRUE(provider::set("hello").has_value());
  EXPECT_EQ(get_value<provider>(), "hello");
}

TEST(TlsProviderTest, EachThreadObservesItsOwnValue) {
  using provider = reloco::tls_provider<int, other_int_tag>;
  ASSERT_TRUE(provider::set(100).has_value());

  std::atomic<int> other_thread_initial{-1};
  std::atomic<int> other_thread_after_set{-1};

  auto handle_scope = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto handle = s.spawn([&]() noexcept {
      other_thread_initial.store(get_value<provider>(), std::memory_order_relaxed);
      EXPECT_TRUE(provider::set(999).has_value());
      other_thread_after_set.store(get_value<provider>(), std::memory_order_relaxed);
    });
    ASSERT_TRUE(handle.has_value());
    std::move(*handle).join();
  });
  ASSERT_TRUE(handle_scope.has_value());

  EXPECT_EQ(other_thread_initial.load(), 0); // fresh thread, not the main thread's 100
  EXPECT_EQ(other_thread_after_set.load(), 999);
  EXPECT_EQ(get_value<provider>(), 100); // main thread's own slot is unaffected
}

TEST(TlsProviderTest, AllocatorParameterDefaultsToDefaultAllocator) {
  // get()/set() accept an explicit allocator_ref for backends that need to
  // heap-allocate (RELOCO_TLS_MODEL_PTHREAD's heap-allocated
  // specialization); every model accepts (and, apart from that one
  // specialization, ignores) it, defaulting to default_allocator().
  using provider = reloco::tls_provider<int, struct explicit_allocator_tag>;
  ASSERT_TRUE(provider::set(5, reloco::default_allocator()).has_value());
  EXPECT_EQ(get_value<provider>(reloco::default_allocator()), 5);
}
