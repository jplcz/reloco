// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_global.hpp"

#include <gtest/gtest.h>
#include <reloco/call_location.hpp>
#include <reloco/lifetime.hpp>

#include <cstring>
#include <type_traits>

using reloco::call_location;
using reloco::call_location_ref;
using reloco::debug_call_location_ref;
using reloco::release_call_location_ref;

namespace {

/** @brief Fixture for `call_location`/`call_location_ref` tests; the types under test carry no mutable state. */
class CallLocationTest : public ::testing::Test {};

// A location-less and a location-aware overload sharing one implementation,
// mirroring call_location.hpp's @file "two kernel-API exports" example.
const test_global<const char *> shared_file{nullptr};
const test_global<int> shared_line{0};
const test_global<bool> shared_had_location{false};

void record_impl(call_location_ref where) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    shared_had_location.get() = where.has_value();
    if (where.has_value()) {
      const call_location loc = where.value();
      shared_file.get() = loc.file;
      shared_line.get() = loc.line;
    } else {
      shared_file.get() = nullptr;
      shared_line.get() = 0;
    }
  }
}

void record(call_location_ref where = call_location_ref::current()) { record_impl(where); }

extern "C" RELOCO_UNSAFE_ATTR("the only record_no_location in the program") void record_no_location() {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      record_impl(call_location_ref::none());
    }
  }
}

} // namespace

TEST_F(CallLocationTest, DefaultConstructedRefHasNoValue) {
  call_location_ref ref;
  EXPECT_FALSE(ref.has_value());
}

TEST_F(CallLocationTest, NoneFactoryHasNoValue) { EXPECT_FALSE(call_location_ref::none().has_value()); }

TEST_F(CallLocationTest, ConstructingFromCallLocationHasValue) {
  static constexpr call_location loc{"some_file.cpp", 42};
  call_location_ref ref(loc);
  ASSERT_TRUE(ref.has_value());
  EXPECT_STREQ(ref.value().file, "some_file.cpp");
  EXPECT_EQ(ref.value().line, 42);
}

TEST_F(CallLocationTest, ConstructingFromLocationWithNullFileHasNoValue) {
  static constexpr call_location loc{nullptr, 42};
  EXPECT_FALSE(call_location_ref(loc).has_value());
}

TEST_F(CallLocationTest, CurrentCapturesThisFileAndSomeLine) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    call_location_ref ref = call_location_ref::current();
    ASSERT_TRUE(ref.has_value());
#if RELOCO_CALL_LOCATION_HAS_BUILTINS

  EXPECT_NE(std::strstr(ref.value().file, "test_call_location.cpp"), nullptr);

#endif
  EXPECT_GT(ref.value().line, 0);
  }
}

#if RELOCO_CALL_LOCATION_HAS_BUILTINS

TEST_F(CallLocationTest, DefaultArgumentCapturesCallerLocation) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    const int call_line = __LINE__ + 1;
    record();
    EXPECT_TRUE(shared_had_location.get());
    ASSERT_NE(shared_file.get(), nullptr);

    EXPECT_NE(std::strstr(shared_file.get(), "test_call_location.cpp"), nullptr);

    EXPECT_EQ(shared_line.get(), call_line);
  }
}

TEST_F(CallLocationTest, DefaultArgumentCapturesDistinctCallerLines) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    const int first_line = __LINE__ + 1;
    record();
    const int first_captured = shared_line.get();
    const int second_line = __LINE__ + 1;
    record();
    const int second_captured = shared_line.get();
    EXPECT_EQ(first_captured, first_line);
    EXPECT_EQ(second_captured, second_line);
    EXPECT_NE(first_captured, second_captured);
  }
}

#endif // RELOCO_CALL_LOCATION_HAS_BUILTINS

TEST_F(CallLocationTest, ExplicitlyPassingNoneYieldsNoLocation) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    record(call_location_ref::none());
    EXPECT_FALSE(shared_had_location.get());
    EXPECT_EQ(shared_file.get(), nullptr);
    EXPECT_EQ(shared_line.get(), 0);
  }
}

TEST_F(CallLocationTest, FixedSignatureExportForwardsNoLocation) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    record_no_location();
    EXPECT_FALSE(shared_had_location.get());
    EXPECT_EQ(shared_file.get(), nullptr);
    EXPECT_EQ(shared_line.get(), 0);
  }
}

TEST_F(CallLocationTest, DebugCallLocationRefIsSameTypeAsCallLocationRef) {
  static_assert(std::is_same<debug_call_location_ref, call_location_ref>::value,
                "debug_call_location_ref must alias call_location_ref");
}

TEST_F(CallLocationTest, ReleaseCallLocationRefIsAlwaysEmpty) {
  EXPECT_FALSE(release_call_location_ref().has_value());
  EXPECT_FALSE(release_call_location_ref::none().has_value());
  EXPECT_FALSE(release_call_location_ref::current().has_value());
}

TEST_F(CallLocationTest, ReleaseCallLocationRefIsAnEmptyType) {
  EXPECT_TRUE(std::is_empty<release_call_location_ref>::value);
}

namespace {

// Paired debug/release overload pattern from call_location.hpp's @file
// mutex::lock example, exercised end to end: a real overload set (not
// just two distinctly-named functions), confirming an omitted-argument
// call resolves unambiguously to whichever side RELOCO_CALL_LOCATION_DEBUG
// currently selects.
const test_global<bool> last_had_location{false};
const test_global<bool> last_was_release_overload{false};

void lock_impl(call_location_ref where) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    last_had_location.get() = where.has_value();
    last_was_release_overload.get() = false;
  }
}

void lock(debug_call_location_ref where RELOCO_CALL_LOCATION_DEFAULT_IF_DEBUG) { lock_impl(where); }

void lock(release_call_location_ref where RELOCO_CALL_LOCATION_DEFAULT_IF_RELEASE) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    (void)where;
    lock_impl(call_location_ref::none());
    last_was_release_overload.get() = true;
  }
}

} // namespace

TEST_F(CallLocationTest, OmittedArgumentCallResolvesToDebugOverloadByDefault) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    static_assert(RELOCO_CALL_LOCATION_DEBUG, "this test assumes the default RELOCO_CALL_LOCATION_DEBUG == 1");
    lock();
    EXPECT_FALSE(last_was_release_overload.get());
#if RELOCO_CALL_LOCATION_HAS_BUILTINS
    EXPECT_TRUE(last_had_location.get());
#endif
  }
}

TEST_F(CallLocationTest, ExplicitDebugOverloadCallStillWorks) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    lock(debug_call_location_ref::none());
    EXPECT_FALSE(last_was_release_overload.get());
    EXPECT_FALSE(last_had_location.get());
  }
}

TEST_F(CallLocationTest, ExplicitReleaseOverloadCallStillWorks) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    lock(release_call_location_ref::none());
    EXPECT_TRUE(last_was_release_overload.get());
    EXPECT_FALSE(last_had_location.get());
  }
}
