// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/unsafe_cell.hpp>

#include <cstddef>
#include <string>
#include <type_traits>
#include <utility>

static_assert(!std::is_copy_constructible_v<reloco::unsafe_cell<int>>);
static_assert(std::is_nothrow_move_constructible_v<reloco::unsafe_cell<int>>);
static_assert(reloco::is_send_v<reloco::unsafe_cell<int>>);
static_assert(!reloco::is_sync_v<reloco::unsafe_cell<int>>);
static_assert(reloco::is_trivially_relocatable_v<reloco::unsafe_cell<int>>);

TEST(UnsafeCellTest, GetMutReachesTheValueThroughExclusiveAccess) {
  reloco::unsafe_cell<int> c(1);
  c.get_mut() = 2;
  EXPECT_EQ(c.get_mut(), 2);
}

TEST(UnsafeCellTest, GetChangesTheValueThroughSharedAccess) {
  const reloco::unsafe_cell<int> c(1);
  RELOCO_UNSAFE("no other reference to the value is live in this test") { c.get() = 5; }
  RELOCO_UNSAFE("no other reference to the value is live in this test") { EXPECT_EQ(c.get(), 5); }
}

TEST(UnsafeCellTest, InPlaceConstructsFromArguments) {
  reloco::unsafe_cell<std::string> c(std::in_place, std::size_t{3}, 'x');
  EXPECT_EQ(c.get_mut(), "xxx");
}

TEST(UnsafeCellTest, IntoInnerMovesTheValueOut) {
  reloco::unsafe_cell<std::string> c(std::string("value"));
  std::string out = std::move(c).into_inner();
  EXPECT_EQ(out, "value");
}

TEST(UnsafeCellTest, MoveTakesTheValue) {
  reloco::unsafe_cell<std::string> a(std::string("moved"));
  reloco::unsafe_cell<std::string> b(std::move(a));
  EXPECT_EQ(b.get_mut(), "moved");
  reloco::unsafe_cell<std::string> c;
  c = std::move(b);
  EXPECT_EQ(c.get_mut(), "moved");
}

TEST(UnsafeCellTest, FromMutViewsAValueInPlace) {
  int value = 1;
  reloco::unsafe_cell<int> &view = reloco::unsafe_cell<int>::from_mut(value);
  view.get_mut() = 2;
  EXPECT_EQ(value, 2);
}
