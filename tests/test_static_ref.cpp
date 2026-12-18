// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/static_ref.hpp>

namespace {
struct ops {
  int (*answer)() noexcept;
  int bias;
};
constexpr ops s_forty_two{[]() noexcept { return 42; }, 1};
constexpr ops s_seven{[]() noexcept { return 7; }, 2};
} // namespace

TEST(StaticRefTest, ReadsTheStaticObject) {
  constexpr auto table = reloco::static_ref<const ops>::of<s_forty_two>();
  EXPECT_EQ(table->answer(), 42);
  EXPECT_EQ(table.get().bias, 1);
  EXPECT_EQ((*table).answer(), 42);
}

TEST(StaticRefTest, ComparesByObject) {
  constexpr auto a = reloco::static_ref<const ops>::of<s_forty_two>();
  constexpr auto b = reloco::static_ref<const ops>::of<s_seven>();
  static_assert(a == reloco::static_ref<const ops>::of<s_forty_two>());
  static_assert(a != b);
  EXPECT_EQ(b->answer(), 7);
}
