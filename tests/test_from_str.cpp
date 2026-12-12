// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "reloco/from_str.hpp"

#include <gtest/gtest.h>

#include <cstdint>

using namespace reloco;

namespace {
enum class mode { fast, slow };
} // namespace

namespace reloco {
template <> struct from_str_traits<mode> {
  static result<mode> parse(string_view text) noexcept {
    if (text == "fast") {
      return mode::fast;
    }
    if (text == "slow") {
      return mode::slow;
    }
    return reloco::unexpected(error::invalid_argument);
  }
};
} // namespace reloco

TEST(FromStr, Integers) {
  EXPECT_EQ(from_str<std::uint16_t>("8080").value(), 8080);
  EXPECT_EQ(from_str<std::int32_t>("-42").value(), -42);
  EXPECT_EQ(from_str<std::uint8_t>("300").error(), error::out_of_range);
  EXPECT_EQ(from_str<int>("12x").error(), error::invalid_argument);
  EXPECT_EQ(from_str<int>("").error(), error::invalid_argument);
}

TEST(FromStr, Bool) {
  EXPECT_TRUE(from_str<bool>("true").value());
  EXPECT_FALSE(from_str<bool>("false").value());
  EXPECT_EQ(from_str<bool>("yes").error(), error::invalid_argument);
}

TEST(FromStr, CustomAndRefusals) {
  EXPECT_EQ(from_str<mode>("slow").value(), mode::slow);
  EXPECT_FALSE(from_str<mode>("other").has_value());
  static_assert(from_str_parsable<int>);
  static_assert(!from_str_parsable<string_view>);
  static_assert(!from_str_parsable<double>);
}
