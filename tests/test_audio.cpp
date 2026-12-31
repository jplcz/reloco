// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// audio.hpp and wav.hpp.

#include <reloco/array.hpp>
#include <reloco/audio.hpp>
#include <reloco/base64.hpp>
#include <reloco/cordic.hpp>
#include <reloco/error.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>
#include <reloco/wav.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <gtest/gtest.h>
#include <limits>
#include <vector>

namespace {

using reloco::array;
using reloco::error;
using reloco::sample_format;
using reloco::span;
using reloco::string_view;
using reloco::unity_gain;
using bytes = std::vector<std::byte>;
using words = std::vector<std::int16_t>;
using numbers = std::vector<std::int32_t>;

constexpr array<sample_format, 7> formats{{sample_format::u8, sample_format::s16, sample_format::s24,
                                           sample_format::s32, sample_format::f32, sample_format::alaw,
                                           sample_format::mulaw}};
template <typename... T> bytes made_of(T... v) { return {static_cast<std::byte>(v)...}; }

/** @brief Puts @p more at the end of @p to. */
template <typename T, typename U> void append(std::vector<T> &to, const U &more) {
  for (const T v : more) {
    to.push_back(v);
  }
}
std::int32_t first32(sample_format f, const bytes &b) {
  array<std::int32_t, 1> out{};
  EXPECT_EQ(load_samples(f, b, out.as_span()), 1U);
  return out[0];
}
bytes stored(sample_format f, std::int32_t v) {
  bytes out(bytes_per_sample(f));
  const array<std::int32_t, 1> in{{v}};
  EXPECT_EQ(store_samples(f, in.as_span(), out), 1U);
  return out;
}
/** @brief A tone: @p step is the part of a circle between two samples, in 2^-32. */
words tone(std::size_t frames, std::uint32_t step, std::int32_t size) {
  words out(frames);
  std::uint32_t at = 0;
  for (auto &v : out) {
    v = static_cast<std::int16_t>(std::int64_t{reloco::sin_cos(reloco::angle32::from_raw(at)).sin.raw()} * size >> 30U);
    at += step;
  }
  return out;
}

} // namespace

TEST(Audio, Formats) {
  constexpr std::int32_t most = std::numeric_limits<std::int32_t>::max();
  constexpr std::int32_t least = std::numeric_limits<std::int32_t>::min();
  EXPECT_EQ(first32(sample_format::u8, made_of(0x80)), 0);
  EXPECT_EQ(first32(sample_format::u8, made_of(0)), least);
  EXPECT_EQ(first32(sample_format::s16, made_of(0x34, 0x92)), -0x6DCC0000);
  EXPECT_EQ(first32(sample_format::s24, made_of(1, 2, 0x83)), least + 0x03020100);
  EXPECT_EQ(first32(sample_format::s32, made_of(1, 2, 3, 4)), 0x04030201);
  // 0.5, -1, 1.5, not a number, infinity, 2^-31 and half of that
  EXPECT_EQ(first32(sample_format::f32, made_of(0, 0, 0, 0x3F)), 1 << 30U);
  EXPECT_EQ(first32(sample_format::f32, made_of(0, 0, 0x80, 0xBF)), least);
  EXPECT_EQ(first32(sample_format::f32, made_of(0, 0, 0xC0, 0x3F)), most);
  EXPECT_EQ(first32(sample_format::f32, made_of(0, 0, 0xC0, 0x7F)), 0);
  EXPECT_EQ(first32(sample_format::f32, made_of(0, 0, 0x80, 0xFF)), least);
  EXPECT_EQ(first32(sample_format::f32, made_of(0, 0, 0, 0x30)), 1);
  EXPECT_EQ(first32(sample_format::f32, made_of(0, 0, 0x80, 0x2F)), 0);
  // G.711: the loudest and the quietest codes.
  EXPECT_EQ(first32(sample_format::alaw, made_of(0xAA)), 32256 * 65536);
  EXPECT_EQ(first32(sample_format::alaw, made_of(0x55)), -8 * 65536);
  EXPECT_EQ(first32(sample_format::mulaw, made_of(0x00)), -32124 * 65536);
  EXPECT_EQ(first32(sample_format::mulaw, made_of(0xFF)), 0);

  EXPECT_EQ(stored(sample_format::u8, most), made_of(0xFF));
  EXPECT_EQ(stored(sample_format::u8, -(1 << 23U)), made_of(0x80)); // half of a step is rounded up
  EXPECT_EQ(stored(sample_format::s16, 0x7FFF8000), made_of(0xFF, 0x7F));
  EXPECT_EQ(stored(sample_format::s24, 0x01020380), made_of(4, 2, 1));
  EXPECT_EQ(stored(sample_format::f32, -(1 << 30U)), made_of(0, 0, 0, 0xBF));
  EXPECT_EQ(stored(sample_format::f32, least), made_of(0, 0, 0x80, 0xBF));
  EXPECT_EQ(stored(sample_format::f32, most), made_of(0, 0, 0x80, 0x3F));
}

TEST(Audio, FormatsBothWays) {
  numbers in;
  std::uint32_t x = 1;
  for (std::size_t i = 0; i < 3000; ++i) {
    x = x * 1664525U + 1013904223U;
    in.push_back(static_cast<std::int32_t>(x) >> (i % 31));
  }
  in.push_back(std::numeric_limits<std::int32_t>::min());
  in.push_back(std::numeric_limits<std::int32_t>::max());
  for (const sample_format f : formats) {
    bytes packed(in.size() * bytes_per_sample(f));
    ASSERT_EQ(store_samples(f, span<const std::int32_t>(in), packed), in.size());
    numbers out(in.size());
    ASSERT_EQ(load_samples(f, packed, span<std::int32_t>(out)), in.size());
    bytes again(packed.size());
    ASSERT_EQ(store_samples(f, span<const std::int32_t>(out), again), in.size());
    numbers same(in.size()); // mu-law has two zeros
    ASSERT_EQ(load_samples(f, again, span<std::int32_t>(same)), in.size());
    EXPECT_TRUE(same == out) << static_cast<int>(f);
    for (std::size_t i = 0; i < in.size(); ++i) {
      const std::int64_t off = std::abs(std::int64_t{in.at(i)} - out.at(i));
      const std::int64_t size = std::abs(std::int64_t{in.at(i)});
      const std::int64_t allowed = f == sample_format::u8     ? 1 << 24U
                                   : f == sample_format::s16  ? 1 << 16U
                                   : f == sample_format::s24  ? 1 << 8U
                                   : f == sample_format::s32  ? 0
                                   : f == sample_format::f32  ? 64
                                   : f == sample_format::alaw ? size / 32 + (9 << 16U)
                                                              : size / 32 + (5 << 16U);
      ASSERT_LE(off, allowed) << static_cast<int>(f) << " " << in.at(i);
    }
    // 16 bits: the same as by way of 32.
    words half(in.size());
    ASSERT_EQ(load_samples(f, packed, span<std::int16_t>(half)), in.size());
    bytes third(packed.size());
    ASSERT_EQ(store_samples(f, span<const std::int16_t>(half), third), in.size());
    if (f != sample_format::s24 && f != sample_format::s32 && f != sample_format::f32) {
      ASSERT_EQ(load_samples(f, third, span<std::int32_t>(same)), in.size());
      EXPECT_TRUE(same == out) << static_cast<int>(f);
    }
  }
  array<std::int16_t, 4> few{};
  const bytes eight(8);
  EXPECT_EQ(load_samples(sample_format::s24, eight, few.as_span()), 2U);
}

TEST(Audio, Mixing) {
  numbers sum(4);
  const words loud{30000, -30000, 32767, -32768};
  reloco::mix_into(sum, loud, 1);
  reloco::mix_into(sum, loud, 1, unity_gain / 2);
  EXPECT_EQ(sum, (numbers{45000, -45000, 49151, -49152}));
  words out(4);
  reloco::finish_mix(sum, out);
  EXPECT_EQ(out, (words{32767, -32768, 32767, -32768}));

  // Evenly down to nothing, and both channels of a frame alike.
  const words steady(8, 1000);
  numbers faded(8);
  reloco::mix_into(faded, steady, 2, {unity_gain, 0});
  EXPECT_EQ(faded, (numbers{1000, 1000, 750, 750, 500, 500, 250, 250}));

  numbers stereo(4);
  mix_mono_into(stereo, span<const std::int16_t>(loud).first(2), unity_gain, 0);
  EXPECT_EQ(stereo, (numbers{30000, 0, -30000, 0}));

  const words one{1};
  numbers full(1, std::numeric_limits<std::int32_t>::max());
  reloco::mix_into(full, one, 1);
  EXPECT_EQ(full.at(0), std::numeric_limits<std::int32_t>::max());
}

TEST(Audio, ResamplerKeepsTonesAndSilence) {
  static constexpr auto up = reloco::make_resample_filter(44100, 48000);
  static constexpr auto down = reloco::make_resample_filter(48000, 44100);
  static_assert(up.from == 147 && up.to == 160);
  for (const auto &rows : {up.rows, down.rows}) {
    for (const auto &row : rows) {
      std::int32_t total = 0;
      for (const std::int16_t v : row) {
        total += v;
      }
      EXPECT_NEAR(total, 32768, 1);
    }
  }
  // 1 kHz there and back, in parts of odd sizes, is what it was, but later.
  constexpr std::uint32_t khz = 97391549U; // 2^32 / 44.1
  const words in = tone(6000, khz, 20000);
  const auto convert = [](const auto &filter, const words &from) {
    reloco::resampler<1> r(filter);
    words out;
    array<std::int16_t, 37> part{};
    std::size_t size = 1;
    for (std::size_t at = 0; at < from.size();) {
      size = size * 7 % 101 + 1;
      const auto p = r.run(span<const std::int16_t>(from).subspan(at, std::min(size, from.size() - at)), part);
      at += p.used;
      append(out, part.as_span().first(p.made));
    }
    return out;
  };
  const words middle = convert(up, in);
  EXPECT_NEAR(static_cast<int>(middle.size()), 6000 * 160 / 147, 2);
  const words back = convert(down, middle);
  // Late by 16 frames of 44.1 kHz and 16 of 48 kHz: 30.7 of 44.1 kHz.
  const words late = tone(6000, khz, 20000);
  std::int64_t worst = 0;
  for (std::size_t i = 200; i < 5800; ++i) {
    const std::uint32_t phase =
        static_cast<std::uint32_t>(i) * khz - 30U * khz - static_cast<std::uint32_t>(std::uint64_t{khz} * 7 / 10);
    const std::int64_t want = std::int64_t{reloco::sin_cos(reloco::angle32::from_raw(phase)).sin.raw()} * 20000 >> 30U;
    worst = std::max(worst, std::abs(want - back.at(i)));
  }
  EXPECT_LE(worst, 12);
}

TEST(Audio, ResamplerFollowsAClock) {
  static constexpr auto filter = reloco::make_resample_filter(48000, 48000);
  constexpr std::uint32_t khz = 89478485U; // 2^32 / 48
  // The source has 1.001 kHz where there should be 1: it runs too fast by 1000 millionths, or as much too slowly.
  for (const std::int32_t ppm : {1000, -1000}) {
    const auto played = static_cast<std::uint32_t>(std::int64_t{khz} * 1'000'000 / (1'000'000 + ppm));
    const words in = tone(48'000, played, 20000);
    reloco::resampler<1> r(filter);
    r.adjust(ppm * 1000);
    words out(50'000);
    const auto p = r.run(in, out);
    EXPECT_EQ(p.used, 48'000U);
    EXPECT_NEAR(static_cast<int>(p.made), 48'000 - ppm * 48 / 1000, 2);
    std::int64_t worst = 0;
    for (std::size_t i = 100; i < 47'900; ++i) { // 16 frames of the source later, which are nearly as many here
      const auto late =
          static_cast<std::uint32_t>(std::uint64_t{khz} * 16 * 1'000'000 / static_cast<std::uint64_t>(1'000'000 + ppm));
      const std::uint32_t phase = static_cast<std::uint32_t>(i) * khz - late;
      const std::int64_t want =
          std::int64_t{reloco::sin_cos(reloco::angle32::from_raw(phase)).sin.raw()} * 20000 >> 30U;
      worst = std::max(worst, std::abs(want - out.at(i)));
    }
    EXPECT_LE(worst, 16);
  }
}

TEST(Audio, ResamplerChannels) {
  static constexpr auto filter = reloco::make_resample_filter<16, 16>(3, 2);
  const words left = tone(300, 100000000U, 9000);
  const words right = tone(300, 33000000U, 15000);
  words both;
  for (std::size_t i = 0; i < 300; ++i) {
    both.push_back(left.at(i));
    both.push_back(right.at(i));
  }
  const auto run = [](auto &r, const words &in) {
    words out(1000);
    const auto p = r.run(in, out);
    out.resize(p.made);
    return out;
  };
  reloco::resampler<1, 16, 16> one(filter);
  const words a = run(one, left);
  one.reset();
  const words b = run(one, right);
  reloco::resampler<2, 16, 16> two(filter);
  words ab(1000);
  const auto p = two.run(both, ab);
  EXPECT_EQ(p.used, 300U);
  ASSERT_EQ(p.made, a.size());
  ASSERT_EQ(a.size(), 200U);
  for (std::size_t i = 0; i < a.size(); ++i) {
    ASSERT_EQ(ab.at(2 * i), a.at(i));
    ASSERT_EQ(ab.at(2 * i + 1), b.at(i));
  }
}

TEST(Wav, AdpcmAsOthersReadIt) {
  bytes file(200);
  const std::size_t size =
      reloco::base64_decode("UklGRv////9XQVZFZm10IBQAAAARAAIAQB8AAIA+AABAAAQAAgA5AGRhdGH/////"
                            "nv8AACETAAB3d3d3d3d3cwUYiNtnEpHKDAgICL+AgIAICAgIgIAIgAgICAiACIAICICACAiACICACIAIgAgIgA==",
                            file)
          .value();
  file.resize(size);
  const auto info = reloco::read_wav_info(file);
  ASSERT_TRUE(info);
  EXPECT_TRUE(info->is_adpcm());
  EXPECT_EQ(info->block, 64U);
  EXPECT_EQ(info->block_frames, 57U);
  EXPECT_EQ(info->channels, 2U);
  EXPECT_EQ(info->rate, 8000U);
  EXPECT_EQ(info->bytes_for(100), 64U);
  words out(114);
  ASSERT_EQ(info->load(span<const std::byte>(file).subspan(info->data_at), out).value(), 114U);
  const words want{-98,  4897,  -87,  4908,  -57,   4938,  6,     5001, 142,   5137,  435,   5430,  1066,  6061,  2423,
                   6694, 5333,  7927, 9906,  10571, 10514, 15485, 9961, 18833, 11470, 20658, 11013, 22318, 10598, 20809,
                   7952, 18522, 4173, 14780, -356,  7232,  252,   -318, -301,  662,   202,   -229,  -255,  581,   160,
                   -155, -218,  514,  125,   -94,   -187,  459,   97,   -44,   -161,  413,   73,    -2,    -140,  -380,
                   54,   -37,   -122, 275,   38,    -9,    -107,  249,  25,    15,    -95,   -198,  14,    -4,    -85,
                   172,  5,     12,   -77,   -133,  -3,    -1,    -71,  -121,  -10,   -12,   46,    87,    -5,    -3,
                   41,   -85,   -1,   -11,   -39,   57,    -5,    -4,   26,    52,    -2,    1,     -28,   -45,   -5,
                   -3,   16,    -41,  -3,    -7,    -20,   24,    -4,   -4};
  EXPECT_EQ(out, want);
}

TEST(Wav, AdpcmBothWays) {
  words in;
  const words a = tone(505, 90000000U, 20000);
  const words b = tone(505, 7000000U, 3000);
  for (std::size_t i = 0; i < 505; ++i) {
    in.push_back(a.at(i));
    in.push_back(b.at(i));
  }
  array<reloco::ima_adpcm_state, 2> states{};
  EXPECT_EQ(reloco::ima_adpcm_block_size(505, 2), 512U);
  EXPECT_EQ(reloco::ima_adpcm_block_frames(512, 2), 505U);
  bytes block(512);
  words out(1010);
  for (int pass = 0; pass < 2; ++pass) { // the second time it knows how loud it is
    ASSERT_EQ(write_ima_adpcm_block(in, states, block).value(), 512U);
    ASSERT_EQ(reloco::read_ima_adpcm_block(block, 2, out).value(), 1010U);
    EXPECT_EQ(states[0].sample, out.at(1008));
    EXPECT_EQ(states[1].sample, out.at(1009));
  }
  for (std::size_t i = 0; i < in.size(); ++i) {
    ASSERT_NEAR(in.at(i), out.at(i), i % 2 == 0 ? 2500 : 300) << i;
  }
  EXPECT_EQ(write_ima_adpcm_block(span<const std::int16_t>(in).first(1008), states, block).error(),
            error::invalid_argument);
  EXPECT_EQ(write_ima_adpcm_block(in, states, span<std::byte>(block).first(511)).error(), error::capacity_exceeded);
  EXPECT_EQ(reloco::read_ima_adpcm_block(block, 2, span<std::int16_t>(out).first(1009)).error(),
            error::capacity_exceeded);
  block.at(6) = std::byte{89}; // no such step
  EXPECT_EQ(reloco::read_ima_adpcm_block(block, 2, out).error(), error::bad_message);
}

TEST(Wav, HeadersAreReadBack) {
  for (const sample_format f : formats) {
    bytes file(reloco::wav_header_size + 100);
    const auto size = reloco::write_wav_header({44100, 3, f}, 7, file);
    ASSERT_TRUE(size);
    EXPECT_EQ(*size, f <= sample_format::s32 ? 44U : 58U);
    file.resize(reloco::checked_add<std::size_t>(*size, 21 * bytes_per_sample(f)).value());
    for (std::size_t n = 4; n < *size; ++n) {
      const auto part = reloco::read_wav_info(span<const std::byte>(file).first(n));
      ASSERT_FALSE(part);
      ASSERT_EQ(part.error(), error::out_of_bounds) << n;
    }
    const auto info = reloco::read_wav_info(file);
    ASSERT_TRUE(info);
    EXPECT_EQ(info->data_at, *size);
    EXPECT_EQ(info->rate, 44100U);
    EXPECT_EQ(info->channels, 3U);
    EXPECT_EQ(info->format, f);
    EXPECT_EQ(info->frames, 7U);
    EXPECT_FALSE(info->is_adpcm());
    EXPECT_EQ(info->bytes_for(2), 6 * bytes_per_sample(f));
    EXPECT_EQ(info->bytes_for(100), 21 * bytes_per_sample(f));
    words out(21);
    EXPECT_EQ(info->load(span<const std::byte>(file).subspan(*size), out).value(), 21U);
    EXPECT_EQ(info->load(span<const std::byte>(file).subspan(*size), span<std::int16_t>(out).first(20)).error(),
              error::capacity_exceeded);
  }
  bytes file(reloco::wav_header_size);
  ASSERT_EQ(reloco::write_wav_header({8000, 1, sample_format::s16, 256}, 600, file).value(), 60U);
  const auto info = reloco::read_wav_info(file);
  ASSERT_TRUE(info);
  EXPECT_EQ(info->frames, 600U); // not those of the whole last block
  EXPECT_EQ(info->data_size, 512U);
  EXPECT_EQ(reloco::write_wav_header({8000, 0}, 1, file).error(), error::invalid_argument);
  EXPECT_EQ(reloco::write_wav_header({8000, 2}, 1U << 30U, file).error(), error::message_too_large);
  EXPECT_EQ(reloco::write_wav_header({8000, 2}, 1, span<std::byte>(file).first(43)).error(), error::capacity_exceeded);
}

TEST(Wav, OtherChunksAndNonsense) {
  bytes file(44);
  ASSERT_TRUE(reloco::write_wav_header({48000, 2}, 0, file));
  bytes other;
  append(other, span<const std::byte>(file).first(12));
  for (const char c : string_view("LIST\3\0\0\0abc\0", 12)) { // of an odd size: a byte is left out
    other.push_back(static_cast<std::byte>(c));
  }
  append(other, span<const std::byte>(file).subspan(12));
  const auto info = reloco::read_wav_info(other);
  ASSERT_TRUE(info);
  EXPECT_EQ(info->data_at, 56U);
  bytes wrong = file;
  wrong.at(20) = std::byte{0x55}; // MP3 in a WAV file
  EXPECT_EQ(reloco::read_wav_info(wrong).error(), error::unsupported_operation);
  wrong = file;
  wrong.at(8) = std::byte{'X'};
  EXPECT_EQ(reloco::read_wav_info(wrong).error(), error::bad_message);
  wrong = file;
  wrong.at(22) = std::byte{0}; // no channels
  EXPECT_EQ(reloco::read_wav_info(wrong).error(), error::bad_message);
  bytes none;
  append(none, span<const std::byte>(file).first(12));
  append(none, span<const std::byte>(file).subspan(36)); // sound, but not of what kind
  EXPECT_EQ(reloco::read_wav_info(none).error(), error::bad_message);
}
