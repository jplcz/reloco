// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file quaternion.hpp
 * @brief How something is turned in space, without the places where angles fail: quaternions, for `fixed_point`, and
 * with `RELOCO_ENABLE_FLOAT` also for `float` and `double`.
 *
 * @code
 * using quat = reloco::quaternion<reloco::fixed_point<std::int32_t, 24>>;
 * quat q;                                                   // not turned
 * q = q.turned_by(gyro * dt);                               // radians around x, y, z in this step; from a gyroscope
 * auto down = q.unrotate(quat::vector(0, 0, 1));        // what the accelerometer should see
 * auto a = q.to_angles();                                   // roll, pitch, yaw: to show, not to calculate with
 *
 * auto half_way = mix(q, goal, part);
 * auto m = q.to_matrix();                                   // for many vectors
 * @endcode
 *
 * - `a * b` turns by b, then by a. `rotate` goes from the thing's own axes to those of the world, `unrotate` back.
 * - Only quaternions of length 1 are rotations. All that makes one here gives those; products of many drift away:
 *   use `normalized` now and then.
 * - Angles are `angle32` (`cordic.hpp`), exact to about 1e-9, so nothing from `<cmath>` is needed. Roll is around x,
 *   pitch around y, yaw around z, and they are applied in this order.
 * - A `fixed_point` type must hold 2 and the vectors: with 16 bits behind the point, angles are right to about 0.01
 *   degrees.
 */

#include "cordic.hpp"
#include "detail/floating.hpp"
#include "filter.hpp"
#include "fixed_point.hpp"
#include "matrix.hpp"

#include <cstdint>
#include <limits>
#include <type_traits>

namespace reloco {

namespace detail::quaternion {

template <typename T> struct number {
  static_assert(is_float_v<T>, "quaternion: use a fixed_point; or define RELOCO_ENABLE_FLOAT for float and double");
  /** @brief The root of a sum of products. */
  [[nodiscard]] static constexpr T root(T v) noexcept {
    if (!(v > T(0)) || v > std::numeric_limits<T>::max()) {
      return T(0);
    }
    T by = 1;
    for (; v >= T(4); v /= T(4)) {
      by *= T(2);
    }
    for (; v < T(1); v *= T(4)) {
      by /= T(2);
    }
    T r = (v + T(1)) / T(2);
    for (int i = 0; i < 6; ++i) {
      r = (r + v / r) / T(2);
    }
    return r * by;
  }
  [[nodiscard]] static constexpr T from(fixed_point<std::int32_t, 30> v) noexcept {
    return static_cast<T>(v.raw()) / static_cast<T>(1 << 30);
  }
  /** @brief With 29 bits behind the point. */
  [[nodiscard]] static constexpr std::int32_t to_29(T v) noexcept {
#ifdef RELOCO_ENABLE_FLOAT
    return filter::arithmetic<fixed_point<std::int32_t, 29>>::from(static_cast<double>(v)).raw();
#else
    return static_cast<std::int32_t>(v);
#endif
  }
};
template <typename Rep, unsigned FracBits> struct number<fixed_point<Rep, FracBits>> {
  using value = fixed_point<Rep, FracBits>;
  using math = filter::arithmetic<value>;
  static_assert(FracBits + 2 <= sizeof(Rep) * 8 - 1 && FracBits > 0, "quaternion: the fixed_point type must hold 2");
  [[nodiscard]] static constexpr value root(std::int64_t v) noexcept {
    return math::clamp(v <= 0 ? 0 : static_cast<std::int64_t>(isqrt(static_cast<std::uint64_t>(v))));
  }
  [[nodiscard]] static constexpr value from(fixed_point<std::int32_t, 30> v) noexcept {
    const std::int64_t half = std::int64_t{1} << (30U - FracBits) >> 1U;
    return math::clamp(cordic::shift(std::int64_t{v.raw()} + half, 30U - FracBits));
  }
  [[nodiscard]] static constexpr std::int32_t to_29(value v) noexcept {
    return filter::arithmetic<fixed_point<std::int32_t, 29>>::clamp(std::int64_t{v.raw()} *
                                                                    (std::int64_t{1} << (29U - FracBits)))
        .raw();
  }
};

} // namespace detail::quaternion

/** @brief A rotation in space, w + xi + yj + zk; see the file comment. */
template <typename T> class quaternion {
  using math = detail::filter::arithmetic<T>;
  using number = detail::quaternion::number<T>;

public:
  using vector = column<T, 3>;
  /** @brief The turn around x, then y, then z. */
  struct angles {
    angle32 roll;
    angle32 pitch; ///< From -90 to 90 degrees.
    angle32 yaw;
  };

  /** @brief No turn. */
  constexpr quaternion() noexcept : w_(math::whole(1)) {}
  /** @brief As it is, of any length. */
  constexpr quaternion(T w, T x, T y, T z) noexcept : w_(w), x_(x), y_(y), z_(z) {}

  /** @brief A turn by @p angle around @p axis, against the clock when it points at you. No turn if the axis is 0. */
  [[nodiscard]] static constexpr quaternion around(const vector &axis, angle32 angle) noexcept {
    const T length = number::root(dot(axis[0], axis[0], axis[1], axis[1], axis[2], axis[2]));
    if (!(length > T{})) {
      return quaternion();
    }
    const auto p = sin_cos(half(angle));
    const T s = number::from(p.sin);
    const auto part = [s, length](T v) noexcept { return times(detail::matrix::divide(v, length), s); };
    return quaternion(number::from(p.cos), part(axis[0]), part(axis[1]), part(axis[2])).normalized();
  }
  [[nodiscard]] static constexpr quaternion from_angles(const angles &a) noexcept {
    const T zero{};
    const auto turn = [](angle32 angle) noexcept {
      const auto p = sin_cos(half(angle));
      return column<T, 2>(number::from(p.cos), number::from(p.sin));
    };
    const auto x = turn(a.roll);
    const auto y = turn(a.pitch);
    const auto z = turn(a.yaw);
    return (quaternion(z[0], zero, zero, z[1]) * quaternion(y[0], zero, y[1], zero) *
            quaternion(x[0], x[1], zero, zero))
        .normalized();
  }

  [[nodiscard]] constexpr T w() const noexcept { return w_; }
  [[nodiscard]] constexpr T x() const noexcept { return x_; }
  [[nodiscard]] constexpr T y() const noexcept { return y_; }
  [[nodiscard]] constexpr T z() const noexcept { return z_; }

  [[nodiscard]] constexpr T length() const noexcept {
    return number::root(math::add(dot(w_, w_, x_, x_, y_, y_), math::product(z_, z_)));
  }
  /** @brief With length 1. No turn if the length is 0. */
  [[nodiscard]] constexpr quaternion normalized() const noexcept {
    const T n = length();
    if (!(n > T{})) {
      return quaternion();
    }
    return quaternion(detail::matrix::divide(w_, n), detail::matrix::divide(x_, n), detail::matrix::divide(y_, n),
                      detail::matrix::divide(z_, n));
  }
  /** @brief The turn back. */
  [[nodiscard]] constexpr quaternion conjugate() const noexcept {
    return quaternion(w_, minus(x_), minus(y_), minus(z_));
  }

  /** @brief First @p b, then @p a. */
  friend constexpr quaternion operator*(const quaternion &a, const quaternion &b) noexcept {
    const auto sum = [](typename math::sum s, T p, T q) noexcept {
      return math::round(math::add(s, math::product(p, q)));
    };
    return quaternion(sum(dot(a.w_, b.w_, minus(a.x_), b.x_, minus(a.y_), b.y_), minus(a.z_), b.z_),
                      sum(dot(a.w_, b.x_, a.x_, b.w_, a.y_, b.z_), minus(a.z_), b.y_),
                      sum(dot(a.w_, b.y_, minus(a.x_), b.z_, a.y_, b.w_), a.z_, b.x_),
                      sum(dot(a.w_, b.z_, a.x_, b.y_, minus(a.y_), b.x_), a.z_, b.w_));
  }
  friend constexpr bool operator==(const quaternion &a, const quaternion &b) noexcept {
    return column<T, 4>(a.w_, a.x_, a.y_, a.z_) == column<T, 4>(b.w_, b.x_, b.y_, b.z_);
  }
  friend constexpr bool operator!=(const quaternion &a, const quaternion &b) noexcept { return !(a == b); }

  /** @brief @p v, turned. */
  [[nodiscard]] constexpr vector rotate(const vector &v) const noexcept { return turn(v, x_, y_, z_); }
  /** @brief @p v, turned back. */
  [[nodiscard]] constexpr vector unrotate(const vector &v) const noexcept {
    return turn(v, minus(x_), minus(y_), minus(z_));
  }

  /**
   * @brief Turned further by @p step: radians around its own three axes at once, as a gyroscope gives them after
   * multiplication with the time since the last. For steps up to about one radian; the result has length 1.
   */
  [[nodiscard]] constexpr quaternion turned_by(const vector &step) const noexcept {
    const T half = math::ratio(1, 2);
    const vector h(times(step[0], half), times(step[1], half), times(step[2], half));
    const T square = math::round(dot(h[0], h[0], h[1], h[1], h[2], h[2]));
    // cos = 1 - s/2 + s^2/24, and sin / length = 1 - s/6 + s^2/120
    const T one = math::whole(1);
    const T c = math::minus(one, times(square, math::minus(half, times(square, math::ratio(1, 24)))));
    const T s = math::minus(one, times(square, math::minus(math::ratio(1, 6), times(square, math::ratio(1, 120)))));
    return (*this * quaternion(c, times(h[0], s), times(h[1], s), times(h[2], s))).normalized();
  }

  /** @brief The matrix with `m * v == rotate(v)`. */
  [[nodiscard]] constexpr matrix<T, 3, 3> to_matrix() const noexcept {
    const T one = math::whole(1);
    const T zero{};
    const vector x = rotate(vector(one, zero, zero));
    const vector y = rotate(vector(zero, one, zero));
    const vector z = rotate(vector(zero, zero, one));
    return matrix<T, 3, 3>(x[0], y[0], z[0], x[1], y[1], z[1], x[2], y[2], z[2]);
  }
  /** @brief The turn as three angles. If the pitch is 90 degrees up or down, only the sum of the others counts. */
  [[nodiscard]] constexpr angles to_angles() const noexcept {
    const T one = math::whole(1);
    const T zero{};
    // The last row and the first column of the matrix.
    const vector down = unrotate(vector(zero, zero, one));
    const vector ahead = rotate(vector(one, zero, zero));
    const auto level = to_polar(number::to_29(down[2]), number::to_29(down[1]));
    const auto long_ways = to_polar(number::to_29(ahead[0]), number::to_29(ahead[1]));
    angles out;
    out.roll = level.angle;
    out.pitch = to_polar(static_cast<std::int32_t>(level.length > max_29 ? max_29 : level.length),
                         number::to_29(minus(down[0])))
                    .angle;
    out.yaw = long_ways.angle;
    return out;
  }
  /** @brief How far it turns, whatever the axis: 0 to 180 degrees. `(a.conjugate() * b).angle()` is between two. */
  [[nodiscard]] constexpr angle32 angle() const noexcept {
    const T n = number::root(dot(x_, x_, y_, y_, z_, z_));
    const angle32 h = to_polar(number::to_29(w_ < T{} ? minus(w_) : w_), number::to_29(n)).angle;
    return h + h;
  }

  /** @brief Between two turns, along the shorter way: @p a for 0, @p b for 1. The speed is not quite even; it is off by
   * less than 1 degree if they are less than 45 apart. */
  [[nodiscard]] friend constexpr quaternion mix(const quaternion &a, const quaternion &b, T t) noexcept {
    const T same = math::round(math::add(dot(a.w_, b.w_, a.x_, b.x_, a.y_, b.y_), math::product(a.z_, b.z_)));
    const bool other = same < T{}; // b and -b are the same turn
    const T rest = math::minus(math::whole(1), t);
    const auto part = [&](T p, T q) noexcept {
      return math::round(math::add(math::product(p, rest), math::product(other ? minus(q) : q, t)));
    };
    return quaternion(part(a.w_, b.w_), part(a.x_, b.x_), part(a.y_, b.y_), part(a.z_, b.z_)).normalized();
  }

private:
  static constexpr std::uint32_t max_29 = 0x7FFFFFFFU;

  [[nodiscard]] static constexpr T minus(T v) noexcept { return math::minus(T{}, v); }
  [[nodiscard]] static constexpr T times(T a, T b) noexcept { return math::round(math::product(a, b)); }
  [[nodiscard]] static constexpr typename math::sum dot(T a, T b, T c, T d, T e, T f) noexcept {
    return math::add(math::add(math::product(a, b), math::product(c, d)), math::product(e, f));
  }
  /** @brief Half of it, on the shorter way round. */
  [[nodiscard]] static constexpr angle32 half(angle32 a) noexcept {
    const std::uint32_t sign = a.raw() & 0x80000000U;
    return angle32::from_raw(a.raw() >> 1U | sign);
  }
  [[nodiscard]] constexpr vector turn(const vector &v, T x, T y, T z) const noexcept {
    // t = 2 (u x v); v + w t + u x t
    const auto cross = [](T a, T b, T c, T d) noexcept { return math::add(math::product(a, b), -math::product(c, d)); };
    const auto twice = [](typename math::sum s) noexcept { return math::round(math::add(s, s)); };
    const vector t(twice(cross(y, v[2], z, v[1])), twice(cross(z, v[0], x, v[2])), twice(cross(x, v[1], y, v[0])));
    const auto out = [this](T first, T own, typename math::sum rest) noexcept {
      return math::round(math::add(math::add(math::of(first), math::product(w_, own)), rest));
    };
    return vector(out(v[0], t[0], cross(y, t[2], z, t[1])), out(v[1], t[1], cross(z, t[0], x, t[2])),
                  out(v[2], t[2], cross(x, t[1], y, t[0])));
  }

  T w_;
  T x_{};
  T y_{};
  T z_{};
};

} // namespace reloco
