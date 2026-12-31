// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// interner.hpp: values that are stored once.

#include <gtest/gtest.h>

#include <reloco/interner.hpp>
#include <reloco/typed_index.hpp>

#include <cstddef>
#include <cstdint>

namespace {

using expr_id = reloco::typed_index<struct expr_tag>;

struct expression {
  char what;
  expr_id left{};
  expr_id right{};
  friend bool operator==(const expression &a, const expression &b) noexcept {
    return a.what == b.what && a.left == b.left && a.right == b.right;
  }
};
struct expression_hash {
  std::size_t operator()(const expression &e) const noexcept {
    return static_cast<std::size_t>(static_cast<unsigned char>(e.what)) + e.left.raw() * std::size_t{31} +
           e.right.raw() * std::size_t{1009};
  }
};
struct all_the_same {
  std::size_t operator()(int) const noexcept { return 1; }
};

TEST(Interner, EqualValuesHaveOneNumber) {
  reloco::interner<expression, expr_id, expression_hash> all;
  const auto x = all.try_intern({'x'});
  const auto y = all.try_intern({'y'});
  ASSERT_TRUE(x && y);
  const auto sum = all.try_intern({'+', *x, *y});
  const auto same = all.try_intern({'+', *x, *y});
  const auto other = all.try_intern({'+', *y, *x});
  ASSERT_TRUE(sum && same && other);
  EXPECT_EQ(*sum, *same);
  EXPECT_NE(*sum, *other);
  EXPECT_EQ(all.size(), 4U);
  EXPECT_EQ(all[*sum].left, *x);
  EXPECT_EQ(all.find(expression{'y'}), *y);
  EXPECT_FALSE(all.find(expression{'z'}).has_value());
}
TEST(Interner, ManyAndBack) {
  reloco::interner<int, expr_id> all;
  EXPECT_FALSE(all.find(1).has_value());
  for (int i = 0; i < 10000; ++i) {
    ASSERT_EQ(all.try_intern(i * 64), expr_id(static_cast<std::uint32_t>(i)));
  }
  for (int i = 0; i < 10000; ++i) {
    ASSERT_EQ(all.find(i * 64), expr_id(static_cast<std::uint32_t>(i)));
  }
  all.truncate(100);
  EXPECT_FALSE(all.find(100 * 64).has_value());
  EXPECT_EQ(all.find(99 * 64), expr_id(99));
  EXPECT_EQ(all.try_intern(5), expr_id(100));
}
TEST(Interner, AllInOnePlace) {
  reloco::interner<int, expr_id, all_the_same> all;
  for (int i = 0; i < 300; ++i) {
    ASSERT_TRUE(all.try_intern(i));
  }
  EXPECT_EQ(all.find(250), expr_id(250));
  EXPECT_FALSE(all.find(300).has_value());
}

} // namespace
