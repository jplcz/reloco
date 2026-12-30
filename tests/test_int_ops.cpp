// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/int_ops.hpp>

#include <cstdint>
#include <limits>

using reloco::checked_abs;
using reloco::checked_add;
using reloco::checked_cast;
using reloco::checked_div;
using reloco::checked_mul;
using reloco::checked_neg;
using reloco::checked_rem;
using reloco::checked_sub;
using reloco::error;
using reloco::overflowing_add;
using reloco::overflowing_mul;
using reloco::overflowing_sub;
using reloco::saturating_add;
using reloco::saturating_mul;
using reloco::saturating_sub;
using reloco::wrapping_add;
using reloco::wrapping_mul;
using reloco::wrapping_sub;

TEST(IntOpsTest, CheckedAddSucceedsWithinRange) {
  const auto result = checked_add<int>(2, 3);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), 5);
}

TEST(IntOpsTest, CheckedAddFailsOnSignedOverflow) {
  const auto result = checked_add<int32_t>(std::numeric_limits<int32_t>::max(), 1);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedAddFailsOnSignedUnderflow) {
  const auto result = checked_add<int32_t>(std::numeric_limits<int32_t>::min(), -1);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedAddFailsOnUnsignedOverflow) {
  const auto result = checked_add<uint8_t>(255, 1);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedSubFailsOnUnsignedUnderflow) {
  const auto result = checked_sub<uint8_t>(0, 1);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedSubSucceedsWithinRange) {
  const auto result = checked_sub<int>(5, 3);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), 2);
}

TEST(IntOpsTest, CheckedMulFailsOnOverflow) {
  const auto result = checked_mul<int32_t>(std::numeric_limits<int32_t>::max(), 2);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedMulSucceedsWithinRange) {
  const auto result = checked_mul<int>(6, 7);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), 42);
}

TEST(IntOpsTest, WrappingAddWrapsUnsigned) { EXPECT_EQ(wrapping_add<uint8_t>(255, 1), 0); }

TEST(IntOpsTest, WrappingSubWrapsUnsigned) { EXPECT_EQ(wrapping_sub<uint8_t>(0, 1), 255); }

TEST(IntOpsTest, WrappingMulWraps) { EXPECT_EQ(wrapping_mul<uint8_t>(200, 2), static_cast<uint8_t>(400)); }

// 16-bit operands promote to int, where 0xFFFF * 0xFFFF overflows: the product must be taken unsigned (UBSan).
TEST(IntOpsTest, WrappingMulOfSixteenBitTypesDoesNotOverflowInt) {
  EXPECT_EQ(wrapping_mul<uint16_t>(0xFFFF, 0xFFFF), 1U);
  EXPECT_EQ(wrapping_mul<int16_t>(-32768, -32768), 0);
  EXPECT_EQ(wrapping_mul<int16_t>(-1, -1), 1);
  EXPECT_EQ(reloco::overflowing_mul<uint16_t>(0xFFFF, 0xFFFF).value, 1U);
  static_assert(wrapping_mul<uint16_t>(0xFFFF, 0xFFFF) == 1U, "constant evaluation would reject the overflow");
}

TEST(IntOpsTest, SaturatingAddClampsToMax) { EXPECT_EQ(saturating_add<uint8_t>(255, 10), 255); }

TEST(IntOpsTest, SaturatingSubClampsToMin) { EXPECT_EQ(saturating_sub<uint8_t>(0, 10), 0); }

TEST(IntOpsTest, SaturatingMulClampsSignedToMaxOrMin) {
  EXPECT_EQ(saturating_mul<int8_t>(100, 2), std::numeric_limits<int8_t>::max());
  EXPECT_EQ(saturating_mul<int8_t>(-100, 2), std::numeric_limits<int8_t>::min());
}

TEST(IntOpsTest, OverflowingAddReportsOverflow) {
  const auto result = overflowing_add<uint8_t>(255, 1);
  EXPECT_EQ(result.value, 0);
  EXPECT_TRUE(result.overflowed);
}

TEST(IntOpsTest, OverflowingSubReportsNoOverflowWithinRange) {
  const auto result = overflowing_sub<int>(5, 3);
  EXPECT_EQ(result.value, 2);
  EXPECT_FALSE(result.overflowed);
}

TEST(IntOpsTest, OverflowingMulReportsOverflow) {
  const auto result = overflowing_mul<int32_t>(std::numeric_limits<int32_t>::max(), 2);
  EXPECT_TRUE(result.overflowed);
}

TEST(IntOpsTest, CheckedDivSucceedsWithinRange) {
  const auto result = checked_div<int>(10, 3);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), 3);
}

TEST(IntOpsTest, CheckedDivFailsOnZeroDivisor) {
  const auto result = checked_div<int>(10, 0);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::division_by_zero);
}

TEST(IntOpsTest, CheckedDivFailsOnMinDividedByNegativeOne) {
  const auto result = checked_div<int32_t>(std::numeric_limits<int32_t>::min(), -1);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedDivWorksForUnsigned) {
  const auto result = checked_div<unsigned>(10, 4);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), 2);
}

TEST(IntOpsTest, CheckedRemSucceedsWithinRange) {
  const auto result = checked_rem<int>(10, 3);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), 1);
}

TEST(IntOpsTest, CheckedRemFailsOnZeroDivisor) {
  const auto result = checked_rem<int>(10, 0);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::division_by_zero);
}

TEST(IntOpsTest, CheckedRemFailsOnMinModuloNegativeOne) {
  const auto result = checked_rem<int32_t>(std::numeric_limits<int32_t>::min(), -1);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedNegSucceedsForOrdinarySignedValue) {
  const auto result = checked_neg<int>(5);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), -5);
}

TEST(IntOpsTest, CheckedNegFailsForSignedMin) {
  const auto result = checked_neg<int32_t>(std::numeric_limits<int32_t>::min());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedNegSucceedsForZeroUnsigned) {
  const auto result = checked_neg<unsigned>(0);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), 0U);
}

TEST(IntOpsTest, CheckedNegFailsForNonzeroUnsigned) {
  const auto result = checked_neg<unsigned>(5);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedAbsSucceedsForOrdinaryValues) {
  EXPECT_EQ(checked_abs<int>(-5).value(), 5);
  EXPECT_EQ(checked_abs<int>(5).value(), 5);
}

TEST(IntOpsTest, CheckedAbsFailsForSignedMin) {
  const auto result = checked_abs<int32_t>(std::numeric_limits<int32_t>::min());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedCastSignedToSignedNarrowingSucceeds) {
  const auto result = checked_cast<int8_t>(int32_t{100});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), 100);
}

TEST(IntOpsTest, CheckedCastSignedToSignedNarrowingFails) {
  const auto result = checked_cast<int8_t>(int32_t{200});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedCastSignedToSignedWideningAlwaysSucceeds) {
  const auto result = checked_cast<int64_t>(int8_t{-100});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), -100);
}

TEST(IntOpsTest, CheckedCastUnsignedToUnsignedNarrowingFails) {
  const auto result = checked_cast<uint8_t>(uint32_t{300});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedCastUnsignedToUnsignedWideningAlwaysSucceeds) {
  const auto result = checked_cast<uint64_t>(uint8_t{200});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), 200U);
}

TEST(IntOpsTest, CheckedCastSignedToUnsignedFailsForNegative) {
  const auto result = checked_cast<uint32_t>(int32_t{-1});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedCastSignedToUnsignedFailsWhenTooLarge) {
  const auto result = checked_cast<uint8_t>(int32_t{300});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedCastSignedToUnsignedSucceedsWithinRange) {
  const auto result = checked_cast<uint8_t>(int32_t{200});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), 200U);
}

TEST(IntOpsTest, CheckedCastUnsignedToSignedFailsWhenTooLarge) {
  const auto result = checked_cast<int8_t>(uint32_t{200});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error(), error::integer_overflow);
}

TEST(IntOpsTest, CheckedCastUnsignedToSignedSucceedsWithinRange) {
  const auto result = checked_cast<int32_t>(uint8_t{200});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), 200);
}

TEST(IntOpsTest, CheckedCastSameTypeAlwaysSucceeds) {
  const auto result = checked_cast<int>(int{42});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result.value(), 42);
}

// Note: `checked_add`/`checked_cast`/... are marked `constexpr` (always
// legal for a function), but `result<T>` (`expected<T, error>`) is not a
// C++17 literal type (its placement-new-based internals aren't
// `constexpr`-eligible until C++20), so a call through them can't
// actually be *evaluated* as a constant expression in C++17 mode -- see
// `wrapping.hpp`/`saturating.hpp` and `docs/reference.md` for the same
// caveat.

TEST(IntOpsTest, SaturatingSumsAndProductsStopAtTheGreatestNumber) {
  constexpr std::size_t most = std::numeric_limits<std::size_t>::max();
  static_assert(reloco::saturating_sum(2U, 3U) == 5U);
  static_assert(reloco::saturating_sum(most, std::size_t{1}) == most);
  EXPECT_EQ(reloco::saturating_sum(std::uint32_t{0xFFFFFFFF}, std::uint32_t{1}),
            std::size_t{0xFFFFFFFF} + (most > 0xFFFFFFFF));
  EXPECT_EQ(reloco::saturating_sum(std::size_t{1}, most - 2, std::size_t{1}), most);
  EXPECT_EQ(reloco::saturating_sum(std::size_t{1}, most - 2, std::size_t{9}, std::size_t{9}), most);
  EXPECT_EQ(reloco::saturating_product(std::size_t{6}, std::size_t{7}), 42U);
  EXPECT_EQ(reloco::saturating_product(most, std::size_t{0}), 0U);
  EXPECT_EQ(reloco::saturating_product(most / 2 + 1, std::size_t{2}), most);
}

TEST(IntOpsTest, NextMultipleOfIsTheNumberItselfOrAbove) {
  constexpr std::size_t most = std::numeric_limits<std::size_t>::max();
  static_assert(reloco::next_multiple_of(13U, 8U) == 16U);
  static_assert(reloco::saturating_next_multiple_of(most, std::size_t{8}) == most);
  for (unsigned of = 1; of < 40; ++of) {
    for (unsigned n = 0; n < 200; ++n) {
      const unsigned expected = (n + of - 1) / of * of;
      EXPECT_EQ(reloco::next_multiple_of(n, of), expected);
      EXPECT_EQ(reloco::checked_next_multiple_of(n, of).value(), expected);
      EXPECT_EQ(reloco::saturating_next_multiple_of(n, of), expected);
    }
  }
  EXPECT_EQ(reloco::next_multiple_of<std::uint8_t>(250, 5), 250);
  EXPECT_EQ(reloco::checked_next_multiple_of<std::uint8_t>(251, 5).value(), 255);
  EXPECT_EQ(reloco::checked_next_multiple_of<std::uint8_t>(249, 8).error(), reloco::error::integer_overflow);
  EXPECT_EQ(reloco::saturating_next_multiple_of<std::uint8_t>(249, 8), 255);
  EXPECT_EQ(reloco::checked_next_multiple_of(most - 7, std::size_t{8}).value(), most - 7);
  EXPECT_EQ(reloco::checked_next_multiple_of(most - 6, std::size_t{8}).error(), reloco::error::integer_overflow);
  EXPECT_EQ(reloco::checked_next_multiple_of(1U, 0U).error(), reloco::error::division_by_zero);
  EXPECT_DEATH(static_cast<void>(reloco::next_multiple_of(most, std::size_t{8})), "");
  EXPECT_DEATH(static_cast<void>(reloco::next_multiple_of(1U, 0U)), "");
}
