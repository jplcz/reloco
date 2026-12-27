// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/filter.hpp>

#include <cmath>
#include <cstdint>

namespace filter_tests {

using q16 = reloco::fixed_point<std::int32_t, 16>;

double number(double v) { return v; }
double number(float v) { return static_cast<double>(v); }
template <typename Rep, unsigned F> double number(reloco::fixed_point<Rep, F> v) {
  return static_cast<double>(v.raw()) / static_cast<double>(std::int64_t{1} << F);
}
template <typename T> T value(double v) { return reloco::detail::filter::arithmetic<T>::from(v); }

/** How much of a wave of @p frequency gets through: from the power, as the samples may miss the peaks. */
template <typename T, typename Filter> double gain(Filter filter, double frequency) {
  double power = 0;
  for (int i = 0; i < 4000; ++i) {
    const double y = number(filter(value<T>(std::sin(2 * std::acos(-1.0) * frequency * i))));
    power += i >= 2000 ? y * y : 0;
  }
  return std::sqrt(power / 1000);
}

TEST(Filter, DesignIsExactEnough) {
  for (double x = -20; x < 20; x += 0.37) {
    EXPECT_NEAR(reloco::detail::filter::sine(x), std::sin(x), 1e-12);
    EXPECT_NEAR(reloco::detail::filter::cosine(x), std::cos(x), 1e-12);
  }
  constexpr auto c = reloco::biquad_lowpass<double>(0.05); // compared with scipy.signal.butter(2, 0.1)
  EXPECT_NEAR(c.b0, 0.02008337, 1e-8);
  EXPECT_NEAR(c.b1, 0.04016673, 1e-8);
  EXPECT_NEAR(c.a1, -1.56101808, 1e-8);
  EXPECT_NEAR(c.a2, 0.64135154, 1e-8);
}

template <typename T> class FilterOf : public ::testing::Test {};
using kinds = ::testing::Types<float, double, q16, reloco::fixed_point<std::int32_t, 24>>;
TYPED_TEST_SUITE(FilterOf, kinds, );

TYPED_TEST(FilterOf, Biquads) {
  using T = TypeParam;
  constexpr auto low = reloco::biquad_lowpass<T>(0.05);
  EXPECT_NEAR(gain<T>(reloco::biquad<T>(low), 0.002), 1.0, 0.01);
  EXPECT_NEAR(gain<T>(reloco::biquad<T>(low), 0.05), 0.7071, 0.01);
  EXPECT_LT(gain<T>(reloco::biquad<T>(low), 0.4), 0.01);
  constexpr auto high = reloco::biquad_highpass<T>(0.05);
  EXPECT_LT(gain<T>(reloco::biquad<T>(high), 0.002), 0.01);
  EXPECT_NEAR(gain<T>(reloco::biquad<T>(high), 0.4), 1.0, 0.02);
  constexpr auto band = reloco::biquad_bandpass<T>(0.1, 5);
  EXPECT_NEAR(gain<T>(reloco::biquad<T>(band), 0.1), 1.0, 0.01);
  EXPECT_LT(gain<T>(reloco::biquad<T>(band), 0.01), 0.05);
  constexpr auto notch = reloco::biquad_notch<T>(0.05, 2);
  EXPECT_LT(gain<T>(reloco::biquad<T>(notch), 0.05), 0.01);
  EXPECT_NEAR(gain<T>(reloco::biquad<T>(notch), 0.005), 1.0, 0.02);

  reloco::biquad<T> f(low);
  f.settle(value<T>(3), value<T>(3));
  EXPECT_NEAR(number(f(value<T>(3))), 3.0, 1e-3); // no jump
}

TYPED_TEST(FilterOf, Fir) {
  using T = TypeParam;
  reloco::fir<T, 3> f({value<T>(0.5), value<T>(0.25), value<T>(-1)});
  EXPECT_NEAR(number(f(value<T>(1))), 0.5, 1e-4);
  EXPECT_NEAR(number(f(value<T>(0))), 0.25, 1e-4);
  EXPECT_NEAR(number(f(value<T>(0))), -1.0, 1e-4);
  EXPECT_NEAR(number(f(value<T>(0))), 0.0, 1e-4);
  constexpr auto low = reloco::fir_lowpass<T, 41>(0.1);
  EXPECT_NEAR(gain<T>(reloco::fir<T, 41>(low), 0.01), 1.0, 0.01);
  EXPECT_LT(gain<T>(reloco::fir<T, 41>(low), 0.2), 0.01);
}

TYPED_TEST(FilterOf, Averages) {
  using T = TypeParam;
  reloco::moving_average<T, 3> a;
  EXPECT_NEAR(number(a.value()), 0, 1e-9);
  EXPECT_NEAR(number(a(value<T>(3))), 3, 1e-3);
  EXPECT_NEAR(number(a(value<T>(5))), 4, 1e-3);
  EXPECT_NEAR(number(a(value<T>(-2))), 2, 1e-3);
  EXPECT_NEAR(number(a(value<T>(-3))), 0, 1e-3); // the first one is gone
  reloco::exponential_average<T> e(value<T>(0.001));
  EXPECT_NEAR(number(e(value<T>(10))), 10, 1e-3);
  for (int i = 0; i < 20000; ++i) {
    (void)e(value<T>(0));
  }
  EXPECT_NEAR(number(e.value()), 0, 0.01); // it arrives, small as the part is
}

/** Something that warms up with the power it gets, and cools down by itself. */
template <typename T> double control(double seconds, double wanted, double &peak, double low = 0, double high = 100) {
  constexpr auto gains = reloco::pid_gains_for<T>(4.0, 1.0, 0.5, 0.05);
  reloco::pid<T> c(gains, value<T>(low), value<T>(high));
  double temperature = 20;
  for (double t = 0; t < seconds; t += 0.05) {
    const double power = number(c(value<T>(wanted), value<T>(temperature)));
    EXPECT_GE(power, low);
    EXPECT_LE(power, high);
    temperature += 0.05 * (power * 0.5 - (temperature - 20) * 0.2);
    peak = std::fmax(peak, temperature);
  }
  return temperature;
}
TYPED_TEST(FilterOf, Pid) {
  double peak = 0;
  EXPECT_NEAR(control<TypeParam>(60, 80, peak), 80, 0.2);
  EXPECT_LT(peak, 90) << "it winds up while the output is at its limit";
}

TEST(Filter, PidDetails) {
  reloco::pid<double> c({1, 1, 1}, -10, 10);
  EXPECT_DOUBLE_EQ(c(1, 0), 2);    // 1 + 1, and no derivative yet
  EXPECT_DOUBLE_EQ(c(1, 1), 0);    // 0 + 1 - 1
  EXPECT_DOUBLE_EQ(c(5, 1), 9);    // a new wish: 4 + 5, and nothing of the derivative
  EXPECT_DOUBLE_EQ(c(100, 1), 10); // at the limit
  EXPECT_DOUBLE_EQ(c(100, 1), 10);
  EXPECT_DOUBLE_EQ(c(0, 1), 3); // and back at once: -1 + 4
  c.reset(7);
  EXPECT_DOUBLE_EQ(c(1, 1), 7);    // no jump after control by hand
  EXPECT_DOUBLE_EQ(c(1, 1, 2), 9); // forward
}

TEST(Filter, StopsAtTheLargest) {
  using q8 = reloco::fixed_point<std::int16_t, 8>;
  reloco::fir<q8, 2> f({value<q8>(100), value<q8>(100)});
  EXPECT_EQ(f(value<q8>(100)).raw(), 32767);
  EXPECT_EQ(f(value<q8>(-127)).raw(), -32768);

  reloco::moving_average<std::int32_t, 4> a;
  for (int i = 0; i < 9; ++i) {
    EXPECT_EQ(a(2147483647), 2147483647);
  }
  EXPECT_EQ(a(-2147483647 - 1), 1073741823);
  reloco::pid<q16> p({value<q16>(30000), value<q16>(30000), value<q16>(30000)}, value<q16>(-5), value<q16>(5));
  EXPECT_NEAR(number(p(value<q16>(30000), value<q16>(-30000))), 5, 1e-9);
  EXPECT_NEAR(number(p(value<q16>(-30000), value<q16>(30000))), -5, 1e-9);
}

} // namespace filter_tests
