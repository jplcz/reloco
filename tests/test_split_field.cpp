// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// split_field.hpp: numbers whose bits are scattered over a word.

#include <gtest/gtest.h>

#include <reloco/error.hpp>
#include <reloco/split_field.hpp>

#include <cstdint>

namespace {

using reloco::error;

// RISC-V: branches, stores and jumps.
constexpr auto branch =
    reloco::make_split_field<std::uint32_t, std::int32_t>({{8, 4, 1}, {25, 6, 5}, {7, 1, 11}, {31, 1, 12}});
constexpr auto store = reloco::make_split_field<std::uint32_t, std::int32_t>({{7, 5, 0}, {25, 7, 5}});
constexpr auto jump =
    reloco::make_split_field<std::uint32_t, std::int32_t>({{21, 10, 1}, {20, 1, 11}, {12, 8, 12}, {31, 1, 20}});
// 32-bit Arm: movw takes 16 bits without a sign.
constexpr auto movw = reloco::make_split_field<std::uint32_t, std::uint16_t>({{0, 12, 0}, {16, 4, 12}});
constexpr auto whole = reloco::make_split_field<std::uint64_t, std::int64_t>({{0, 64, 0}});

static_assert(branch.mask() == 0xFE000F80U);
static_assert(branch.max() == 4094 && branch.min() == -4096);
static_assert(movw.max() == 0xFFFF && movw.min() == 0);
static_assert(whole.max() == INT64_MAX && whole.min() == INT64_MIN);
static_assert(branch.decode(0xFE000CE3U) == -8);

TEST(SplitField, KnownInstructions) {
  EXPECT_EQ(branch.encode(0x00000063U, -8), 0xFE000CE3U);   // beq x0, x0, -8
  EXPECT_EQ(store.encode(0x00112023U, 12), 0x00112623U);    // sw x1, 12(x2)
  EXPECT_EQ(jump.encode(0x000000EFU, 2048), 0x001000EFU);   // jal x1, 2048
  EXPECT_EQ(movw.encode(0xE3000000U, 0xABCD), 0xE30A0BCDU); // movw r0, #0xabcd
}
TEST(SplitField, WhatHasNoPlace) {
  EXPECT_EQ(branch.encode(0, 3).error(), error::invalid_argument);
  EXPECT_EQ(branch.encode(0, 4096).error(), error::out_of_range);
  EXPECT_EQ(branch.encode(0, -4098).error(), error::out_of_range);
  EXPECT_TRUE(branch.fits(-4096));
  EXPECT_FALSE(branch.fits(4096));
  EXPECT_FALSE(branch.fits(1));
}
TEST(SplitField, ThereAndBack) {
  for (std::int32_t v = branch.min(); v <= branch.max(); v += 2) {
    const auto word = branch.encode(0xFFFFFFFFU, v); // what was there does not matter
    ASSERT_TRUE(word);
    ASSERT_EQ(branch.decode(*word), v);
    ASSERT_EQ(*word | branch.mask(), 0xFFFFFFFFU);
  }
  for (const std::int64_t v : {std::int64_t{0}, std::int64_t{-1}, INT64_MIN, INT64_MAX}) {
    const auto word = whole.encode(0, v);
    ASSERT_TRUE(word);
    EXPECT_EQ(whole.decode(*word), v);
  }
}

} // namespace
