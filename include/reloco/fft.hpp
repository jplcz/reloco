// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file fft.hpp
 * @brief The frequencies in a signal: the fast Fourier transform for `fixed_point`, and with `RELOCO_ENABLE_FLOAT` also
 * for `float` and `double`, in place and with tables made by the compiler.
 *
 * @code
 * using q15 = reloco::fixed_point<std::int16_t, 15>;
 *
 * reloco::array<reloco::complex<q15>, 129> bins;                    // 256 samples have 256 / 2 + 1 frequencies
 * constexpr auto window = reloco::hann_window<q15, 256>();          // or a tone leaks into all the others
 * for (std::size_t i = 0; i < 256; ++i) samples[i] = samples[i] * window[i];
 * reloco::real_fft<q15, 256>::forward(samples, bins);
 * const auto loudness = reloco::power(bins[10]);                    // of 10 * sample rate / 256
 *
 * reloco::fft<q15, 1024>::forward(values);                          // of complex values, in place
 * reloco::fft<q15, 1024>::inverse(values);                          // and back
 * @endcode
 *
 * - The size is a power of two, 2 to 16384 (32768 for `real_fft`). There is a table of a quarter as many values for
 *   each size and type in use.
 * - `inverse` undoes `forward`. With floating point, `forward` gives the sums as they are, and `inverse` divides by the
 *   size. **With `fixed_point`, `forward` divides**, by 2 in each step, so that nothing overflows: a tone as loud as
 *   can be gives a half, in whatever size. `inverse` does not divide, and makes errors as many times larger.
 * - With a `fixed_point` that ends at 1, complex values must not be larger than 1 (`power`), or parts of them may
 *   become the largest value there is on the way. Real samples may be anything.
 * - `fixed_point` needs a signed type of 32 bits or fewer. Each doubling of the size costs about half a bit: with 16
 *   bits, 1024 samples leave some 10.
 */

#include "array.hpp"
#include "cordic.hpp"
#include "detail/assert.hpp"
#include "detail/floating.hpp"
#include "filter.hpp"
#include "fixed_point.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief re + im i. */
template <typename T> struct complex {
  T re{};
  T im{};

  [[nodiscard]] friend constexpr bool operator==(const complex &a, const complex &b) noexcept {
    return a.re == b.re && a.im == b.im;
  }
  [[nodiscard]] friend constexpr bool operator!=(const complex &a, const complex &b) noexcept { return !(a == b); }
};

/** @brief The square of its size. For `fixed_point`, the largest value there is if it does not fit. */
template <typename T> [[nodiscard]] constexpr T power(const complex<T> &c) noexcept {
  using math = detail::filter::arithmetic<T>;
  return math::round(math::add(math::product(c.re, c.re), math::product(c.im, c.im)));
}

namespace detail::fft {

template <typename T> inline constexpr bool divides = !is_float_v<T>;

template <typename T, bool Halve> struct steps {
  using math = filter::arithmetic<T>;
  /** @brief a + b, or half of it. */
  [[nodiscard]] static constexpr T sum(T a, T b) noexcept {
    if constexpr (is_float_v<T>) {
      return Halve ? (a + b) / 2 : a + b;
    } else {
      return fit(std::int64_t{a.raw()} + std::int64_t{b.raw()});
    }
  }
  [[nodiscard]] static constexpr T difference(T a, T b) noexcept {
    if constexpr (is_float_v<T>) {
      return Halve ? (a - b) / 2 : a - b;
    } else {
      return fit(std::int64_t{a.raw()} - std::int64_t{b.raw()});
    }
  }

private:
  [[nodiscard]] static constexpr T fit(std::int64_t v) noexcept {
    if constexpr (Halve) {
      // To the nearest, and from the middle to the even one: otherwise the errors of all steps add up.
      const std::int64_t half = v / 2;
      return math::clamp(v % 2 == 0 || half % 2 == 0 ? half : half + (v < 0 ? -1 : 1));
    } else {
      return math::clamp(v);
    }
  }
};

/** @brief sin(2 pi i / N), for the first quarter. */
template <typename T, std::size_t N> [[nodiscard]] constexpr array<T, N / 4 + 1> make_quarter() noexcept {
  array<T, N / 4 + 1> out{};
  for (std::size_t i = 0; i < out.size(); ++i) {
#ifdef RELOCO_ENABLE_FLOAT
    if constexpr (is_float_v<T>) {
      out[i] =
          filter::arithmetic<T>::from(filter::sine(2 * filter::pi * static_cast<double>(i) / static_cast<double>(N)));
      continue;
    }
#endif
    const auto angle = angle32::from_raw(static_cast<std::uint32_t>((std::uint64_t{i} << 32U) / N));
    out[i] = filter::arithmetic<T>::from(cordic::table_sine(angle));
  }
  return out;
}
template <typename T, std::size_t N> inline constexpr array<T, N / 4 + 1> quarter = make_quarter<T, N>();

/** @brief cos(2 pi k / N) - i sin(2 pi k / N), for k < N / 2; the other way round if @p Inverse. */
template <typename T, std::size_t N, bool Inverse> [[nodiscard]] constexpr complex<T> turn(std::size_t k) noexcept {
  using math = filter::arithmetic<T>;
  constexpr T none = math::whole(0);
  if constexpr (N < 4) {
    return {math::whole(1), none};
  } else {
    const bool first = k <= N / 4;
    const T s = quarter<T, N>[first ? k : N / 2 - k];
    const T c = quarter<T, N>[first ? N / 4 - k : k - N / 4];
    return {first ? c : math::minus(none, c), Inverse ? s : math::minus(none, s)};
  }
}
template <typename T> [[nodiscard]] constexpr complex<T> multiply(const complex<T> &a, const complex<T> &b) noexcept {
  using math = filter::arithmetic<T>;
  const T minus_im = math::minus(math::whole(0), a.im);
  return {math::round(math::add(math::product(a.re, b.re), math::product(minus_im, b.im))),
          math::round(math::add(math::product(a.re, b.im), math::product(a.im, b.re)))};
}

template <typename T> constexpr void reorder(span<complex<T>> v) noexcept {
  std::size_t j = 0;
  for (std::size_t i = 1; i < v.size(); ++i) {
    std::size_t bit = v.size() / 2;
    while ((j & bit) != 0) {
      j ^= bit;
      bit /= 2;
    }
    j |= bit;
    if (i < j) {
      const complex<T> other = v[i];
      v[i] = v[j];
      v[j] = other;
    }
  }
}

template <typename T, std::size_t N, bool Inverse> constexpr void run(span<complex<T>> v) noexcept {
  using step = steps<T, divides<T> && !Inverse>;
  reorder(v);
  for (std::size_t half = 1; half < N; half *= 2) {
    for (std::size_t k = 0; k < half; ++k) {
      const complex<T> w = turn<T, N, Inverse>(k * (N / 2 / half));
      for (std::size_t i = k; i < N; i += 2 * half) {
        const complex<T> a = v[i];
        // By 1, nothing is lost: a `fixed_point` may have no 1.
        const complex<T> b = k == 0 ? v[i + half] : multiply(v[i + half], w);
        v[i] = {step::sum(a.re, b.re), step::sum(a.im, b.im)};
        v[i + half] = {step::difference(a.re, b.re), step::difference(a.im, b.im)};
      }
    }
  }
}

} // namespace detail::fft

/** @brief The transform of @p N complex values; see the file comment. */
template <typename T, std::size_t N> class fft {
  static_assert(N >= 2 && N <= 16384 && (N & (N - 1)) == 0, "fft: the size is a power of two, up to 16384");

public:
  using value_type = complex<T>;
  static constexpr std::size_t size = N;

  /** @brief @p values, of which there are `size`, become the frequencies: value k is that of k / size of the sample
   * rate, and the second half those below zero. */
  static constexpr void forward(span<complex<T>> values) noexcept {
    RELOCO_ASSERT(values.size() == N, "fft: wrong number of values");
    detail::fft::run<T, N, false>(values);
  }
  /** @brief Back from the frequencies to the values. */
  static constexpr void inverse(span<complex<T>> values) noexcept {
    RELOCO_ASSERT(values.size() == N, "fft: wrong number of values");
    detail::fft::run<T, N, true>(values);
    if constexpr (!detail::fft::divides<T>) {
      for (complex<T> &c : values) {
        c = {c.re / static_cast<T>(N), c.im / static_cast<T>(N)};
      }
    }
  }
};

/** @brief The transform of @p N samples without an imaginary part, in half the time and memory. */
template <typename T, std::size_t N> class real_fft {
  static_assert(N >= 4 && N <= 32768 && (N & (N - 1)) == 0, "real_fft: the size is a power of two, from 4 to 32768");
  static constexpr std::size_t half = N / 2;

public:
  static constexpr std::size_t size = N;
  /** @brief From 0 to a half of the sample rate, both included. */
  static constexpr std::size_t bins = half + 1;

  /** @brief @p samples, of which there are `size`, into @p out, of `bins` values. */
  static constexpr void forward(span<const T> samples, span<complex<T>> out) noexcept {
    RELOCO_ASSERT(samples.size() == N && out.size() == bins, "real_fft: wrong number of values");
    for (std::size_t i = 0; i < half; ++i) {
      // Two real ones may be 1.4 as a complex one: `fixed_point` takes their halves, and does not divide at the end.
      out[i] = {first_step::sum(samples[2 * i], math::whole(0)), first_step::sum(samples[2 * i + 1], math::whole(0))};
    }
    detail::fft::run<T, half, false>(out.first(half));
    // Those of the even and the odd samples are mixed there, and come apart as the ones of real values are symmetric.
    const complex<T> first = out[0];
    out[0] = {step::sum(first.re, first.im), math::whole(0)};
    out[half] = {step::difference(first.re, first.im), math::whole(0)};
    for (std::size_t k = 1; k <= half / 2; ++k) {
      const complex<T> a = out[k];
      const complex<T> b = out[half - k];
      const complex<T> even = {halves::sum(a.re, b.re), halves::difference(a.im, b.im)};
      const complex<T> odd = {halves::sum(a.im, b.im), halves::difference(b.re, a.re)};
      const complex<T> t = detail::fft::multiply(odd, detail::fft::turn<T, N, false>(k));
      out[k] = {step::sum(even.re, t.re), step::sum(even.im, t.im)};
      out[half - k] = {step::difference(even.re, t.re), step::difference(t.im, even.im)};
    }
  }

private:
  using math = detail::filter::arithmetic<T>;
  using halves = detail::fft::steps<T, true>;
  using first_step = detail::fft::steps<T, detail::fft::divides<T>>;
  using step = detail::fft::steps<T, false>;
};

/** @brief 0.5 - 0.5 cos(2 pi i / N): what to multiply samples with, so that a tone stays in a few frequencies. */
template <typename T, std::size_t N> [[nodiscard]] constexpr array<T, N> hann_window() noexcept {
  array<T, N> out{};
  for (std::size_t i = 0; i < N; ++i) {
#ifdef RELOCO_ENABLE_FLOAT
    if constexpr (detail::is_float_v<T>) {
      const double x = 2 * detail::filter::pi * static_cast<double>(i) / static_cast<double>(N);
      out[i] = detail::filter::arithmetic<T>::from(0.5 - 0.5 * detail::filter::cosine(x));
      continue;
    }
#endif
    // (1 - cos) / 2, with one bit more behind the point
    const std::uint64_t turn = (std::uint64_t{i} << 32U) / N + (std::uint64_t{1} << 30U);
    const auto cosine = detail::cordic::table_sine(angle32::from_raw(static_cast<std::uint32_t>(turn & 0xFFFFFFFFU)));
    const std::int64_t rest = (std::int64_t{1} << 30U) - cosine.raw();
    out[i] = detail::filter::arithmetic<T>::from(fixed_point<std::int64_t, 31>::from_raw(rest));
  }
  return out;
}

} // namespace reloco
