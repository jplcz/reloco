// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <reloco/array.hpp>
#include <reloco/kalman.hpp>
#include <reloco/matrix.hpp>
#include <reloco/random.hpp>

#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>

namespace {

using reloco::column;
using reloco::error;
using reloco::kalman;
using reloco::matrix;
using q16 = reloco::fixed_point<std::int32_t, 16>;

#ifdef RELOCO_ENABLE_FLOAT
double number(double v) { return v; }
double number(float v) { return static_cast<double>(v); }
#endif
template <unsigned F> double number(reloco::fixed_point<std::int32_t, F> v) {
  return static_cast<double>(v.raw()) / static_cast<double>(1 << F);
}
/** @p v for a filter's design: the tests may use floating point, the library does not. */
constexpr reloco::design_number design(double v) {
  return reloco::design_number::from_raw(static_cast<std::int64_t>(v * 4294967296.0 + (v < 0 ? -0.5 : 0.5)));
}
template <typename T> T make(double v) { return reloco::detail::filter::arithmetic<T>::from(design(v)); }

constexpr matrix<q16, 2, 3> wide(1, 2, 3, 4, 5, 6);
static_assert(wide(1, 0).to_int() == 4 && wide.transposed()(0, 1).to_int() == 4 && wide.row(1)[2].to_int() == 6);
static_assert((wide * wide.transposed())(0, 1).to_int() == 32);
constexpr matrix<q16, 2, 2> quarter(q16::from_ratio(1, 4), 0, 0, q16::from_ratio(1, 4));
static_assert((quarter * quarter)(1, 1).raw() == 4096);
#ifdef RELOCO_ENABLE_FLOAT
static_assert(matrix<q16, 2, 2>(0.25, 0, 0, 0.25) == quarter);
#endif
static_assert(matrix<q16, 1, 2>(40'000, -70'000'000'000)[0].raw() == std::numeric_limits<std::int32_t>::max());

template <typename T> class Matrix : public ::testing::Test {};
using q20 = reloco::fixed_point<std::int32_t, 20>;
#ifdef RELOCO_ENABLE_FLOAT
using numbers = ::testing::Types<float, double, q16, q20>;
#else
using numbers = ::testing::Types<q16, q20>;
#endif
TYPED_TEST_SUITE(Matrix, numbers, );

TYPED_TEST(Matrix, Arithmetic) {
  using T = TypeParam;
  const matrix<T, 2, 2> a(1, 2, 3, 4);
  const auto one = matrix<T, 2, 2>::identity();
  EXPECT_EQ(a * one, a);
  EXPECT_EQ(a + a, a * make<T>(2));
  EXPECT_EQ(a - a, (matrix<T, 2, 2>()));
  EXPECT_NE(a, a.transposed());
  EXPECT_EQ((matrix<T, 2, 2>::diagonal(column<T, 2>(1, 1))), one);
  EXPECT_EQ(a.elements()[2], make<T>(3));
}

TYPED_TEST(Matrix, Solves) {
  using T = TypeParam;
  const matrix<T, 3, 3> a(0, 2, 1, 1, 0, 3, 4, 1, 0); // needs its rows exchanged
  const column<T, 3> x(make<T>(1.5), -2, make<T>(0.5));
  const auto got = reloco::solve(a, a * x);
  ASSERT_TRUE(got);
  for (std::size_t i = 0; i < 3; ++i) {
    EXPECT_NEAR(number((*got)[i]), number(x[i]), 1e-3);
  }
  const auto back = reloco::inverse(a);
  ASSERT_TRUE(back);
  const auto one = a * *back;
  for (std::size_t r = 0; r < 3; ++r) {
    for (std::size_t c = 0; c < 3; ++c) {
      EXPECT_NEAR(number(one(r, c)), r == c ? 1 : 0, 1e-3);
    }
  }
  EXPECT_EQ(reloco::solve(matrix<T, 2, 2>(1, 2, 2, 4), column<T, 2>(1, 1)).error(), error::out_of_range);
}

TEST(MatrixFixedPoint, StopsAtTheEnds) {
  const matrix<q16, 1, 1> big(30000);
  EXPECT_EQ((big + big)[0].raw(), std::numeric_limits<std::int32_t>::max());
  EXPECT_EQ((big * big)[0].raw(), std::numeric_limits<std::int32_t>::max());
  EXPECT_EQ((big * matrix<q16, 1, 1>(-30000))[0].raw(), std::numeric_limits<std::int32_t>::min());
  EXPECT_NEAR(number(reloco::detail::matrix::divide(make<q16>(-1), make<q16>(3))), -1.0 / 3, 1e-5);
  EXPECT_EQ(reloco::detail::matrix::divide(make<q16>(30000), make<q16>(0.001)).raw(),
            std::numeric_limits<std::int32_t>::max());
}
#ifdef RELOCO_ENABLE_FLOAT
TEST(MatrixFloat, NotANumberHasNoSolution) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  EXPECT_FALSE(reloco::solve(matrix<double, 1, 1>(nan), column<double, 1>(1)));
}
#endif

// The textbook's form, with the inverse of a matrix and more precise numbers, to compare with.
struct reference {
  using square = reloco::array<double, 4>; // row by row
  reloco::array<double, 2> x{};
  square p{{10, 0, 0, 10}};
  static square times(const square &a, const square &b) {
    return square{
        {a[0] * b[0] + a[1] * b[2], a[0] * b[1] + a[1] * b[3], a[2] * b[0] + a[3] * b[2], a[2] * b[1] + a[3] * b[3]}};
  }
  void predict(double step, double q0, double q1) {
    x[0] += step * x[1];
    p = times(times(square{{1, step, 0, 1}}, p), square{{1, 0, step, 1}});
    p[0] += q0;
    p[3] += q1;
  }
  void correct(double z0, double z1, double r0, double r1) { // of both, as they are
    const square s{{p[0] + r0, p[1], p[2], p[3] + r1}};
    const double d = s[0] * s[3] - s[1] * s[2];
    const square k = times(p, square{{s[3] / d, -s[1] / d, -s[2] / d, s[0] / d}});
    const double d0 = z0 - x[0];
    const double d1 = z1 - x[1];
    x[0] += k[0] * d0 + k[1] * d1;
    x[1] += k[2] * d0 + k[3] * d1;
    const square less = times(k, p);
    for (std::size_t i = 0; i < 4; ++i) {
      p[i] -= less[i];
    }
  }
};

TYPED_TEST(Matrix, KalmanIsTheTextbooks) {
  using T = TypeParam;
  const double precise = std::is_same_v<T, q16> ? 0.02 : 1e-3;
  kalman<T, 2> f(column<T, 2>(0, 0), matrix<T, 2, 2>::diagonal(make<T>(10)));
  reference ref;
  reloco::splitmix64 random(7);
  auto noise = [&random]() { return static_cast<double>(reloco::uniform_below(random, 2001)) / 1000.0 - 1.0; };
  for (int i = 1; i <= 300; ++i) {
    f.predict(matrix<T, 2, 2>(1, make<T>(0.1), 0, 1), matrix<T, 2, 2>(make<T>(0.001), 0, 0, make<T>(0.01)));
    ref.predict(0.1, 0.001, 0.01);
    const double position = 0.2 * i + noise();
    const double speed = 2 + noise();
    ASSERT_TRUE(f.correct(matrix<T, 2, 2>::identity(), column<T, 2>(make<T>(position), make<T>(speed)),
                          column<T, 2>(make<T>(0.5), 2)));
    ref.correct(position, speed, 0.5, 2);
    for (std::size_t k = 0; k < 2; ++k) {
      ASSERT_NEAR(number(f.state()[k]), ref.x[k], precise * 5) << i;
      ASSERT_NEAR(number(f.uncertainty()(k, k)), ref.p[3 * k], precise) << i;
    }
    ASSERT_EQ(f.uncertainty()(0, 1), f.uncertainty()(1, 0));
  }
  EXPECT_NEAR(number(f.state()[0]), 60, 0.6);
  EXPECT_NEAR(number(f.state()[1]), 2, 0.5);

  const matrix<T, 1, 2> sees(1, 0);
  EXPECT_LT(number(f.surprise(sees, f.state()[0], make<T>(0.5))), 0.01);
  EXPECT_GT(number(f.surprise(sees, make<T>(75), make<T>(0.5))), 100);
}

TYPED_TEST(Matrix, KalmanEdges) {
  using T = TypeParam;
  kalman<T, 1> f(column<T, 1>(1), matrix<T, 1, 1>(0)); // quite sure
  const matrix<T, 1, 1> sees(1);
  EXPECT_EQ(f.correct(sees, make<T>(5), make<T>(0)).error(), error::invalid_argument);
  EXPECT_EQ(f.state()[0], make<T>(1));
  EXPECT_TRUE(f.correct(sees, make<T>(5), make<T>(1))); // and does not believe it
  EXPECT_EQ(f.state()[0], make<T>(1));
  f.predict(sees, sees, column<T, 1>(2)); // pushed
  EXPECT_EQ(f.state()[0], make<T>(3));
  f.predict_to(column<T, 1>(10), sees, sees);
  EXPECT_NEAR(number(f.uncertainty()(0, 0)), 2, 1e-4);
  EXPECT_TRUE(f.correct_by(sees, make<T>(4), make<T>(2)));
  EXPECT_NEAR(number(f.state()[0]), 12, 1e-3);
}

} // namespace
