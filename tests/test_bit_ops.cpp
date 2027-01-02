// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/bit_ops.hpp>

#include <cstdint>
#include <limits>

using namespace reloco;

TEST(BitOpsTest, CountingFunctions) {
  EXPECT_EQ(count_ones(std::uint8_t{0b10110000}), 3u);
  EXPECT_EQ(count_zeros(std::uint8_t{0b10110000}), 5u);
  EXPECT_EQ(count_ones(std::int32_t{-1}), 32u);
  EXPECT_EQ(leading_zeros(std::uint32_t{1}), 31u);
  EXPECT_EQ(leading_zeros(std::uint32_t{0}), 32u);
  EXPECT_EQ(leading_zeros(std::int16_t{-1}), 0u);
  EXPECT_EQ(trailing_zeros(std::uint64_t{8}), 3u);
  EXPECT_EQ(trailing_zeros(std::uint16_t{0}), 16u);
  EXPECT_EQ(leading_ones(std::uint8_t{0xF0}), 4u);
  EXPECT_EQ(trailing_ones(std::uint8_t{0x0F}), 4u);
  static_assert(count_ones(std::uint32_t{0xFF}) == 8u);
}

/** The bits one by one, to compare with. */
template <typename U> static unsigned int ones_one_by_one(U bits) noexcept {
  unsigned int count = 0;
  for (unsigned int i = 0; i < std::numeric_limits<U>::digits; ++i) {
    count += (static_cast<U>(bits >> i) & U{1}) != 0 ? 1u : 0u;
  }
  return count;
}

/** What kernels use on a CPU without an instruction for it: no library. */
TEST(BitOpsTest, CountsWithoutTheCompiler) {
  static_assert(detail::popcount_portable(std::uint64_t{0xFF00'0000'0000'0001}) == 9u);
  for (unsigned int i = 0; i < 0x1'0000; ++i) {
    ASSERT_EQ(detail::popcount_portable(static_cast<std::uint16_t>(i)), ones_one_by_one(static_cast<std::uint16_t>(i)));
    ASSERT_EQ(detail::popcount_portable(static_cast<std::uint8_t>(i & 0xFFu)), ones_one_by_one(i & 0xFFu));
  }
  std::uint64_t some = 1;
  for (unsigned int i = 0; i < 10'000; ++i) {
    some = some * 0x5851'F42D'4C95'7F2Du + 0x1405'7B7E'F767'814Fu; // wraps: any bits will do
    ASSERT_EQ(detail::popcount_portable(some), ones_one_by_one(some));
    ASSERT_EQ(detail::popcount_portable(static_cast<std::uint32_t>(some)),
              ones_one_by_one(static_cast<std::uint32_t>(some)));
  }
  EXPECT_EQ(detail::popcount_portable(~std::uint64_t{0}), 64u);
  EXPECT_EQ(detail::popcount_portable(~std::uint32_t{0}), 32u);
  EXPECT_EQ(detail::popcount_portable(std::uint64_t{0}), 0u);
#if defined(__SIZEOF_INT128__)
  __extension__ using wide = unsigned __int128;
  EXPECT_EQ(detail::popcount_portable(static_cast<wide>(~wide{0})), 128u);
  EXPECT_EQ(detail::popcount_portable(static_cast<wide>(wide{5} << 100)), 2u);
#endif
}

TEST(BitOpsTest, SwapReverseRotate) {
  EXPECT_EQ(swap_bytes(std::uint32_t{0x11223344}), 0x44332211u);
  EXPECT_EQ(swap_bytes(std::uint8_t{0xAB}), 0xAB);
  EXPECT_EQ(reverse_bits(std::uint8_t{0b00000001}), 0b10000000);
  EXPECT_EQ(reverse_bits(std::uint16_t{0x0001}), 0x8000);
  EXPECT_EQ(rotate_left(std::uint8_t{0b10000001}, 1), 0b00000011);
  EXPECT_EQ(rotate_right(std::uint8_t{0b00000011}, 1), 0b10000001);
  EXPECT_EQ(rotate_left(std::uint32_t{0x12345678}, 32), 0x12345678u);
  EXPECT_EQ(rotate_right(std::uint32_t{0x12345678}, 0), 0x12345678u);
  EXPECT_EQ(rotate_left(std::int8_t{-128}, 1), 1);
}

TEST(BitOpsTest, PowersOfTwo) {
  EXPECT_TRUE(is_power_of_two(64u));
  EXPECT_FALSE(is_power_of_two(0u));
  EXPECT_FALSE(is_power_of_two(65u));
  EXPECT_EQ(next_power_of_two(0u).value(), 1u);
  EXPECT_EQ(next_power_of_two(5u).value(), 8u);
  EXPECT_EQ(next_power_of_two(8u).value(), 8u);
  EXPECT_EQ(next_power_of_two(std::uint8_t{128}).value(), 128);
  EXPECT_EQ(next_power_of_two(std::uint8_t{129}).error(), error::integer_overflow);
}

TEST(BitOpsTest, DivCeilAndLogs) {
  EXPECT_EQ(div_ceil(7u, 2u).value(), 4u);
  EXPECT_EQ(div_ceil(8u, 2u).value(), 4u);
  EXPECT_EQ(div_ceil(std::uint8_t{255}, std::uint8_t{1}).value(), 255);
  EXPECT_EQ(div_ceil(1u, 0u).error(), error::division_by_zero);
  EXPECT_EQ(ilog2(1u).value(), 0u);
  EXPECT_EQ(ilog2(1000u).value(), 9u);
  EXPECT_EQ(ilog2(0).error(), error::invalid_argument);
  EXPECT_EQ(ilog2(-5).error(), error::invalid_argument);
  EXPECT_EQ(ilog10(9u).value(), 0u);
  EXPECT_EQ(ilog10(1000u).value(), 3u);
  EXPECT_EQ(ilog10(std::int64_t{999999999999}).value(), 11u);
  EXPECT_EQ(ilog10(0u).error(), error::invalid_argument);
}

TEST(BitOpsTest, CheckedPowAndShifts) {
  EXPECT_EQ(checked_pow(2, 10).value(), 1024);
  EXPECT_EQ(checked_pow(7, 0).value(), 1);
  EXPECT_EQ(checked_pow(-2, 3).value(), -8);
  EXPECT_EQ(checked_pow(std::int8_t{2}, 7).error(), error::integer_overflow);
  EXPECT_EQ(checked_pow(std::int8_t{-2}, 7).value(), -128);
  EXPECT_EQ(checked_pow(std::uint8_t{2}, 8).error(), error::integer_overflow);
  EXPECT_EQ(checked_pow(std::uint8_t{2}, 7).value(), 128);
  EXPECT_EQ(checked_pow(0, 100).value(), 0);
  EXPECT_EQ(checked_shl(1u, 31).value(), 0x80000000u);
  EXPECT_EQ(checked_shl(1u, 32).error(), error::integer_overflow);
  EXPECT_EQ(checked_shr(0x80u, 7).value(), 1u);
  EXPECT_EQ(checked_shr(1, 32).error(), error::integer_overflow);
  EXPECT_EQ(checked_shr(-8, 1).value(), -4);
}

TEST(BitOpsTest, LowBitsOfNoneAndAll) {
  EXPECT_EQ(reloco::low_bits<std::uint8_t>(0), 0U);
  EXPECT_EQ(reloco::low_bits<std::uint8_t>(3), 7U);
  EXPECT_EQ(reloco::low_bits<std::uint8_t>(8), 0xFFU);
  EXPECT_EQ(reloco::low_bits<std::uint8_t>(9), 0xFFU);
  EXPECT_EQ(reloco::low_bits<std::uint64_t>(0), 0U);
  EXPECT_EQ(reloco::low_bits<std::uint64_t>(33), 0x1FFFFFFFFULL);
  static_assert(reloco::low_bits<std::uint32_t>(32) == 0xFFFFFFFFU);
}
