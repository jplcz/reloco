// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/markers.hpp>

#include <type_traits>
#include <utility>

namespace {
struct counted {
  int *live;
  explicit counted(int *l) noexcept : live(l) { ++*live; }
  counted(counted &&other) noexcept : live(other.live) { ++*live; }
  counted(const counted &) = delete;
  counted &operator=(const counted &) = delete;
  ~counted() noexcept { --*live; }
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
  int live = 0;
  reloco::manually_drop<counted> value(&live);
  EXPECT_EQ(value->live, &live);
  value.drop();
  EXPECT_EQ(live, 0);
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
