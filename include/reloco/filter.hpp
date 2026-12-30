// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file filter.hpp
 * @brief Digital filters and a PID controller for `fixed_point`, and with `RELOCO_ENABLE_FLOAT` also for `float` and
 * `double`. No allocation; each object has all it needs, and takes one sample at a time.
 *
 * @code
 * using q16 = reloco::fixed_point<std::int32_t, 16>;
 *
 * // removes what is faster than 50 Hz, of samples that come 1000 times a second; computed by the compiler
 * constexpr auto smooth = reloco::biquad_lowpass<q16>(reloco::design_number::from_ratio(50, 1000));
 * reloco::biquad<q16> filter(smooth);
 * const q16 y = filter(x);                                 // for each sample
 *
 * reloco::moving_average<std::int32_t, 16> average;        // of the last 16
 *
 * // a controller that runs every 10 ms
 * using number = reloco::design_number;
 * constexpr auto gains = reloco::pid_gains_for<q16>(number::from_int(2), number::from_ratio(1, 2),
 *                                                   number::from_ratio(1, 10), number::from_ratio(1, 100));
 * reloco::pid<q16> heater(gains, q16::from_int(0), q16::from_int(100));       // the output is within 0 and 100
 * set_power(heater(wanted, measured));
 * @endcode
 *
 * - Frequencies are given as a part of the sample rate: below 0.5, which is the most that samples can carry.
 * - The functions that design a filter calculate with whole numbers, at compile time or at run time. With
 *   `RELOCO_ENABLE_FLOAT` they take `double` as well: `biquad_lowpass<q16>(0.05)`.
 * - `fixed_point` needs a signed type of 32 bits or fewer. Products are added up in 64 bits and rounded once at the
 * end, and a result that does not fit becomes the largest one that does, as a wrap-around would turn a motor the other
 * way. Leave bits for the coefficients: those of a biquad reach 2, so Q16.16 is good, and Q1.31 is not. A low-pass far
 * below 1/100 of the sample rate has coefficients too small for 16 bits: take more of them, or `exponential_average` in
 *   several steps.
 * - None of them is for more than one thread at a time.
 */

#include "array.hpp"
#include "cordic.hpp"
#include "detail/assert.hpp"
#include "detail/floating.hpp"
#include "fixed_point.hpp"
#include "int_ops.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace reloco {

/** @brief What filters and controllers are designed with: 32 bits before the point, and 32 behind it. */
using design_number = fixed_point<std::int64_t, 32>;

namespace detail::filter {

/** @brief Sums of products of @p T. */
template <typename T, typename = void> struct arithmetic {
  static_assert(is_float_v<T>,
                "filter: use a fixed_point of 32 bits or fewer, signed; or define RELOCO_ENABLE_FLOAT for "
                "float and double");
  using sum = T;
  [[nodiscard]] static constexpr sum product(T a, T b) noexcept { return a * b; }
  [[nodiscard]] static constexpr sum add(sum a, sum b) noexcept { return a + b; }
  [[nodiscard]] static constexpr sum of(T v) noexcept { return v; }
  [[nodiscard]] static constexpr T round(sum v) noexcept { return v; }
  [[nodiscard]] static constexpr T minus(T a, T b) noexcept { return a - b; }
  [[nodiscard]] static constexpr T ratio(std::int32_t a, std::int32_t b) noexcept {
    return static_cast<T>(a) / static_cast<T>(b);
  }
  template <typename Int> [[nodiscard]] static constexpr T whole(Int v) noexcept { return static_cast<T>(v); }
  template <typename Rep, unsigned FracBits>
  [[nodiscard]] static constexpr T from(fixed_point<Rep, FracBits> v) noexcept {
    return static_cast<T>(v.raw()) / static_cast<T>(std::int64_t{1} << FracBits);
  }
#ifdef RELOCO_ENABLE_FLOAT
  [[nodiscard]] static constexpr T from(double v) noexcept { return static_cast<T>(v); }
#endif
};
template <typename Rep, unsigned FracBits>
struct arithmetic<fixed_point<Rep, FracBits>,
                  std::enable_if_t<std::is_integral_v<Rep> && std::is_signed_v<Rep> && sizeof(Rep) <= 4>> {
  using value = fixed_point<Rep, FracBits>;
  using sum = std::int64_t; // with twice as many bits behind the point
  static constexpr std::int64_t most = std::numeric_limits<Rep>::max();
  static constexpr std::int64_t least = std::numeric_limits<Rep>::min();

  [[nodiscard]] static constexpr sum product(value a, value b) noexcept {
    return std::int64_t{a.raw()} * std::int64_t{b.raw()};
  }
  [[nodiscard]] static constexpr sum add(sum a, sum b) noexcept { return saturating_add(a, b); }
  [[nodiscard]] static constexpr sum of(value v) noexcept {
    return std::int64_t{v.raw()} * (std::int64_t{1} << FracBits);
  }
  [[nodiscard]] static constexpr value clamp(std::int64_t raw) noexcept {
    return value::from_raw(static_cast<Rep>(raw > most ? most : raw < least ? least : raw));
  }
  [[nodiscard]] static constexpr value round(sum v) noexcept {
    if constexpr (FracBits == 0) {
      return clamp(v);
    } else {
      constexpr std::int64_t one = std::int64_t{1} << FracBits;
      const std::int64_t up = saturating_add(v, one / 2);
      return clamp(up / one - (up % one < 0 ? 1 : 0)); // to the nearest: rounded down after adding a half
    }
  }
  [[nodiscard]] static constexpr value minus(value a, value b) noexcept {
    return clamp(std::int64_t{a.raw()} - std::int64_t{b.raw()});
  }
  /** @brief a / b, to the nearest. */
  [[nodiscard]] static constexpr value ratio(std::int32_t a, std::int32_t b) noexcept {
    return from(design_number::from_ratio(a, b));
  }
  template <typename Int> [[nodiscard]] static constexpr value whole(Int v) noexcept {
    static_assert(std::is_integral_v<Int>, "filter: a whole number");
    constexpr std::int64_t one = std::int64_t{1} << FracBits;
    if constexpr (std::is_unsigned_v<Int>) {
      return v > static_cast<std::uint64_t>(most / one) ? clamp(most) : clamp(static_cast<std::int64_t>(v) * one);
    } else {
      return v > most / one ? clamp(most) : v < least / one ? clamp(least) : clamp(std::int64_t{v} * one);
    }
  }
  /** @brief The nearest, or the largest one that there is. */
  template <typename Rep2, unsigned FracBits2>
  [[nodiscard]] static constexpr value from(fixed_point<Rep2, FracBits2> v) noexcept {
    const std::int64_t raw = v.raw();
    if constexpr (FracBits2 > FracBits) {
      constexpr unsigned less = FracBits2 - FracBits;
      const std::int64_t size = raw < 0 ? -raw : raw; // what is in the middle goes away from 0
      const std::int64_t rounded = saturating_add(size, std::int64_t{1} << (less - 1U)) / (std::int64_t{1} << less);
      return clamp(raw < 0 ? -rounded : rounded);
    } else {
      constexpr std::int64_t more = std::int64_t{1} << (FracBits - FracBits2);
      return raw > most / more ? clamp(most) : raw < least / more ? clamp(least) : clamp(raw * more);
    }
  }
#ifdef RELOCO_ENABLE_FLOAT
  [[nodiscard]] static constexpr value from(double v) noexcept {
    const double scaled = v * static_cast<double>(std::int64_t{1} << FracBits);
    if (scaled >= static_cast<double>(most)) {
      return clamp(most);
    }
    if (scaled <= static_cast<double>(least)) {
      return clamp(least);
    }
    return clamp(static_cast<std::int64_t>(scaled + (scaled < 0 ? -0.5 : 0.5)));
  }
#endif
};

/** @brief Sine and cosine of @p part of a circle, which is just what `angle32` is made of. */
struct wave_numbers {
  design_number sin;
  design_number cos;
};
[[nodiscard]] constexpr wave_numbers wave(design_number part) noexcept {
  const auto p =
      sin_cos(angle32::from_raw(static_cast<std::uint32_t>(static_cast<std::uint64_t>(part.raw()) & 0xFFFFFFFFU)));
  return {design_number::from_raw(std::int64_t{p.sin.raw()} * 4),
          design_number::from_raw(std::int64_t{p.cos.raw()} * 4)};
}

#ifdef RELOCO_ENABLE_FLOAT

inline constexpr double pi = 3.14159265358979323846;

/** @brief The sine, for the compiler: `<cmath>` has none that is `constexpr`. */
[[nodiscard]] constexpr double sine(double x) noexcept {
  while (x > pi) {
    x -= 2 * pi;
  }
  while (x < -pi) {
    x += 2 * pi;
  }
  double term = x;
  double sum = x;
  for (int n = 1; n < 16; ++n) {
    term *= -x * x / static_cast<double>((2 * n) * (2 * n + 1));
    sum += term;
  }
  return sum;
}
[[nodiscard]] constexpr double cosine(double x) noexcept { return sine(x + pi / 2); }

struct wave_doubles {
  double sin;
  double cos;
};
[[nodiscard]] constexpr wave_doubles wave(double part) noexcept { return {sine(2 * pi * part), cosine(2 * pi * part)}; }
/** @brief For the largest and smallest ones, the largest and smallest there is. */
[[nodiscard]] constexpr design_number to_design(double v) noexcept {
  const double scaled = v * 4294967296.0;
  return design_number::from_raw(scaled >= 9.2e18    ? std::numeric_limits<std::int64_t>::max()
                                 : scaled <= -9.2e18 ? std::numeric_limits<std::int64_t>::min()
                                                     : static_cast<std::int64_t>(scaled + (scaled < 0 ? -0.5 : 0.5)));
}
#endif
/** @brief A number that a filter of type @p T is designed with. */
template <typename N> [[nodiscard]] constexpr N counted(int v) noexcept {
  if constexpr (std::is_same_v<N, design_number>) {
    return design_number::from_int(v);
  } else {
    return static_cast<N>(v);
  }
}

} // namespace detail::filter

// ---- second order -------------------------------------------------------------------------------------------------

/** @brief y = b0 x + b1 x' + b2 x'' - a1 y' - a2 y''. */
template <typename T> struct biquad_coefficients {
  T b0{};
  T b1{};
  T b2{};
  T a1{};
  T a2{};
};

/** @brief A filter of second order. Several in a row make a steeper one. */
template <typename T> class biquad {
  using math = detail::filter::arithmetic<T>;

public:
  explicit constexpr biquad(const biquad_coefficients<T> &c) noexcept : c_(c) {}

  constexpr T operator()(T x) noexcept {
    typename math::sum sum = math::product(c_.b0, x);
    sum = math::add(sum, math::product(c_.b1, x1_));
    sum = math::add(sum, math::product(c_.b2, x2_));
    sum = math::add(sum, -math::product(c_.a1, y1_));
    sum = math::add(sum, -math::product(c_.a2, y2_));
    const T y = math::round(sum);
    x2_ = x1_;
    x1_ = x;
    y2_ = y1_;
    y1_ = y;
    return y;
  }
  /** @brief As if @p x had come for a long time, and @p y had gone out: no jump at the beginning. For a low-pass both
   * are the first sample. */
  constexpr void settle(T x, T y) noexcept {
    x1_ = x2_ = x;
    y1_ = y2_ = y;
  }
  constexpr void reset() noexcept { settle(T{}, T{}); }

private:
  biquad_coefficients<T> c_;
  T x1_{};
  T x2_{};
  T y1_{};
  T y2_{};
};

namespace detail::filter {
/** @brief Those of R. Bristow-Johnson's "Audio EQ Cookbook", divided by a0. @p N is what is calculated with. */
template <typename T, typename N> struct designer {
  constexpr designer(N frequency, N q) noexcept : w(wave(frequency)), alpha(w.sin / (counted<N>(2) * q)) {
    RELOCO_ASSERT(frequency > counted<N>(0) && frequency + frequency < counted<N>(1),
                  "filter: the frequency is a part of the sample rate, below a half");
  }
  [[nodiscard]] constexpr biquad_coefficients<T> with(N b0, N b1, N b2) const noexcept {
    using math = arithmetic<T>;
    const N one = counted<N>(1);
    const N a0 = one + alpha;
    return {math::from(b0 / a0), math::from(b1 / a0), math::from(b2 / a0),
            math::from((counted<N>(0) - w.cos - w.cos) / a0), math::from((one - alpha) / a0)};
  }
  [[nodiscard]] constexpr biquad_coefficients<T> low() const noexcept {
    const N all = counted<N>(1) - w.cos;
    return with(all / counted<N>(2), all, all / counted<N>(2));
  }
  [[nodiscard]] constexpr biquad_coefficients<T> high() const noexcept {
    const N all = counted<N>(1) + w.cos;
    return with(all / counted<N>(2), counted<N>(0) - all, all / counted<N>(2));
  }
  [[nodiscard]] constexpr biquad_coefficients<T> band() const noexcept {
    return with(alpha, counted<N>(0), counted<N>(0) - alpha);
  }
  [[nodiscard]] constexpr biquad_coefficients<T> notch() const noexcept {
    return with(counted<N>(1), counted<N>(0) - w.cos - w.cos, counted<N>(1));
  }

  decltype(wave(N{})) w;
  N alpha;
};
#ifdef RELOCO_ENABLE_FLOAT
/** @brief With `double` for `float` and `double`; for `fixed_point`, all is calculated as it is without them. */
template <typename T> [[nodiscard]] constexpr auto design(double frequency, double q) noexcept {
  if constexpr (is_float_v<T>) {
    return designer<T, double>(frequency, q);
  } else {
    return designer<T, design_number>(to_design(frequency), to_design(q));
  }
}
#endif
} // namespace detail::filter

/** @brief The q of a filter that is as flat as can be (Butterworth): the root of a half. */
inline constexpr design_number butterworth_q = design_number::from_raw(3037000500);

/** @brief Lets through what is slower than @p frequency. */
template <typename T>
[[nodiscard]] constexpr biquad_coefficients<T> biquad_lowpass(design_number frequency,
                                                              design_number q = butterworth_q) noexcept {
  return detail::filter::designer<T, design_number>(frequency, q).low();
}
/** @brief Lets through what is faster than @p frequency; removes a constant part. */
template <typename T>
[[nodiscard]] constexpr biquad_coefficients<T> biquad_highpass(design_number frequency,
                                                               design_number q = butterworth_q) noexcept {
  return detail::filter::designer<T, design_number>(frequency, q).high();
}
/** @brief Lets through what is near @p frequency; the band is @p frequency / @p q wide. */
template <typename T>
[[nodiscard]] constexpr biquad_coefficients<T> biquad_bandpass(design_number frequency, design_number q) noexcept {
  return detail::filter::designer<T, design_number>(frequency, q).band();
}
/** @brief Removes what is near @p frequency, such as the hum of the mains. */
template <typename T>
[[nodiscard]] constexpr biquad_coefficients<T> biquad_notch(design_number frequency, design_number q) noexcept {
  return detail::filter::designer<T, design_number>(frequency, q).notch();
}

#ifdef RELOCO_ENABLE_FLOAT
template <typename T>
[[nodiscard]] constexpr biquad_coefficients<T> biquad_lowpass(double frequency,
                                                              double q = 0.70710678118654752) noexcept {
  return detail::filter::design<T>(frequency, q).low();
}
template <typename T>
[[nodiscard]] constexpr biquad_coefficients<T> biquad_highpass(double frequency,
                                                               double q = 0.70710678118654752) noexcept {
  return detail::filter::design<T>(frequency, q).high();
}
template <typename T>
[[nodiscard]] constexpr biquad_coefficients<T> biquad_bandpass(double frequency, double q) noexcept {
  return detail::filter::design<T>(frequency, q).band();
}
template <typename T> [[nodiscard]] constexpr biquad_coefficients<T> biquad_notch(double frequency, double q) noexcept {
  return detail::filter::design<T>(frequency, q).notch();
}
#endif

// ---- finite -------------------------------------------------------------------------------------------------------

/** @brief The sum of the last @p N samples, each times its coefficient; the first one is for the newest. */
template <typename T, std::size_t N> class fir {
  static_assert(N > 0, "fir: at least one coefficient");
  using math = detail::filter::arithmetic<T>;

public:
  explicit constexpr fir(const array<T, N> &coefficients) noexcept : c_(coefficients) {}

  constexpr T operator()(T x) noexcept {
    at_ = at_ == 0 ? N - 1U : at_ - 1U; // backwards, so that the older ones follow
    past_[at_] = x;
    typename math::sum sum{};
    std::size_t from = at_;
    for (std::size_t i = 0; i < N; ++i) {
      sum = math::add(sum, math::product(c_[i], past_[from]));
      from = from + 1U == N ? 0 : from + 1U;
    }
    return math::round(sum);
  }
  /** @brief As if @p x had come for a long time. */
  constexpr void settle(T x) noexcept {
    for (std::size_t i = 0; i < N; ++i) {
      past_[i] = x;
    }
  }
  constexpr void reset() noexcept { settle(T{}); }

private:
  array<T, N> c_;
  array<T, N> past_{};
  std::size_t at_{0};
};

/** @brief The coefficients of a low-pass (a sinc in a Hamming window). It delays all by (N - 1) / 2 samples, and keeps
 * the form of a signal, which a biquad does not. The edge is about 3.3 / @p N of the sample rate wide. */
template <typename T, std::size_t N> [[nodiscard]] constexpr array<T, N> fir_lowpass(design_number frequency) noexcept {
  static_assert(N % 2 == 1 && N < 65536, "fir_lowpass: an odd number of coefficients");
  RELOCO_ASSERT(frequency.raw() > 0 && frequency.raw() < design_number::one_raw / 2,
                "fir_lowpass: the frequency is a part of the sample rate, below a half");
  using number = fixed_point<std::int32_t, 30>;
  constexpr auto wide = static_cast<std::int64_t>(N) - 1;
  array<number, N> h{};
  number total;
  for (std::size_t i = 0; i < N; ++i) {
    const auto at = static_cast<std::int64_t>(i);
    const std::int64_t turn = wide == 0 ? 0 : (at << 32U) / wide; // sin(x + 90 degrees) is cos(x)
    const auto cosine = detail::cordic::table_sine(
        angle32::from_raw(static_cast<std::uint32_t>((turn + (std::int64_t{1} << 30U)) & 0xFFFFFFFF)));
    const number window =
        wide == 0 ? number::from_int(1) : number::from_ratio(54, 100) - number::from_ratio(46, 100) * cosine;
    h[i] = detail::cordic::table_sinc(frequency.raw(), 2 * at - wide, 2) * window;
    total += h[i];
  }
  array<T, N> out{};
  for (std::size_t i = 0; i < N; ++i) {
    out[i] = detail::filter::arithmetic<T>::from(h[i] / total); // a constant passes unchanged
  }
  return out;
}
#ifdef RELOCO_ENABLE_FLOAT
template <typename T, std::size_t N> [[nodiscard]] constexpr array<T, N> fir_lowpass(double frequency) noexcept {
  return fir_lowpass<T, N>(detail::filter::to_design(frequency));
}
#endif

// ---- averages -----------------------------------------------------------------------------------------------------

namespace detail::filter {
template <typename T, typename = void> struct averaging { // float: added up anew each time, as errors would pile up
  using sum = T;
  static constexpr bool exact = false;
  [[nodiscard]] static constexpr sum of(T v) noexcept { return v; }
  [[nodiscard]] static constexpr T divide(sum v, std::size_t n) noexcept { return v / static_cast<T>(n); }
};
[[nodiscard]] constexpr std::int64_t divide_to_nearest(std::int64_t v, std::int64_t n) noexcept {
  return (v < 0 ? v - n / 2 : v + n / 2) / n;
}
template <typename T> struct averaging<T, std::enable_if_t<std::is_integral_v<T>>> {
  static_assert(sizeof(T) <= 4, "moving_average: integers of 32 bits or fewer, whose sum fits 64");
  using sum = std::int64_t;
  static constexpr bool exact = true;
  [[nodiscard]] static constexpr sum of(T v) noexcept { return std::int64_t{v}; }
  [[nodiscard]] static constexpr T divide(sum v, std::size_t n) noexcept {
    return static_cast<T>(divide_to_nearest(v, static_cast<std::int64_t>(n)));
  }
};
template <typename Rep, unsigned FracBits> struct averaging<fixed_point<Rep, FracBits>, void> {
  static_assert(std::is_integral_v<Rep> && sizeof(Rep) <= 4, "moving_average: fixed_point of 32 bits or fewer");
  using sum = std::int64_t;
  static constexpr bool exact = true;
  [[nodiscard]] static constexpr sum of(fixed_point<Rep, FracBits> v) noexcept { return std::int64_t{v.raw()}; }
  [[nodiscard]] static constexpr fixed_point<Rep, FracBits> divide(sum v, std::size_t n) noexcept {
    return fixed_point<Rep, FracBits>::from_raw(static_cast<Rep>(divide_to_nearest(v, static_cast<std::int64_t>(n))));
  }
};
} // namespace detail::filter

/** @brief The average of the last @p N samples, or of all if there were fewer. Also for integers. */
template <typename T, std::size_t N> class moving_average {
  static_assert(N > 0 && N <= 0x7FFF'FFFF, "moving_average: at least one sample");
  using math = detail::filter::averaging<T>;

public:
  constexpr T operator()(T x) noexcept {
    if constexpr (math::exact) {
      sum_ += math::of(x) - math::of(past_[at_]); // 0 while there were fewer
    }
    past_[at_] = x;
    at_ = at_ + 1U == N ? 0 : at_ + 1U;
    size_ += size_ < N ? 1U : 0U;
    return value();
  }
  /** @brief The average; 0 if there was no sample. */
  [[nodiscard]] constexpr T value() const noexcept {
    if (size_ == 0) {
      return T{};
    }
    if constexpr (math::exact) {
      return math::divide(sum_, size_);
    } else {
      T sum{};
      for (std::size_t i = 0; i < size_; ++i) {
        sum += past_[i];
      }
      return math::divide(sum, size_);
    }
  }
  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }
  constexpr void reset() noexcept { *this = moving_average(); }

private:
  array<T, N> past_{};
  typename math::sum sum_{};
  std::size_t at_{0};
  std::size_t size_{0};
};

/** @brief Goes a part of the way to each sample: y += part * (x - y). The least work and memory of all; the first
 * sample is where it begins. After 1 / part samples it has gone about two thirds of the way. */
template <typename T> class exponential_average {
  using math = detail::filter::arithmetic<T>;

public:
  /** @brief @p part is between 0 and 1. */
  explicit constexpr exponential_average(T part) noexcept : part_(part) {}

  constexpr T operator()(T x) noexcept {
    if (!begun_) {
      begun_ = true;
      y_ = math::of(x);
    } else {
      // With all the bits of the sum kept, a small part does not get stuck before it is there.
      y_ = math::add(y_, math::product(part_, math::minus(x, math::round(y_))));
    }
    return value();
  }
  [[nodiscard]] constexpr T value() const noexcept { return math::round(y_); }
  constexpr void reset() noexcept {
    begun_ = false;
    y_ = {};
  }

private:
  T part_;
  typename math::sum y_{};
  bool begun_{false};
};

// ---- control ------------------------------------------------------------------------------------------------------

/** @brief How strongly a `pid` reacts, for each time that it is called. */
template <typename T> struct pid_gains {
  T proportional{}; ///< To the error.
  T integral{};     ///< To its sum.
  T derivative{};   ///< To how much the measured value has changed.
};
/** @brief From the usual gains, whose time is in seconds, for a controller that is called every @p period seconds. */
template <typename T>
[[nodiscard]] constexpr pid_gains<T> pid_gains_for(design_number kp, design_number ki, design_number kd,
                                                   design_number period) noexcept {
  using math = detail::filter::arithmetic<T>;
  return {math::from(kp), math::from(ki * period), math::from(kd / period)};
}
#ifdef RELOCO_ENABLE_FLOAT
template <typename T>
[[nodiscard]] constexpr pid_gains<T> pid_gains_for(double kp, double ki, double kd, double period) noexcept {
  using math = detail::filter::arithmetic<T>;
  return {math::from(kp), math::from(ki * period), math::from(kd / period)};
}
#endif

/**
 * @brief A PID controller. Call it at a fixed rate.
 *
 * The output stays within its limits, and while it is at one of them the sum does not grow any further, so that the
 * controller comes back at once (no wind-up). The derivative is that of the measured value, so a new wish makes no
 * jump.
 */
template <typename T> class pid {
  using math = detail::filter::arithmetic<T>;

public:
  constexpr pid(const pid_gains<T> &gains, T low, T high) noexcept : gains_(gains), low_(low), high_(high) {
    RELOCO_ASSERT(!(high < low), "pid: the limits are in the wrong order");
  }

  /** @brief What to do now. @p forward is added: what one knows to be needed, whatever the error is. */
  constexpr T operator()(T wanted, T measured, T forward = T{}) noexcept {
    const T error = math::minus(wanted, measured);
    typename math::sum rest = math::add(math::product(gains_.proportional, error), math::of(forward));
    if (begun_) {
      rest = math::add(rest, -math::product(gains_.derivative, math::minus(measured, last_)));
    }
    last_ = measured;
    begun_ = true;

    const auto step = math::product(gains_.integral, error);
    const auto sum = math::add(sum_, step);
    const auto out = math::add(rest, sum);
    const auto low = math::of(low_);
    const auto high = math::of(high_);
    const typename math::sum zero{};
    if ((out > high && step > zero) || (out < low && step < zero)) {
      return out > high ? high_ : low_; // more of it would not help
    }
    sum_ = sum < low ? low : sum > high ? high : sum;
    return out < low ? low_ : out > high ? high_ : math::round(out);
  }

  /** @brief Begins anew, at the output @p out: that of somebody who controlled this by hand until now, say. */
  constexpr void reset(T out = T{}) noexcept {
    sum_ = math::of(out < low_ ? low_ : high_ < out ? high_ : out);
    begun_ = false;
  }
  /** @brief Other gains from now on, without a jump as far as the sum is concerned. */
  constexpr void set_gains(const pid_gains<T> &gains) noexcept { gains_ = gains; }

private:
  pid_gains<T> gains_;
  T low_;
  T high_;
  typename math::sum sum_{}; // already times the gain, so that a new one does not change what was
  T last_{};
  bool begun_{false};
};

} // namespace reloco
