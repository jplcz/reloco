// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <reloco/kalman.hpp>
#include <reloco/matrix.hpp>
#include <reloco/random.hpp>

#include <cstdint>
#include <gtest/gtest.h>
#include <limits>

namespace {

using reloco::column;
using reloco::error;
using reloco::kalman;
using reloco::matrix;
using q16 = reloco::fixed_point<std::int32_t, 16>;

double number(double v) { return v; }
double number(float v) { return static_cast<double>(v); }
double number(q16 v) { return static_cast<double>(v.raw()) / 65536.0; }
template <typename T> T make(double v) { return reloco::detail::filter::arithmetic<T>::from(v); }

constexpr matrix<double, 2, 3> wide(1, 2, 3, 4, 5, 6);
constexpr int whole(double v) { return static_cast<int>(v); }
static_assert(whole(wide(1, 0)) == 4 && whole(wide.transposed()(0, 1)) == 4 && whole(wide.row(1)[2]) == 6);
static_assert(whole((wide * wide.transposed())(0, 1)) == 32);
constexpr matrix<q16, 2, 2> quarter(0.25, 0, 0, 0.25);
static_assert((quarter * quarter)(1, 1).raw() == 4096);

template <typename T> class Matrix : public ::testing::Test {};
using numbers = ::testing::Types<float, double, q16>;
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
  const column<T, 3> x(1.5, -2, 0.5);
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
TEST(MatrixFloat, NotANumberHasNoSolution) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  EXPECT_FALSE(reloco::solve(matrix<double, 1, 1>(nan), column<double, 1>(1)));
}

// The textbook's form, with the inverse of a matrix, to compare with.
struct reference {
  column<double, 2> x;
  matrix<double, 2, 2> p;
  void predict(const matrix<double, 2, 2> &f, const matrix<double, 2, 2> &q) {
    x = f * x;
    p = f * p * f.transposed() + q;
  }
  void correct(const matrix<double, 2, 2> &h, const column<double, 2> &z, const matrix<double, 2, 2> &r) {
    const auto s = reloco::inverse(h * p * h.transposed() + r);
    ASSERT_TRUE(s);
    const auto k = p * h.transposed() * *s;
    x += k * (z - h * x);
    p -= k * h * p;
  }
};

TYPED_TEST(Matrix, KalmanIsTheTextbooks) {
  using T = TypeParam;
  const double precise = std::is_same_v<T, q16> ? 0.02 : 1e-3;
  kalman<T, 2> f(column<T, 2>(0, 0), matrix<T, 2, 2>::diagonal(make<T>(10)));
  reference ref{column<double, 2>(0, 0), matrix<double, 2, 2>::diagonal(10.0)};
  reloco::splitmix64 random(7);
  auto noise = [&random]() { return static_cast<double>(reloco::uniform_below(random, 2001)) / 1000.0 - 1.0; };
  for (int i = 1; i <= 300; ++i) {
    f.predict(matrix<T, 2, 2>(1, 0.1, 0, 1), matrix<T, 2, 2>(0.001, 0, 0, 0.01));
    ref.predict(matrix<double, 2, 2>(1, 0.1, 0, 1), matrix<double, 2, 2>(0.001, 0, 0, 0.01));
    const double position = 0.2 * i + noise();
    const double speed = 2 + noise();
    ASSERT_TRUE(f.correct(matrix<T, 2, 2>::identity(), column<T, 2>(position, speed), column<T, 2>(0.5, 2)));
    ref.correct(matrix<double, 2, 2>::identity(), column<double, 2>(position, speed),
                matrix<double, 2, 2>(0.5, 0, 0, 2));
    for (std::size_t k = 0; k < 2; ++k) {
      ASSERT_NEAR(number(f.state()[k]), ref.x[k], precise * 5) << i;
      ASSERT_NEAR(number(f.uncertainty()(k, k)), ref.p(k, k), precise) << i;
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
