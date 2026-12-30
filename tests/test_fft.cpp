// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// fft.hpp

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/fft.hpp>
#include <reloco/fixed_point.hpp>

#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

namespace {

using reloco::complex;
using reloco::fixed_point;
using reloco::span;
using q15 = fixed_point<std::int16_t, 15>;
using q31 = fixed_point<std::int32_t, 31>;
using q16 = fixed_point<std::int32_t, 16>;

constexpr double pi = 3.14159265358979323846;

#ifdef RELOCO_ENABLE_FLOAT
double as_double(double v) { return v; }
double as_double(float v) { return static_cast<double>(v); }
#endif
template <typename R, unsigned F> double as_double(fixed_point<R, F> v) {
  return static_cast<double>(v.raw()) / static_cast<double>(std::int64_t{1} << F);
}
/** @p v for a filter's design: the tests may use floating point, the library does not. */
constexpr reloco::design_number design(double v) {
  return reloco::design_number::from_raw(static_cast<std::int64_t>(v * 4294967296.0 + (v < 0 ? -0.5 : 0.5)));
}
template <typename T> T make(double v) { return reloco::detail::filter::arithmetic<T>::from(design(v)); }

/** Noise within -size and size, always the same. */
std::vector<double> noise(std::size_t n, double size) {
  std::uint32_t seed = 3;
  std::vector<double> out;
  for (std::size_t i = 0; i < n; ++i) {
    seed = seed * 1664525U + 1013904223U;
    out.push_back((static_cast<double>(seed >> 8U) / static_cast<double>(1U << 23U) - 1.0) * size);
  }
  return out;
}
/** By the definition. */
std::vector<std::complex<double>> slow(const std::vector<std::complex<double>> &in) {
  std::vector<std::complex<double>> out;
  const std::size_t n = in.size();
  for (std::size_t k = 0; k < n; ++k) {
    std::complex<double> s = 0;
    for (std::size_t i = 0; i < n; ++i) {
      s += in.at(i) * std::polar(1.0, -2 * pi * static_cast<double>(k * i % n) / static_cast<double>(n));
    }
    out.push_back(s);
  }
  return out;
}

template <typename T, std::size_t N> void check(double error, double size) {
  constexpr double divided = std::is_floating_point_v<T> ? 1.0 : static_cast<double>(N);
  const auto re = noise(2 * N, size);
  std::vector<std::complex<double>> exact;
  std::vector<complex<T>> v;
  for (std::size_t i = 0; i < N; ++i) {
    v.push_back({make<T>(re.at(2 * i)), make<T>(re.at(2 * i + 1))});
    exact.emplace_back(as_double(v.at(i).re), as_double(v.at(i).im));
  }
  const auto want = slow(exact);
  const span<complex<T>> values(v.data(), v.size());
  reloco::fft<T, N>::forward(values);
  for (std::size_t k = 0; k < N; ++k) {
    EXPECT_NEAR(as_double(v.at(k).re), want.at(k).real() / divided, error) << N << " " << k;
    EXPECT_NEAR(as_double(v.at(k).im), want.at(k).imag() / divided, error) << N << " " << k;
  }
  reloco::fft<T, N>::inverse(values);
  for (std::size_t i = 0; i < N; ++i) {
    EXPECT_NEAR(as_double(v.at(i).re), exact.at(i).real(), error * divided) << N << " " << i;
    EXPECT_NEAR(as_double(v.at(i).im), exact.at(i).imag(), error * divided) << N << " " << i;
  }
}
template <typename T, std::size_t N> void check_real(double error, double size) {
  constexpr double divided = std::is_floating_point_v<T> ? 1.0 : static_cast<double>(N);
  std::vector<T> in;
  std::vector<std::complex<double>> exact;
  for (const double d : noise(N, size)) {
    const T v = make<T>(d);
    in.push_back(v);
    exact.emplace_back(as_double(v), 0.0);
  }
  const auto want = slow(exact);
  std::vector<complex<T>> out(reloco::real_fft<T, N>::bins);
  reloco::real_fft<T, N>::forward(span<const T>(in.data(), in.size()), span<complex<T>>(out.data(), out.size()));
  for (std::size_t k = 0; k < out.size(); ++k) {
    EXPECT_NEAR(as_double(out.at(k).re), want.at(k).real() / divided, error) << N << " " << k;
    EXPECT_NEAR(as_double(out.at(k).im), want.at(k).imag() / divided, error) << N << " " << k;
  }
}

TEST(Fft, AsDefined) {
#ifdef RELOCO_ENABLE_FLOAT
  check<double, 2>(1e-12, 1);
  check<double, 4>(1e-12, 1);
  check<double, 8>(1e-12, 1);
  check<double, 1024>(1e-9, 1);
  check<float, 256>(1e-4, 1);
#endif
  check<q31, 2>(1e-8, 0.7);
  check<q31, 512>(1e-8, 0.7);
  check<q16, 128>(2e-3, 100);
  check<q15, 256>(3e-4, 0.7);
}
TEST(Fft, OfRealValues) {
#ifdef RELOCO_ENABLE_FLOAT
  check_real<double, 4>(1e-12, 1);
  check_real<double, 8>(1e-12, 1);
  check_real<double, 1024>(1e-9, 1);
  check_real<float, 256>(1e-4, 1);
#endif
  check_real<q31, 512>(1e-8, 0.999);
  check_real<q15, 256>(3e-4, 0.999);
}
TEST(Fft, NothingOverflows) {
  // As loud as can be, and with all of it at one frequency.
  constexpr std::size_t n = 1024;
  for (const int sign : {1, -1}) {
    std::vector<complex<q15>> v(n, complex<q15>{make<q15>(sign), make<q15>(0)});
    reloco::fft<q15, n>::forward(span<complex<q15>>(v.data(), n));
    EXPECT_NEAR(as_double(v.at(0).re), sign, 1e-3);
    for (std::size_t i = 1; i < n; ++i) {
      EXPECT_NEAR(as_double(v.at(i).re), 0, 1e-3);
    }
  }
  // Real samples that are as large as can be in all kinds of rows.
  for (std::size_t period = 1; period <= n; period += period / 8 + 1) {
    std::vector<q15> in;
    std::vector<std::complex<double>> exact;
    double least = 0;
    for (std::size_t i = 0; i < n; ++i) {
      const q15 v = make<q15>(i * 2 / period % 2 == 0 ? 1.0 : -1.0);
      in.push_back(v);
      least += as_double(v) / n;
    }
    std::vector<complex<q15>> out(n / 2 + 1);
    for (const q15 v : in) {
      exact.emplace_back(as_double(v));
    }
    reloco::real_fft<q15, n>::forward(span<const q15>(in.data(), n), span<complex<q15>>(out.data(), out.size()));
    const auto want = slow(exact);
    EXPECT_NEAR(as_double(out.at(0).re), least, 1e-3);
    for (std::size_t k = 0; k < out.size(); ++k) {
      ASSERT_NEAR(as_double(out.at(k).re), want.at(k).real() / n, 1e-3) << period << " " << k;
      ASSERT_NEAR(as_double(out.at(k).im), want.at(k).imag() / n, 1e-3) << period << " " << k;
    }
  }
}
TEST(Fft, ToneIsWhereItBelongs) {
  constexpr std::size_t n = 256;
  static constexpr auto window = reloco::hann_window<q15, n>();
  reloco::array<q15, n> samples{};
  for (std::size_t i = 0; i < n; ++i) {
    samples[i] = make<q15>(0.9 * std::sin(2 * pi * 20.3 * static_cast<double>(i) / n)) * window[i];
  }
  reloco::array<complex<q15>, n / 2 + 1> bins{};
  reloco::real_fft<q15, n>::forward(samples.as_span(), bins.as_span());
  for (std::size_t k = 0; k < bins.size(); ++k) {
    if (k < 18 || k > 22) {
      EXPECT_LT(as_double(reloco::power(bins[k])), as_double(reloco::power(bins[20])) / 100) << k;
    }
  }
  EXPECT_GT(as_double(reloco::power(bins[20])), 0.03);
}
TEST(Fft, ByTheCompiler) {
  constexpr auto spectrum = [] {
    const auto n = [](int v) { return q16::from_int(v); };
    reloco::array<complex<q16>, 4> v{complex<q16>{n(4), n(0)}, complex<q16>{n(8), n(0)}, complex<q16>{n(12), n(0)},
                                     complex<q16>{n(16), n(0)}};
    reloco::fft<q16, 4>::forward(v.as_span());
    return v;
  }();
  static_assert(spectrum[0].re == q16::from_int(10));
  EXPECT_NEAR(as_double(spectrum[1].im), 2.0, 1e-4);
  EXPECT_EQ((complex<int>{1, 2}), (complex<int>{1, 2}));
  EXPECT_NE((complex<int>{1, 2}), (complex<int>{1, 3}));
}
template <typename T> void largest(double divided, double error) {
  std::vector<complex<T>> v(16384);
  v.at(1).re = make<T>(0.75);
  reloco::fft<T, 16384>::forward(span<complex<T>>(v.data(), v.size()));
  EXPECT_NEAR(as_double(v.at(4096).im) * divided, -0.75, error);
  EXPECT_NEAR(as_double(v.at(8192).re) * divided, -0.75, error);
}
TEST(Fft, Largest) {
  largest<q31>(16384, 2e-4);
#ifdef RELOCO_ENABLE_FLOAT
  largest<float>(1, 1e-6);
#endif
}

} // namespace
