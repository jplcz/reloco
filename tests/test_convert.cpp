// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/boxed_slice.hpp>
#include <reloco/convert.hpp>
#include <reloco/vector.hpp>

#include <cstdint>

namespace {
struct celsius {
  int degrees;
};
struct kelvin {
  int value;
};
struct meters {
  int v;
  meters(int x) noexcept : v(x) {}
};
} // namespace

template <> struct reloco::try_from_traits<kelvin, celsius> {
  static result<kelvin> convert(celsius &&c) noexcept {
    if (c.degrees < -273)
      return reloco::unexpected(error::out_of_range);
    return kelvin{c.degrees + 273};
  }
};

TEST(ConvertTest, IntegerRangeIsChecked) {
  auto ok = reloco::try_from<std::uint8_t>(200);
  ASSERT_TRUE(ok);
  EXPECT_EQ(ok.value(), 200);

  auto too_big = reloco::try_from<std::uint8_t>(300);
  ASSERT_FALSE(too_big);
  EXPECT_EQ(too_big.error(), reloco::error::integer_overflow);

  EXPECT_FALSE(reloco::try_into<unsigned>(-1));
  EXPECT_TRUE(reloco::try_into<std::int64_t>(std::uint32_t{4000000000u}));
}

TEST(ConvertTest, InfallibleImplicitConversionSucceeds) {
  auto m = reloco::try_from<meters>(5);
  ASSERT_TRUE(m);
  EXPECT_EQ(m.value().v, 5);
}

TEST(ConvertTest, UserSpecialization) {
  static_assert(reloco::try_convertible<kelvin, celsius>);
  static_assert(!reloco::try_convertible<celsius, kelvin>);
  EXPECT_EQ(reloco::try_from<kelvin>(celsius{27}).value().value, 300);
  EXPECT_EQ(reloco::try_from<kelvin>(celsius{-300}).error(), reloco::error::out_of_range);
}

TEST(ConvertTest, VectorToBoxedSlice) {
  reloco::vector<int> v;
  ASSERT_TRUE(v.try_push_back(1));
  ASSERT_TRUE(v.try_push_back(2));
  ASSERT_TRUE(v.try_push_back(3));
  auto b = reloco::try_from<reloco::boxed_slice<int>>(std::move(v));
  ASSERT_TRUE(b);
  ASSERT_EQ(b.value().size(), 3u);
  EXPECT_EQ(b.value()[2], 3);
}
