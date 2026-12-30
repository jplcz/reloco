// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/fixed_point.hpp>
#include <reloco/quaternion.hpp>

#include <cmath>
#include <cstdint>
#include <random>

namespace {

using reloco::angle32;
using reloco::column;
using q16 = reloco::fixed_point<std::int32_t, 16>;
using q24 = reloco::fixed_point<std::int32_t, 24>;

#ifdef RELOCO_ENABLE_FLOAT
double real(double v) { return v; }
double real(float v) { return static_cast<double>(v); }
#endif
template <unsigned F> double real(reloco::fixed_point<std::int32_t, F> v) {
  return static_cast<double>(v.raw()) / static_cast<double>(1 << F);
}
/** @p v for a filter's design: the tests may use floating point, the library does not. */
constexpr reloco::design_number design(double v) {
  return reloco::design_number::from_raw(static_cast<std::int64_t>(v * 4294967296.0 + (v < 0 ? -0.5 : 0.5)));
}
template <typename T> T make(double v) { return reloco::detail::filter::arithmetic<T>::from(design(v)); }
template <typename T> column<T, 3> vec(double x, double y, double z) {
  return column<T, 3>(make<T>(x), make<T>(y), make<T>(z));
}
template <typename T> void near(const column<T, 3> &a, double x, double y, double z, double off) {
  EXPECT_NEAR(real(a[0]), x, off);
  EXPECT_NEAR(real(a[1]), y, off);
  EXPECT_NEAR(real(a[2]), z, off);
}
template <typename T> void near(const column<T, 3> &a, const column<T, 3> &b, double off) {
  near(a, real(b[0]), real(b[1]), real(b[2]), off);
}

template <typename T> class Quaternion : public testing::Test {
public:
  static double off() { return std::is_same_v<T, double> ? 1e-8 : std::is_same_v<T, q16> ? 3e-4 : 3e-6; }
};
#ifdef RELOCO_ENABLE_FLOAT
using types = testing::Types<float, double, q16, q24>;
#else
using types = testing::Types<q16, q24>;
#endif
TYPED_TEST_SUITE(Quaternion, types, );

TYPED_TEST(Quaternion, Turns) {
  using T = TypeParam;
  using quat = reloco::quaternion<T>;
  const double off = this->off();
  const auto z = quat::around(vec<T>(0, 0, 3), angle32::from_degrees(90));
  near(z.rotate(vec<T>(1, 2, 3)), -2, 1, 3, 4 * off);
  near(z.unrotate(vec<T>(1, 2, 3)), 2, -1, 3, 4 * off);
  const auto x = quat::around(vec<T>(1, 0, 0), angle32::from_degrees(-90));
  near((x * z).rotate(vec<T>(1, 0, 0)), 0, 0, -1, off); // first z, then x
  near((z * x).rotate(vec<T>(1, 0, 0)), 0, 1, 0, off);
  near(quat().rotate(vec<T>(1, 2, 3)), 1, 2, 3, off);
  EXPECT_TRUE(quat::around(vec<T>(0, 0, 0), angle32::from_degrees(90)) == quat());
  EXPECT_TRUE(quat(T{}, T{}, T{}, T{}).normalized() == quat());
  EXPECT_NEAR(z.angle().degrees(1000), 90'000, 1 + off * 1e5);
  EXPECT_NEAR(x.angle().degrees(1000), 90'000, 1 + off * 1e5);
}

TYPED_TEST(Quaternion, Random) {
  using T = TypeParam;
  using quat = reloco::quaternion<T>;
  const double off = 4 * this->off();
  std::mt19937 random(8);
  std::uniform_int_distribution<int> any(-1000, 1000);
  for (int i = 0; i < 2000; ++i) {
    const auto roll = angle32::from_degrees(any(random) * 179, 1000);
    const auto pitch = angle32::from_degrees(any(random) * 85, 1000);
    const auto yaw = angle32::from_degrees(any(random) * 179, 1000);
    const auto q = quat::from_angles({roll, pitch, yaw});
    EXPECT_NEAR(real(q.length()), 1, off);
    const auto v = vec<T>(any(random) / 1000.0, any(random) / 1000.0, any(random) / 1000.0);
    near(q.unrotate(q.rotate(v)), v, off);
    near(q.conjugate().rotate(v), q.unrotate(v), off);
    near(q.to_matrix() * v, q.rotate(v), off);

    // The three turns, one after the other.
    const auto x = quat::around(vec<T>(1, 0, 0), roll);
    const auto y = quat::around(vec<T>(0, 1, 0), pitch);
    const auto z = quat::around(vec<T>(0, 0, 1), yaw);
    near(z.rotate(y.rotate(x.rotate(v))), q.rotate(v), off);
    // Near 90 degrees of pitch, the others are less certain.
    const double scale = off * 57.3 * 1000 * 12 + 1;
    const auto a = q.to_angles();
    EXPECT_NEAR((a.roll - roll).degrees(1000), 0, scale);
    EXPECT_NEAR((a.pitch - pitch).degrees(1000), 0, scale);
    EXPECT_NEAR((a.yaw - yaw).degrees(1000), 0, scale);
  }
}

TYPED_TEST(Quaternion, Gyroscope) {
  using T = TypeParam;
  using quat = reloco::quaternion<T>;
  // One step is the same turn as `around`, and a thousand small ones are, too.
  const auto step = vec<T>(0.3, -0.5, 0.4);
  const double length = std::sqrt(0.5);
  const auto whole =
      quat::around(step, angle32::from_degrees(static_cast<int>(length * 180e6 / 3.14159265358979), 1'000'000));
  const auto v = vec<T>(0.2, 0.7, -0.4);
  near(quat().turned_by(step).rotate(v), whole.rotate(v), 4 * this->off() + 1e-6);
  if (!std::is_same_v<T, q16>) { // a thousandth is too little for that
    quat q;
    for (int i = 0; i < 1000; ++i) {
      q = q.turned_by(vec<T>(0.0003, -0.0005, 0.0004));
    }
    near(q.rotate(v), whole.rotate(v), std::is_same_v<T, double> ? 1e-7 : 1e-4);
  }
}

TYPED_TEST(Quaternion, Mix) {
  using T = TypeParam;
  using quat = reloco::quaternion<T>;
  const auto a = quat::around(vec<T>(0, 1, 0), angle32::from_degrees(10));
  const auto b = quat::around(vec<T>(0, 1, 0), angle32::from_degrees(50));
  const auto other = quat(make<T>(-real(b.w())), make<T>(-real(b.x())), make<T>(-real(b.y())), make<T>(-real(b.z())));
  const double off = this->off() * 2e5 + 2;
  EXPECT_NEAR(mix(a, b, make<T>(0.5)).angle().degrees(1000), 30'000, off);
  EXPECT_NEAR(mix(a, other, make<T>(0.5)).angle().degrees(1000), 30'000, off);
  EXPECT_NEAR(mix(a, b, make<T>(0)).angle().degrees(1000), 10'000, off);
  EXPECT_NEAR(mix(a, b, make<T>(1)).angle().degrees(1000), 50'000, off);
  EXPECT_NEAR(mix(a, b, make<T>(0.25)).angle().degrees(1000), 20'000, 1000);
}

TEST(QuaternionLimits, StraightUpAndTheCompiler) {
  using quat = reloco::quaternion<q24>;
  const auto up = quat::from_angles({angle32(), angle32::from_degrees(90), angle32()}).to_angles();
  EXPECT_NEAR(up.pitch.degrees(1000), 90'000, 100); // the sine is flat there
  constexpr auto q = quat::around(quat::vector(0, 0, 1), angle32::from_degrees(90));
  static_assert(q.rotate(quat::vector(1, 0, 0))[1] > q24::from_ratio(99'999, 100'000));
#ifdef RELOCO_ENABLE_FLOAT
  using large = reloco::quaternion<double>;
  EXPECT_NEAR(large::from_angles({angle32(), angle32::from_degrees(90), angle32()}).to_angles().pitch.degrees(1000),
              90'000, 1);
  EXPECT_NEAR(large(1e-150, 0, 0, 1e-150).normalized().z(), std::sqrt(0.5), 1e-12);
#endif
}

} // namespace
