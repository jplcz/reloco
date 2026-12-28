// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// New elements have the default value of their type, also if that is not all zeros.

#include <gtest/gtest.h>

#include <reloco/detail/type_operations.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/outline_vector.hpp>
#include <reloco/secure_vector.hpp>
#include <reloco/sso_vector.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <type_traits>
#include <utility>

namespace {

struct with_defaults {
  int number = 7;
  bool flag = true;
};
struct plain {
  int number;
};
struct no_default {
  explicit no_default(int n) noexcept : number(n) {}
  int number;
};
static_assert(std::is_trivially_copyable_v<with_defaults>);

template <typename Vector> void grows(Vector v) {
  with_defaults other;
  other.number = 1;
  ASSERT_TRUE(v.try_push_back(other));
  ASSERT_TRUE(v.try_resize(4));
  EXPECT_EQ(v[0].number, 1);
  for (std::size_t i = 1; i < 4; ++i) {
    EXPECT_EQ(v[i].number, 7) << i;
    EXPECT_TRUE(v[i].flag) << i;
  }
  ASSERT_TRUE(v.try_resize(1));
  ASSERT_TRUE(v.try_resize(3, other));
  EXPECT_EQ(v[2].number, 1);
}

} // namespace

TEST(DefaultValues, Vectors) {
  grows(reloco::vector<with_defaults>());
  grows(reloco::inline_vector<with_defaults, 4>());
  grows(reloco::sso_vector<with_defaults, 2>());
  grows(reloco::secure_vector<with_defaults>());
  const auto sized = reloco::vector<with_defaults>::try_create_sized(2);
  ASSERT_TRUE(sized);
  EXPECT_EQ((*sized)[1].number, 7);
}

TEST(DefaultValues, Pairs) {
  reloco::vector<std::pair<with_defaults, int>> v;
  ASSERT_TRUE(v.try_resize(2));
  EXPECT_EQ(v[1].first.number, 7);
  EXPECT_EQ(v[1].second, 0);
}

TEST(DefaultValues, PointersToMembersAreNull) {
  reloco::vector<int plain::*> v;
  ASSERT_TRUE(v.try_resize(2));
  EXPECT_TRUE(v[1] == nullptr);
}

TEST(DefaultValues, WithoutADefaultValue) {
  reloco::vector<no_default> v;
  ASSERT_TRUE(v.try_resize(2, no_default(5)));
  ASSERT_TRUE(v.try_push_back(no_default(6)));
  EXPECT_EQ(v[1].number, 5);
  EXPECT_EQ(v[2].number, 6);
}

TEST(DefaultValues, OnlyZerosShareTheTable) {
  using reloco::detail::get_type_operations_for;
  const auto *shared = &reloco::detail::operations_for_trivial_element;
  EXPECT_EQ(get_type_operations_for<plain>(), shared);
  EXPECT_NE(get_type_operations_for<with_defaults>(), shared);
  EXPECT_NE((get_type_operations_for<std::pair<int, with_defaults>>()), shared);
}
