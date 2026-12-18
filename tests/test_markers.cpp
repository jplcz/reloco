// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/lifetime.hpp"
#include <gtest/gtest.h>
#include <reloco/markers.hpp>

#include <type_traits>
#include <utility>

namespace {
struct counted {
  int *live;
  explicit counted(int *l RELOCO_LIFETIMEBOUND) noexcept : live(l) {
    RELOCO_UNSAFE("test code: pointers point at live objects the test made") { ++*live; }
  }
  counted(counted &&other) noexcept : live(other.live) {
    RELOCO_UNSAFE("test code: pointers point at live objects the test made") { ++*live; }
  }
  counted(const counted &) = delete;
  counted &operator=(const counted &) = delete;
  ~counted() noexcept {
    RELOCO_UNSAFE("test code: pointers point at live objects the test made") { --*live; }
  }
};

struct tag_a {};
struct tag_b {};
template <typename Tag> struct handle {
  int id;
  reloco::phantom_data<Tag> tag;
};
} // namespace

TEST(ManuallyDropTest, ScopeExitDoesNotDestroy) {
  int live = 0;
  {
    reloco::manually_drop<counted> value(&live);
    EXPECT_EQ(live, 1);
  }
  EXPECT_EQ(live, 1);
}

TEST(ManuallyDropTest, DropDestroysOnce) {
  RELOCO_UNSAFE("test code: unsafe APIs are called under their documented contracts, on objects the test owns") {
    int live = 0;
    reloco::manually_drop<counted> value(&live);
    EXPECT_EQ(value->live, &live);
    value.drop();
    EXPECT_EQ(live, 0);
  }
}

TEST(ManuallyDropTest, IntoInnerReturnsOwnedValue) {
  int live = 0;
  {
    reloco::manually_drop<counted> value(&live);
    counted owned = std::move(value).into_inner();
    EXPECT_EQ(live, 1);
    EXPECT_EQ(owned.live, &live);
  }
  EXPECT_EQ(live, 0);
}

TEST(ManuallyDropTest, AccessAndCopy) {
  reloco::manually_drop<int> a(5);
  reloco::manually_drop<int> b(a);
  *b += 1;
  EXPECT_EQ(*a, 5);
  EXPECT_EQ(b.get(), 6);
}

TEST(PhantomDataTest, IsEmptyAndTypesDiffer) {
  static_assert(std::is_empty_v<reloco::phantom_data<int>>);
  static_assert(!std::is_same_v<handle<tag_a>, handle<tag_b>>);
  EXPECT_TRUE(reloco::phantom_data<int>() == reloco::phantom_data<int>());
  EXPECT_FALSE(reloco::phantom_data<int>() != reloco::phantom_data<int>());
}
