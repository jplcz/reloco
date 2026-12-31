// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file line_fit.hpp
 * @brief `line_fit`: the straight line that is nearest to many measured points (least squares), such as to calibrate a
 * sensor, for the drift of a clock, or for what comes next. Exact until the result is rounded, with integers only.
 *
 * @code
 * reloco::line_fit clock;
 * for (auto s : samples) clock.add(s.local, s.remote);
 * clock.at(now);                                     // result: what the line says there, rounded to the nearest
 * clock.slope(16);                                   // result: by how much it rises, in 1/65536
 * clock.remove(oldest.local, oldest.remote);         // for the last so many
 * @endcode
 */

#include "error.hpp"
#include "expected.hpp"
#include "sized_int.hpp"

#include <cstdint>
#include <limits>

namespace reloco {

/** @brief See the file comment. Up to 2^31 points. */
class line_fit {
public:
  constexpr void add(std::int32_t x, std::int32_t y) noexcept { change(x, y, 1); }
  /** @brief Takes back a point that was added. */
  constexpr void remove(std::int32_t x, std::int32_t y) noexcept { change(x, y, -1); }
  constexpr void merge(const line_fit &other) noexcept {
    count_ += other.count_;
    x_ += other.x_;
    y_ += other.y_;
    xx_ = xx_ + other.xx_;
    xy_ = xy_ + other.xy_;
  }
  constexpr void clear() noexcept { *this = line_fit(); }
  [[nodiscard]] constexpr std::int64_t count() const noexcept { return count_; }

  /** @brief How much the line rises from one x to the next, times 2^@p shift, at most 32. `invalid_state` if there are
   * no two points with a different x, `integer_overflow` if it needs more than 64 bits. */
  [[nodiscard]] result<std::int64_t> slope(unsigned shift = 0) const noexcept {
    if (shift > 32) {
      return reloco::unexpected(error::invalid_argument);
    }
    return rounded(rise().shifted_left(shift), run());
  }
  /** @brief The y of the line at @p x; as `slope`. */
  [[nodiscard]] result<std::int64_t> at(std::int64_t x) const noexcept {
    // mean of y + slope * (x - mean of x), with everything times count * run
    const number run_ = run();
    const number away =
        number::from_signed(width, count_) * number::from_signed(width, x) - number::from_signed(width, x_);
    return rounded(number::from_signed(width, y_) * run_ + rise() * away, number::from_signed(width, count_) * run_);
  }

private:
  static constexpr unsigned width = 256;
  using number = sized_int<width>;

  constexpr void change(std::int32_t x, std::int32_t y, std::int64_t by) noexcept {
    count_ += by;
    x_ += by * x;
    y_ += by * y;
    xx_ = xx_ + number::from_signed(width, by * x * x);
    xy_ = xy_ + number::from_signed(width, by * x * y);
  }
  [[nodiscard]] number rise() const noexcept { // below 2^126
    return number::from_signed(width, count_) * xy_ - number::from_signed(width, x_) * number::from_signed(width, y_);
  }
  [[nodiscard]] number run() const noexcept {
    return number::from_signed(width, count_) * xx_ - number::from_signed(width, x_) * number::from_signed(width, x_);
  }
  [[nodiscard]] static result<std::int64_t> rounded(const number &top, const number &bottom) noexcept {
    if (bottom.is_zero() || bottom.is_negative()) {
      return reloco::unexpected(error::invalid_state);
    }
    const number half = bottom.shifted_right(1);
    RELOCO_ASSIGN_OR_RETURN(const number q, (top.is_negative() ? top - half : top + half).divide_signed(bottom));
    return q.to_signed();
  }

  std::int64_t count_{0};
  std::int64_t x_{0};
  std::int64_t y_{0};
  number xx_{width};
  number xy_{width};
};

} // namespace reloco
