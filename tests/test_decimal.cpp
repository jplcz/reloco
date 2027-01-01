// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// decimal.hpp. Two million random calculations were compared with exact integers in Python once, by hand.

#include <reloco/decimal.hpp>

#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <string>

namespace {

using reloco::decimal;
using reloco::error;
using rounding = reloco::decimal_rounding;
using reloco::string_view;

std::string str(string_view text) {
  std::string out;
  for (const char c : text) {
    out += c;
  }
  return out;
}
std::string str(const decimal &d) {
  const auto text = d.to_text();
  return str(text.view());
}
/** @brief The number, or the name of the error. */
std::string str(const reloco::result<decimal> &d) {
  return d ? str(*d) : str(string_view(reloco::error_name(d.error())));
}
decimal num(string_view text) {
  const auto d = decimal::parse(text);
  EXPECT_TRUE(d) << str(text);
  return d ? *d : decimal();
}
std::string read(string_view text) { return str(decimal::parse(text)); }

constexpr string_view most = "99999999999999999999999999999999999999"; // 38 digits

TEST(Decimal, KeepsWhatWasWritten) {
  for (const string_view text :
       {"0", "0.00", "1", "-1", "19.99", "2.50", "-0.001", "100", "0.1", "123456789012345678.90"}) {
    EXPECT_EQ(read(text), str(text));
  }
  EXPECT_EQ(read(most), str(most));
  EXPECT_EQ(read("-0.99999999999999999999999999999999999999"), "-0.99999999999999999999999999999999999999");
  EXPECT_EQ(read("+3"), "3");
  EXPECT_EQ(read(".5"), "0.5");
  EXPECT_EQ(read("5."), "5");
  EXPECT_EQ(read("007"), "7");
  EXPECT_EQ(read("-0.0"), "0.0") << "no negative zero";
  EXPECT_EQ(str(decimal()), "0");
}

TEST(Decimal, ReadsExponents) {
  EXPECT_EQ(read("1.5e3"), "1500");
  EXPECT_EQ(read("1.5E+1"), "15");
  EXPECT_EQ(read("15e-3"), "0.015");
  EXPECT_EQ(read("1e37"), "10000000000000000000000000000000000000");
  EXPECT_EQ(read("1e38"), "out_of_range");
  EXPECT_EQ(read("1e-38"), "0.00000000000000000000000000000000000001");
  EXPECT_EQ(read("1e-39"), "out_of_range");
  EXPECT_EQ(read("0e99999999999"), "0");
  EXPECT_EQ(read("1e99999999999"), "out_of_range");
}

TEST(Decimal, RefusesWhatIsNoNumber) {
  for (const string_view text : {"", "-", ".", "+.", "1.2.3", "1,5", " 1", "1 ", "--1", "e5", "1e", "1e+", "1e5.",
                                 "0x10", "inf", "nan", "1_000"}) {
    EXPECT_EQ(read(text), "invalid_argument") << str(text);
  }
  EXPECT_EQ(read("100000000000000000000000000000000000000"), "out_of_range");
  EXPECT_EQ(read("0.000000000000000000000000000000000000001"), "out_of_range");
  EXPECT_TRUE(reloco::from_str<decimal>("1.5"));
}

TEST(Decimal, ComesFromIntegersAndGoesBack) {
  constexpr auto low = std::numeric_limits<std::int64_t>::min();
  constexpr auto high = std::numeric_limits<std::int64_t>::max();
  EXPECT_EQ(str(decimal(low)), "-9223372036854775808");
  EXPECT_EQ(str(decimal(std::numeric_limits<std::uint64_t>::max())), "18446744073709551615");
  EXPECT_EQ(str(decimal(-5)), "-5");
  EXPECT_EQ(decimal(high).digits().value(), high);
  EXPECT_EQ(decimal(low).digits().error(), error::integer_overflow) << "its digits have no sign";
  EXPECT_EQ(str(decimal::from_parts(-1999, 2)), "-19.99");
  EXPECT_EQ(str(decimal::from_parts(5, 3)), "0.005");
  EXPECT_EQ(str(decimal::from_parts(5, 39)), "out_of_range");
  EXPECT_EQ(num("-19.99").digits().value(), -1999);
  EXPECT_EQ(num("-19.00").to_integer().value(), -19);
  EXPECT_EQ(num("19.01").to_integer().error(), error::invalid_argument);
  EXPECT_EQ(num("19.01").scale(), 2U);
}

TEST(Decimal, AddsExactly) {
  EXPECT_EQ(str(num("0.10").plus(num("0.20"))), "0.30");
  EXPECT_EQ(str(num("1.5").plus(num("2.25"))), "3.75");
  EXPECT_EQ(str(num("1.5").minus(num("1.50"))), "0.00");
  EXPECT_EQ(str(num("1").minus(num("2.5"))), "-1.5");
  EXPECT_EQ(str(num("-1").minus(num("-2.5"))), "1.5");
  EXPECT_EQ(str(num("-1").plus(num("-2.5"))), "-3.5");
  EXPECT_EQ(str(num(most).plus(decimal(1))), "integer_overflow");
  EXPECT_EQ(str(num(most).plus(num("0.00"))), str(most)) << "zeros that do not fit are dropped";
  EXPECT_EQ(str(num(most).plus(num("0.01"))), "integer_overflow") << "anything else is not";
}

TEST(Decimal, MultipliesExactly) {
  EXPECT_EQ(str(num("19.99").times(decimal(3))), "59.97");
  EXPECT_EQ(str(num("-1.5").times(num("1.50"))), "-2.250");
  EXPECT_EQ(str(num("-1.5").times(num("0.0"))), "0.00");
  EXPECT_EQ(str(num("1e20").times(num("1e18"))), "integer_overflow");
  EXPECT_EQ(str(num("0.00000000000000000002").times(num("0.0000000000000000005"))),
            "0.00000000000000000000000000000000000001");
  EXPECT_EQ(str(num(most).times(num("0.1"))), "9999999999999999999999999999999999999.9");
  EXPECT_EQ(str(num("59.97").times(num("0.23"), 2, rounding::half_even)), "13.79");
  EXPECT_EQ(str(num("2").times(num("3"), 2, rounding::down)), "6.00");
}

TEST(Decimal, DividesAsToldTo) {
  EXPECT_EQ(str(decimal(10).divided_by(decimal(3), 2, rounding::half_up)), "3.33");
  EXPECT_EQ(str(decimal(-10).divided_by(decimal(3), 0, rounding::floor)), "-4");
  EXPECT_EQ(str(num("0.001").divided_by(num("1000"), 38, rounding::down)), "0.00000100000000000000000000000000000000");
  EXPECT_EQ(str(decimal(1).divided_by(num("1e-38"), 0, rounding::down)), "integer_overflow");
  EXPECT_EQ(str(num("1e37").divided_by(num("1e-38"), 38, rounding::down)), "integer_overflow");
  EXPECT_EQ(str(num("1.2345").divided_by(decimal(1), 2, rounding::half_even)), "1.23");
  EXPECT_EQ(str(decimal(1).divided_by(num("0.0"), 2, rounding::down)), "division_by_zero");
  EXPECT_EQ(str(decimal(1).divided_by(decimal(3), 39, rounding::down)), "out_of_range");
  EXPECT_EQ(str(num("7.5").remainder(decimal(2))), "1.5");
  EXPECT_EQ(str(num("-7.5").remainder(decimal(2))), "-1.5");
  EXPECT_EQ(str(num("7.5").remainder(num("0"))), "division_by_zero");
}

TEST(Decimal, RoundsInAllWays) {
  struct row {
    string_view value;
    string_view all; // half_even half_up half_down up down ceiling floor
  };
  for (const row &r : {row{"2.5", "2 3 2 3 2 3 2"}, row{"3.5", "4 4 3 4 3 4 3"}, row{"-2.5", "-2 -3 -2 -3 -2 -2 -3"},
                       row{"2.51", "3 3 3 3 2 3 2"}, row{"2.49", "2 2 2 3 2 3 2"}, row{"2.00", "2 2 2 2 2 2 2"},
                       row{"-0.4", "0 0 0 -1 0 0 -1"}, row{"2.5000000001", "3 3 3 3 2 3 2"}}) {
    std::string all;
    for (const rounding how : {rounding::half_even, rounding::half_up, rounding::half_down, rounding::up,
                               rounding::down, rounding::ceiling, rounding::floor}) {
      all += (all.empty() ? "" : " ") + str(num(r.value).rounded(0, how));
      // Dividing by 1 is the same.
      EXPECT_EQ(str(num(r.value).divided_by(decimal(1), 0, how)), str(num(r.value).rounded(0, how)));
    }
    EXPECT_EQ(all, str(r.all)) << str(r.value);
  }
  EXPECT_EQ(str(num("1.5").rounded(3, rounding::down)), "1.500");
  EXPECT_EQ(str(num("9.995").rounded(2, rounding::half_up)), "10.00");
  EXPECT_EQ(str(num(most).rounded(1, rounding::down)), "integer_overflow");
  EXPECT_EQ(str(num("1").rounded(39, rounding::down)), "out_of_range");
}

TEST(Decimal, SharesToTheLastCent) {
  const decimal bill = num("-10.00");
  decimal sum;
  std::string all;
  for (std::uint32_t i = 0; i < 3; ++i) {
    const auto part = bill.share(i, 3);
    ASSERT_TRUE(part);
    all += str(*part) + " ";
    sum = sum.plus(*part).value();
  }
  EXPECT_EQ(all, "-3.34 -3.33 -3.33 ");
  EXPECT_EQ(sum, bill);
  EXPECT_EQ(str(num("0.01").share(1, 3)), "0.00");
  EXPECT_EQ(str(num("-0.01").share(1, 3)), "0.00");
  EXPECT_EQ(str(bill.share(3, 3)), "out_of_range");
  EXPECT_EQ(str(bill.share(0, 0)), "out_of_range");
}

TEST(Decimal, ComparesByValue) {
  EXPECT_EQ(num("2.5"), num("2.500"));
  EXPECT_NE(num("2.5"), num("-2.5"));
  EXPECT_LT(num("-3"), num("-2.5"));
  EXPECT_LT(num("-1"), num("0.00"));
  EXPECT_GT(num(most), num("0.00000000000000000000000000000000000001"));
  EXPECT_LE(num("0"), num("0.0"));
  EXPECT_GE(num("0.3"), num("0.30"));
  const reloco::hash<decimal> h;
  EXPECT_EQ(h(num("2.5")), h(num("2.500")));
  EXPECT_EQ(h(num("100")), h(num("100.0")));
  EXPECT_NE(h(num("2.5")), h(num("25")));
  EXPECT_NE(h(num("2.5")), h(num("-2.5")));
  EXPECT_EQ(str(num("-2.500").normalized()), "-2.5");
  EXPECT_EQ(str(num("100").normalized()), "100");
  EXPECT_EQ(str(num("-2.5").abs()), "2.5");
  EXPECT_EQ(str(-num("0.0")), "0.0");
}

} // namespace
