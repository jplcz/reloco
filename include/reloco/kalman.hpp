// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kalman.hpp
 * @brief A Kalman filter: estimates what cannot be measured well, or at all, from a model and noisy measurements. For
 * `fixed_point`, and with `RELOCO_ENABLE_FLOAT` also for `float` and `double`.
 *
 * @code
 * using q16 = reloco::fixed_point<std::int32_t, 16>;
 * // position and speed, of which only the position is measured, every 10 ms
 * constexpr reloco::matrix<q16, 2, 2> model(1, q16::from_ratio(1, 100), 0, 1);
 * constexpr reloco::matrix<q16, 2, 2> drift(0, 0, 0, q16::from_ratio(1, 10)); // how far the model may be off, each
 * time constexpr reloco::matrix<q16, 1, 2> sees(1, 0);                // what the sensor sees of the state
 *
 * reloco::kalman<q16, 2> f({}, reloco::matrix<q16, 2, 2>::diagonal(100));      // we know nothing yet
 * f.predict(model, drift);                                         // each 10 ms
 * (void)f.correct(sees, measured, q16::from_int(4));                           // when there is one; its variance is 4
 * use(f.state()[1]);
 * @endcode
 *
 * - Variances are squares: a sensor that is off by 2 on average has 4.
 * - Several measurements at a time are taken one after the other, which gives the same and needs no inverse of a
 * matrix. That asks for sensors whose errors have nothing to do with each other.
 * - A measurement that cannot be true (a glitch) should not be taken: `surprise` tells how unlikely it is.
 * - Where the model is not linear (the extended filter): compute the next state yourself, and give `predict_to` that
 *   and the derivatives; and `correct_by` the difference between what was measured and what was expected.
 * - With `fixed_point`, choose units in which the state, the variances and their products are neither huge nor tiny:
 *   Q16.16 has steps of 1/65536 and ends at 32768.
 */

#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "matrix.hpp"

#include <cstddef>

namespace reloco {

/** @brief Estimates @p N numbers; see the file comment. It has room for the work in it: 2 N² + N numbers in all. */
template <typename T, std::size_t N> class kalman {
  using math = detail::matrix::math<T>;

public:
  using state_type = column<T, N>;
  using square_type = matrix<T, N, N>;
  using row_type = matrix<T, 1, N>;

  /** @brief @p state, and how sure that is: variances on the diagonal of @p uncertainty, which is symmetric. */
  constexpr kalman(const state_type &state, const square_type &uncertainty) noexcept : x_(state), p_(uncertainty) {}

  [[nodiscard]] constexpr const state_type &state() const noexcept RELOCO_LIFETIMEBOUND { return x_; }
  [[nodiscard]] constexpr const square_type &uncertainty() const noexcept RELOCO_LIFETIMEBOUND { return p_; }

  /** @brief A step of time: the state becomes @p model times itself, plus @p push (what motors did, say), and @p drift
   * less sure. */
  constexpr void predict(const square_type &model, const square_type &drift, const state_type &push = {}) noexcept {
    predict_to(model * x_ + push, model, drift);
  }
  /** @brief The same where the program knows the next state, and @p slope are its derivatives by the present one. */
  constexpr void predict_to(const state_type &next, const square_type &slope, const square_type &drift) noexcept {
    x_ = next;
    work_ = slope * p_;
    for (std::size_t r = 0; r < N; ++r) {
      for (std::size_t c = r; c < N; ++c) {
        typename math::sum sum = math::of(drift(r, c));
        for (std::size_t i = 0; i < N; ++i) {
          sum = math::add(sum, math::product(work_(r, i), slope(c, i)));
        }
        p_(r, c) = math::round(sum);
        p_(c, r) = p_(r, c);
      }
    }
  }

  /** @brief Takes the measurement @p value of @p sees times the state, with an error of @p variance. `invalid_argument`
   * if nothing can be learned of it, as the variances are not positive; then nothing changes. */
  RELOCO_CONSTEXPR20 result<void> correct(const row_type &sees, T value, T variance) noexcept {
    return correct_by(sees, math::minus(value, expected(sees)), variance);
  }
  /** @brief Several at a time: a row of @p sees, a value and a variance for each. */
  template <std::size_t M>
  RELOCO_CONSTEXPR20 result<void> correct(const matrix<T, M, N> &sees, const column<T, M> &values,
                                          const column<T, M> &variances) noexcept {
    for (std::size_t i = 0; i < M; ++i) {
      if (auto r = correct(sees.row(i), values[i], variances[i]); !r) {
        return r;
      }
    }
    return {};
  }
  /** @brief The same where the program knows how far the measurement is @p off from what was expected, and @p slope are
   * the derivatives of what the sensor gives. */
  RELOCO_CONSTEXPR20 result<void> correct_by(const row_type &slope, T off, T variance) noexcept {
    const state_type seen = p_ * slope.transposed();
    const T all = total(slope, seen, variance);
    if (!(T{} < all)) {
      return reloco::unexpected(error::invalid_argument);
    }
    for (std::size_t r = 0; r < N; ++r) {
      const T gain = detail::matrix::divide(seen[r], all);
      x_[r] = math::round(math::add(math::of(x_[r]), math::product(gain, off)));
      for (std::size_t c = r; c < N; ++c) {
        p_(r, c) = math::round(math::add(math::of(p_(r, c)), -math::product(gain, seen[c])));
        p_(c, r) = p_(r, c);
      }
      if (p_(r, r) < T{}) { // rounding must not make it surer than sure
        p_(r, r) = T{};
      }
    }
    return {};
  }

  /** @brief How unlikely a measurement is: the square of its distance from what is expected, in standard deviations.
   * Above 9 is one of 370, above 16 one of 16000. */
  [[nodiscard]] constexpr T surprise(const row_type &sees, T value, T variance) const noexcept {
    const T off = math::minus(value, expected(sees));
    const T all = total(sees, p_ * sees.transposed(), variance);
    return T{} < all ? detail::matrix::divide(math::round(math::product(off, off)), all) : T{};
  }

private:
  [[nodiscard]] constexpr T expected(const row_type &sees) const noexcept { return (sees * x_)[0]; }
  [[nodiscard]] static constexpr T total(const row_type &sees, const state_type &seen, T variance) noexcept {
    typename math::sum sum = math::of(variance);
    for (std::size_t i = 0; i < N; ++i) {
      sum = math::add(sum, math::product(sees[i], seen[i]));
    }
    return math::round(sum);
  }

  state_type x_;
  square_type p_;
  square_type work_{};
};

} // namespace reloco
