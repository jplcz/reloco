// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file audio.hpp
 * @brief Sound: samples from and to the formats of files and devices, mixing, and other sample rates. All in integers,
 * so that a kernel can use it, and in the caller's memory.
 *
 * Samples are signed numbers of 16 or 32 bits, those of the channels one after another: left, right, left, right. In
 * 32 bits the loudest is 2^31, whatever format they came from.
 *
 * @code
 * array<std::int32_t, 960> sum{};                                   // 10 ms of stereo at 48 kHz
 * reloco::mix_into(sum, music, 2, {reloco::unity_gain, 0});         // fades out
 * reloco::mix_mono_into(sum, effect, reloco::unity_gain / 2, reloco::unity_gain); // more to the right
 * reloco::finish_mix(sum, out);                                     // 16 bits; what is too loud is clipped
 *
 * static constexpr auto filter = reloco::make_resample_filter(44100, 48000);
 * reloco::resampler<2> convert(filter);                             // two channels
 * auto [used, made] = convert.run(in, out);                         // frames: samples of all channels
 * @endcode
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "cordic.hpp"
#include "detail/assert.hpp"
#include "fixed_point.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace reloco {

/** @brief How a sample is stored. All are little-endian. */
enum class sample_format : std::uint8_t {
  u8,    ///< 128 is silence.
  s16,   ///< What most devices and files use.
  s24,   ///< Three bytes.
  s32,   ///<
  f32,   ///< Floating point, -1 to 1. Louder ones are clipped, what is no number is silence.
  alaw,  ///< G.711, of telephones: 13 bits in one byte.
  mulaw, ///< The same in North America and Japan: 14 bits.
};
[[nodiscard]] constexpr std::size_t bytes_per_sample(sample_format f) noexcept {
  switch (f) {
  case sample_format::u8:
  case sample_format::alaw:
  case sample_format::mulaw:
    return 1;
  case sample_format::s16:
    return 2;
  case sample_format::s24:
    return 3;
  case sample_format::s32:
  case sample_format::f32:
    break;
  }
  return 4;
}

/** @brief Samples from bytes, as many as @p from has and @p to has room for: their number. Rounded to 16 bits. */
RELOCO_API std::size_t load_samples(sample_format f, span<const std::byte> from, span<std::int16_t> to) noexcept;
/** @brief The same in 32 bits; nothing is lost but from `f32`. */
RELOCO_API std::size_t load_samples(sample_format f, span<const std::byte> from, span<std::int32_t> to) noexcept;
/** @brief Bytes from samples, as many as @p from has and @p to has room for: the number of samples. */
RELOCO_API std::size_t store_samples(sample_format f, span<const std::int16_t> from, span<std::byte> to) noexcept;
RELOCO_API std::size_t store_samples(sample_format f, span<const std::int32_t> from, span<std::byte> to) noexcept;

// ---- mixing -------------------------------------------------------------------------------------------------------

/** @brief As loud as before. Twice of it is 6 dB more, half of it 6 dB less, and 0 is silence. */
inline constexpr std::uint32_t unity_gain = 65536;

/** @brief A gain that goes evenly from one to another: a jump could be heard as a click. */
struct gain_ramp {
  constexpr gain_ramp() noexcept = default;
  constexpr gain_ramp(std::uint32_t all) noexcept : first(all), last(all) {} // NOLINT: a number is a constant gain
  constexpr gain_ramp(std::uint32_t from, std::uint32_t to) noexcept : first(from), last(to) {}
  std::uint32_t first{unity_gain}; ///< Of the first frame.
  std::uint32_t last{unity_gain};  ///< Of the frame after the last one: where the next part begins.
};

/**
 * @brief Adds @p in to @p sum, times @p gain. The sum begins as 0, and can take 32768 voices without harm to any.
 * @p in is no longer than @p sum, and both have @p channels samples in each frame.
 */
RELOCO_API void mix_into(span<std::int32_t> sum, span<const std::int16_t> in, std::size_t channels,
                         gain_ramp gain = {}) noexcept;
/** @brief Adds a voice with one channel to a sum with two; @p sum has two samples for each of @p in. */
RELOCO_API void mix_mono_into(span<std::int32_t> sum, span<const std::int16_t> in, gain_ramp left,
                              gain_ramp right) noexcept;
/** @brief The sum as 16 bits. What is too loud is clipped. @p out is as long as @p sum. */
RELOCO_API void finish_mix(span<const std::int32_t> sum, span<std::int16_t> out) noexcept;

// ---- other rates --------------------------------------------------------------------------------------------------

/**
 * @brief What `resampler` needs to know, for `make_resample_filter` to calculate, best by the compiler. @p Taps samples
 * make a new one: more keep more of the high tones, and take longer. @p Phases are the places between two samples
 * that are calculated in advance.
 */
template <std::size_t Taps = 32, std::size_t Phases = 64> struct resample_filter {
  static_assert(Taps >= 8 && Taps % 2 == 0 && Phases >= 2, "resample_filter: at least 8 taps, an even number");
  std::uint32_t from{1}; ///< The rates, without common factors.
  std::uint32_t to{1};
  array<array<std::int16_t, Taps>, Phases + 1> rows{};
};

namespace detail::audio {

/** @brief The modified Bessel function I0 for the window of Kaiser, of 2 sqrt(@p square), which is at most 7; both
 * with 22 bits behind the point. */
[[nodiscard]] constexpr std::int64_t bessel(std::int64_t square) noexcept {
  RELOCO_ASSERT(square >= 0 && square <= std::int64_t{49} << 20U, "bessel: out of range");
  std::int64_t term = std::int64_t{1} << 22U;
  std::int64_t sum = term;
  for (std::int64_t k = 1; k < 16; ++k) {
    term = term * square / (k * k << 22U);
    sum += term;
  }
  return sum;
}
[[nodiscard]] constexpr std::uint32_t common(std::uint32_t a, std::uint32_t b) noexcept {
  while (b != 0) {
    const std::uint32_t rest = a % b;
    a = b;
    b = rest;
  }
  return a;
}
/** @brief The square of half of the window's parameter, which is 7: what is to be gone is 70 dB lower. */
inline constexpr std::int64_t shape = std::int64_t{49} << 20U;

} // namespace detail::audio

/**
 * @brief The filter that takes sound from @p from samples a second to @p to. What the new rate has no place for is
 * removed; the highest tones that remain are 4.4 / @p Taps of the lower rate below the possible ones. To a much lower
 * rate, there have to be more taps: about 32 times what the rate is divided by.
 */
template <std::size_t Taps = 32, std::size_t Phases = 64>
[[nodiscard]] constexpr resample_filter<Taps, Phases> make_resample_filter(std::uint32_t from,
                                                                           std::uint32_t to) noexcept {
  RELOCO_ASSERT(from > 0 && to > 0, "make_resample_filter: a rate of 0");
  resample_filter<Taps, Phases> out;
  const std::uint32_t factor = detail::audio::common(from, to);
  out.from = from / factor;
  out.to = to / factor;
  // The middle of the edge, in cycles for each sample of the source, with 32 bits behind the point. It is 4.4 / Taps
  // wide.
  const std::uint64_t limit = (std::uint64_t{1} << 31U) * std::min(out.to, out.from) / out.from;
  constexpr std::uint64_t half_width = (std::uint64_t{22} << 32U) / (10 * Taps);
  RELOCO_ASSERT(saturating_product(limit, 3U) > half_width * 4,
                "make_resample_filter: more taps are needed for so low a rate");
  const auto edge = static_cast<std::int64_t>(limit - half_width);
  constexpr std::int64_t whole = detail::audio::bessel(detail::audio::shape);
  constexpr auto phases = static_cast<std::int64_t>(Phases);
  constexpr std::int64_t half = static_cast<std::int64_t>(Taps) / 2 * phases;
  for (std::size_t p = 0; p <= Phases / 2; ++p) {
    array<std::int64_t, Taps> h{};
    std::int64_t total = 0;
    for (std::size_t t = 0; t < Taps; ++t) {
      // How far sample t is from the new one, which is p / Phases after sample Taps / 2 - 1; in 1 / Phases.
      const std::int64_t x = (static_cast<std::int64_t>(t) + 1) * phases - half - static_cast<std::int64_t>(p);
      RELOCO_ASSERT(x > -half && x <= half, "make_resample_filter: a sample outside of the window");
      const std::int64_t window =
          (detail::audio::bessel(detail::audio::shape * (half * half - x * x) / (half * half)) << 22U) / whole;
      h[t] = window * detail::cordic::table_sinc(edge, x, phases).raw() / (std::int64_t{1} << 22U);
      total += h[t];
    }
    // Rounded, each row adds up to 1 exactly: silence with an offset has no tone then.
    std::int32_t left = 32768;
    for (std::size_t t = 0; t < Taps; ++t) {
      const std::int64_t size = (h[t] < 0 ? -h[t] : h[t]) * 32768 + total / 2;
      const auto c = static_cast<std::int32_t>(h[t] < 0 ? -(size / total) : size / total);
      out.rows[p][t] = static_cast<std::int16_t>(c);
      left -= c;
    }
    const std::size_t main = Taps / 2 - 1;
    out.rows[p][main] = static_cast<std::int16_t>(std::min<std::int32_t>(out.rows[p][main] + left, 32767));
    for (std::size_t t = 0; t < Taps && 2 * p != Phases; ++t) { // the other half is the same from the other side
      out.rows[Phases - p][Taps - 1 - t] = out.rows[p][t];
    }
  }
  return out;
}

namespace detail::audio {

/** @brief Where a resampler is. */
struct resample_place {
  std::size_t next{0};      // where the next frame of the source goes
  std::uint32_t at{0};      // how far the next new sample is behind the frame in the middle, in parts of `to`
  std::uint32_t rest{0};    // and in 2^-32 of such a part
  std::int32_t drift{0};    // of `resampler::adjust`
  std::uint64_t missing{1}; // frames of the source that come before the next new one
};
struct resample_progress {
  std::size_t used{0}; ///< Frames of the source.
  std::size_t made{0}; ///< New frames.
};
/** @brief A filter without its size. */
struct RELOCO_POINTER resample_rows {
  span<const std::int16_t> all;
  std::size_t taps{0};
  std::size_t phases{0};
  std::uint32_t from{1};
  std::uint32_t to{1};
};
RELOCO_API resample_progress resample(const resample_rows &filter, resample_place &place, span<std::int16_t> past,
                                      std::size_t channels, span<const std::int16_t> in,
                                      span<std::int16_t> out) noexcept;

} // namespace detail::audio

/**
 * @brief Gives sound another sample rate. The parts of a stream may have any size; the sound comes Taps / 2 samples
 * later than it goes in.
 */
template <std::size_t Channels = 1, std::size_t Taps = 32, std::size_t Phases = 64> class RELOCO_POINTER resampler {
  static_assert(Channels >= 1, "resampler: no channels");

public:
  /** @brief Frames: one sample of each channel. */
  using progress = detail::audio::resample_progress;

  explicit constexpr resampler(const resample_filter<Taps, Phases> &filter RELOCO_LIFETIMEBOUND) noexcept
      : filter_(filter) {}

  /** @brief Takes frames from @p in and puts new ones into @p out, until one of them is used up. */
  progress run(span<const std::int16_t> in, span<std::int16_t> out) noexcept {
    const span<const array<std::int16_t, Taps>> rows = filter_.rows;
    return detail::audio::resample({reloco::as_flattened(rows), Taps, Phases, filter_.from, filter_.to}, place_, past_,
                                   Channels, in, out);
  }

  /** @brief Forgets what came before. To hear the end of a sound, put Taps / 2 frames of silence after it. */
  constexpr void reset() noexcept {
    const std::int32_t drift = place_.drift;
    place_ = {};
    place_.drift = drift;
    past_ = {};
  }

  /**
   * @brief Takes the source as if it ran faster by @p ppb billionths, or slower: for two devices whose clocks do not
   * quite agree, which would fill or drain what is between them. Up to 10 000 000, one percent; it is not heard if it
   * changes a little at a time. `reset` keeps it.
   */
  constexpr void adjust(std::int32_t ppb) noexcept {
    RELOCO_ASSERT(ppb >= -10'000'000 && ppb <= 10'000'000, "resampler: more than one percent");
    place_.drift = ppb;
  }

private:
  const resample_filter<Taps, Phases> &filter_;
  detail::audio::resample_place place_{};
  array<std::int16_t, 2 * Taps * Channels> past_{}; // each frame is there twice, so that any Taps are in a row
};

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "audio.ipp"
#endif

} // namespace reloco
