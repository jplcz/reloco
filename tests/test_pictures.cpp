// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// png.hpp, qoi.hpp, and the conversions of pictures. The samples were made for these tests, and their pixels checked
// with libpng.

#include <reloco/array.hpp>
#include <reloco/base64.hpp>
#include <reloco/color_math.hpp>
#include <reloco/crc.hpp>
#include <reloco/error.hpp>
#include <reloco/indexed_picture.hpp>
#include <reloco/picture.hpp>
#include <reloco/pixel_convert.hpp>
#include <reloco/png.hpp>
#include <reloco/qoi.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>
#include <reloco/yuv.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <gtest/gtest.h>
#include <limits>
#include <vector>

namespace {

using reloco::array;
using reloco::color;
using reloco::error;
using reloco::picture;
using reloco::picture_format;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

/** All of them. */
constexpr array<picture_format, reloco::picture_format_count> formats = [] {
  array<picture_format, reloco::picture_format_count> all{};
  for (std::size_t i = 0; i < all.size(); ++i) {
    all[i] = static_cast<picture_format>(i);
  }
  return all;
}();

struct RELOCO_POINTER sample {
  string_view name;
  std::uint32_t width;
  std::uint32_t height;
  std::uint32_t crc; // of the pixels as rgba8
  string_view file;  // in base64
};
constexpr array<sample, 10> samples{{
    {"gray 1 bit", 9, 3, 0xC4653D3C,
     "iVBORw0KGgoAAAANSUhEUgAAAAkAAAADAQAAAABpcRjbAAAABGdBTUEAALGPC/xhBQAAAAJ0Uk5TAAB2k804AAAAEUlEQVR4nGM0"
     "9WYpvMUQyQAACi4CKsWZz4oAAAAASUVORK5CYII="},
    {"gray 2 bits, interlaced", 9, 7, 0x65931FEC,
     "iVBORw0KGgoAAAANSUhEUgAAAAkAAAAHAgAAAAHCRxCLAAAABGdBTUEAALGPC/xhBQAAAC1JREFUeJxjNmBwYD7AbMD4gEHjABMv"
     "A4sQUx3DN8a7jNGbNzH/fzGPpbzwDQCjogvNabkhXAAAAABJRU5ErkJggg=="},
    {"gray 16 bits", 5, 3, 0xAEE19031,
     "iVBORw0KGgoAAAANSUhEUgAAAAUAAAADEAAAAAAuzUZnAAAABGdBTUEAALGPC/xhBQAAAAJ0Uk5TqGxUSdaqAAAAKklEQVR4nGMw"
     "jhPt93qfq/dIkCXwXkNnXO37zseMTAsjlBTbtl/W2L4FAN7DDlGzV0DlAAAAAElFTkSuQmCC"},
    {"colours", 5, 4, 0xE5B8CF5B,
     "iVBORw0KGgoAAAANSUhEUgAAAAUAAAAECAIAAADJUWIXAAAABGdBTUEAALGPC/xhBQAAABVJREFUeJwViUEKgDAMBEl2N7VgrEWo"
     "F/3/o/AtnAAAABVJREFUN42XYYZxayf32XL1eR/XA/UMQWTBf0NLtQAAABRJREFUCWw5wGC1KIaN9f4Kc0PtD0fqAelKIq3bAAAA"
     "AElFTkSuQmCC"},
    {"colours, 16 bits, one transparent", 4, 3, 0xE90E5D80,
     "iVBORw0KGgoAAAANSUhEUgAAAAQAAAADEAIAAABrBuXSAAAABGdBTUEAALGPC/xhBQAAAAZ0Uk5TCwsSEhka8GF+KwAAAD9JREFU"
     "eJwdhQEOgCAMxObuNoTgZAmJ8f8fFWyTVkTKGTes9Uz3K+asbeTzwkptPUgqjeDG6LtY7gCK4z/X9QNcgQH4kOthuwAAAABJRU5E"
     "rkJggg=="},
    {"palette 4 bits, interlaced, in parts", 11, 9, 0xC3D8303F,
     "iVBORw0KGgoAAAANSUhEUgAAAAsAAAAJBAMAAAFhTfuIAAAABGdBTUEAALGPC/xhBQAAACdQTFRFFY+1nglFz+hhDIh5SBg75De8"
     "J2Vm84NbBfESW3OLsVHJcizSxkLmhaBf2AAAAAh0Uk5TZAPAr+2naDKs4JKhAAAAFklEQVR4nAFMALP/AroBMADAA8ADgXACtRAB"
     "2jUJoQAAABZJREFUQDADN60DARFdBDEl0QOy+EgC31NABOBQPuIAAAAWSURBVHhqnQOIKPUCB35gAGwHkJpmkABruXcCSE8cAAAA"
     "FUlEQVR4GMACXu7J3BLQBNuWMmBn0InwGy2aHk6BAAAAAElFTkSuQmCC"},
    {"palette 2 bits", 5, 3, 0xDC8DE9C3,
     "iVBORw0KGgoAAAANSUhEUgAAAAUAAAADAgMAAAAmWC1rAAAABGdBTUEAALGPC/xhBQAAAAxQTFRFEVirR/BM4fwsceCUsbX94AAA"
     "AAJ0Uk5Tg58GjYhlAAAAEUlEQVR4nGM8tY1B4QDzamcAEJ4DU4IyvtIAAAAASUVORK5CYII="},
    {"gray and alpha", 3, 3, 0xB952B919,
     "iVBORw0KGgoAAAANSUhEUgAAAAMAAAADCAQAAAD8IX00AAAABGdBTUEAALGPC/xhBQAAAB5JREFUeJxjyZp978O228xz35bG9zUz"
     "pyhO2XDxPwB7GAt3DY28tAAAAABJRU5ErkJggg=="},
    {"all, interlaced", 6, 5, 0x64ED8727,
     "iVBORw0KGgoAAAANSUhEUgAAAAYAAAAFCAYAAAERX61wAAAABGdBTUEAALGPC/xhBQAAAEdJREFUeJwBgwB8/wPOiX7yAQsSY08C"
     "a78GFCvPYa4E86I3YgLFG5gBA2MxRHoAxrUDTkhNGwH8Qa3e2s7YZJ73DGIDxQ0uV9qwha1GSEe0AAAAR0lEQVRC9teMAWZc0Oju"
     "1De9MF80rAG1ff81SsGBMODNQG5yXa+b9A9C7lwqshMANgwT9kthXjpoWFCQMB9E7Ccxp8jv2rXcRzY6TX4En3gAAAAASUVORK5C"
     "YII="},
    {"all, 16 bits", 3, 2, 0x33C0DF67,
     "iVBORw0KGgoAAAANSUhEUgAAAAMAAAACEAYAAADN5LpZAAAABGdBTUEAALGPC/xhBQAAAD1JREFUeJwBMgDN/wOad/ALM6QFbGnb"
     "oVxdhImNPvqgxjMyio8DEO+vUa4m/I7kCx3iLMdH7Leqw7rd1xaWVrcZXv5bih0AAAAASUVORK5CYII="},
}};

bytes file_of(const sample &s) {
  bytes file(reloco::base64_decoded_max_size(s.file.size()));
  const auto n = reloco::base64_decode(s.file, file);
  EXPECT_TRUE(n);
  file.resize(n ? *n : 0);
  return file;
}
bool same(span<const std::byte> a, span<const std::byte> b) noexcept {
  return string_view::from_bytes(a) == string_view::from_bytes(b);
}
/** @brief The pixels of @p p in format @p f, one at a time. */
bytes as(const picture &p, picture_format f) {
  const std::size_t from = bytes_per_pixel(p.format);
  const std::size_t to = bytes_per_pixel(f);
  bytes out(p.width * std::size_t{p.height} * to);
  std::size_t at = 0;
  for (std::uint32_t y = 0; y < p.height; ++y) {
    for (std::size_t x = 0; x < p.width; ++x) {
      array<color, 1> c{};
      load_pixels(p.row(y).subspan(x * from, from), p.format, c);
      store_pixels(c, span<std::byte>(out).subspan(at, to), f);
      at += to;
    }
  }
  return out;
}

bool same_as(span<const std::byte> pixels, const picture &p, picture_format f) {
  const bytes want = as(p, f);
  return same(pixels, want);
}

TEST(Png, ReadsAllKinds) {
  std::vector<reloco::inflate_workspace> work(1); // too large for the stack
  for (const sample &s : samples) {
    const bytes file = file_of(s);
    const auto png = reloco::png_reader::open(file);
    ASSERT_TRUE(png);
    EXPECT_EQ(png->width(), s.width);
    EXPECT_EQ(png->height(), s.height);
    bytes first(png->room(picture_format::rgba8));
    const auto rgba = png->read(picture_format::rgba8, first, work.at(0));
    ASSERT_TRUE(rgba);
    EXPECT_EQ(reloco::crc32::compute(rgba->pixels), s.crc) << s.crc;
    for (const picture_format f : formats) {
      bytes memory(png->room(f));
      const auto p = png->read(f, memory, work.at(0));
      ASSERT_TRUE(p);
      EXPECT_TRUE(p->is_valid() && p->width == s.width && p->height == s.height && p->format == f);
      EXPECT_TRUE(same_as(p->pixels, *rgba, f)) << static_cast<int>(f);
      bytes small(memory.size() - 1);
      const auto none = png->read(f, small, work.at(0));
      EXPECT_EQ(none.error(), error::capacity_exceeded);
    }
  }
}

TEST(Png, DamagedFiles) {
  std::vector<reloco::inflate_workspace> work(1); // too large for the stack
  const bytes good = file_of(samples[5]);
  for (std::size_t i = 0; i < good.size(); ++i) {
    EXPECT_FALSE(reloco::png_reader::open(span<const std::byte>(good).first(i))) << i;
    bytes bad = good;
    bad.at(i) ^= std::byte{0x10};
    EXPECT_FALSE(reloco::png_reader::open(bad)) << i; // every byte is under a checksum, but for the lengths
  }
  // A picture of 2^31 - 1 by 2^31 - 1 pixels, in 61 bytes.
  bytes huge(13);
  const span<std::byte> h(huge);
  reloco::detail::png::store32(h, 0x7FFFFFFF);
  reloco::detail::png::store32(h.subspan(4), 0x7FFFFFFF);
  h[8] = std::byte{16};
  h[9] = std::byte{6};
  bytes file(8 + 12 + 13 + 12 + 12);
  const span<std::byte> f(file);
  f.first(8).copy_from(span<const std::byte>(good).first(8));
  f.subspan(16, 13).copy_from(h);
  std::size_t end = reloco::detail::png::close_chunk(f, 8, reloco::detail::png::ihdr, 13);
  end = reloco::detail::png::close_chunk(f, end, reloco::detail::png::idat, 0);
  end = reloco::detail::png::close_chunk(f, end, reloco::detail::png::iend, 0);
  EXPECT_EQ(end, file.size());
  const auto png = reloco::png_reader::open(file);
  ASSERT_TRUE(png);
  EXPECT_GE(png->room(picture_format::gray8), std::numeric_limits<std::size_t>::max() / 8);
  bytes memory(100);
  const auto p = png->read(picture_format::gray8, memory, work.at(0));
  EXPECT_EQ(p.error(), error::capacity_exceeded);
}

/** Smooth in one part, wild in another, flat in the third, and not all of it opaque. */
bytes pattern(std::uint32_t width, std::uint32_t height, picture_format f, std::size_t stride) {
  bytes b(stride * height);
  const std::size_t step = bytes_per_pixel(f);
  std::uint32_t wild = 1;
  for (std::size_t y = 0; y < height; ++y) {
    for (std::size_t i = 0; i < width * step; ++i) {
      wild = wild * 1103515245U + 12345U;
      const std::size_t x = i / step;
      const std::size_t v = x < width / 3 ? x * 2 + y + i % step : x < 2 * std::size_t{width} / 3 ? wild >> 16U : 7;
      b.at(y * stride + i) = static_cast<std::byte>(v);
    }
  }
  return b;
}

TEST(Png, WritesWhatItReads) {
  std::vector<reloco::inflate_workspace> work(1); // too large for the stack
  std::vector<reloco::basic_deflate_workspace<10>> pack(1);
  for (const picture_format f : formats) {
    for (const std::uint32_t width : {1U, 2U, 31U, 100U}) {
      const std::size_t stride = width * bytes_per_pixel(f) + 3;
      const bytes pixels = pattern(width, 20, f, stride);
      picture p;
      p.pixels = pixels;
      p.width = width;
      p.height = 20;
      p.format = f;
      p.stride = stride;
      bytes out(png_bound(p));
      bytes scratch(png_scratch(p));
      const auto n = write_png(p, out, scratch, pack.at(0));
      ASSERT_TRUE(n);
      const auto png = reloco::png_reader::open(span<const std::byte>(out).first(*n));
      ASSERT_TRUE(png);
      EXPECT_EQ(png->has_alpha(), has_alpha(f));
      EXPECT_EQ(png->is_gray(), is_gray(f));
      bytes memory(png->room(f));
      const auto back = png->read(f, memory, work.at(0));
      ASSERT_TRUE(back);
      EXPECT_TRUE(same_as(back->pixels, p, f)) << width << ' ' << static_cast<int>(f);
      bytes less(*n - 1);
      EXPECT_EQ(write_png(p, less, scratch, pack.at(0)).error(), error::capacity_exceeded);
      scratch.resize(scratch.size() - 1);
      EXPECT_EQ(write_png(p, out, scratch, pack.at(0)).error(), error::capacity_exceeded);
      p.height = 21;
      EXPECT_EQ(write_png(p, out, scratch, pack.at(0)).error(), error::invalid_argument);
      reloco::qoi_workspace q;
      EXPECT_EQ(write_qoi(p, out, q).error(), error::invalid_argument);
    }
  }
}

TEST(Qoi, WritesWhatItReads) {
  reloco::qoi_workspace work;
  for (const picture_format f : formats) {
    for (const std::uint32_t width : {1U, 2U, 31U, 300U}) {
      const std::size_t stride = width * bytes_per_pixel(f);
      const bytes pixels = pattern(width, 20, f, stride);
      picture p;
      p.pixels = pixels;
      p.width = width;
      p.height = 20;
      p.format = f;
      bytes out(qoi_bound(p));
      const auto n = write_qoi(p, out, work);
      ASSERT_TRUE(n);
      const auto file = span<const std::byte>(out).first(*n);
      const auto info = reloco::read_qoi_info(file);
      ASSERT_TRUE(info);
      EXPECT_EQ(info->alpha, has_alpha(f));
      EXPECT_EQ(info->room(f), pixels.size());
      bytes memory(info->room(f));
      const auto back = read_qoi(file, f, memory, work);
      ASSERT_TRUE(back);
      EXPECT_TRUE(same_as(back->pixels, p, f)) << width << ' ' << static_cast<int>(f);
      for (std::size_t i = 0; i < file.size(); i += 1 + file.size() / 50) {
        EXPECT_FALSE(read_qoi(file.first(i), f, memory, work)) << i;
        bytes less(i);
        EXPECT_FALSE(write_qoi(p, less, work)) << i;
      }
      memory.resize(memory.size() - 1);
      const auto none = read_qoi(file, f, memory, work);
      EXPECT_EQ(none.error(), error::capacity_exceeded);
    }
  }
}

TEST(Qoi, KnownFile) {
  reloco::qoi_workspace work;
  // 3 by 1: the first colour again, one that is a little different, and one that is not.
  constexpr array<std::uint8_t, 12> pixels{{0, 0, 0, 255, 1, 0, 255, 255, 200, 100, 50, 9}};
  constexpr array<std::uint8_t, 29> file{
      {'q', 'o', 'i', 'f', 0, 0, 0, 3, 0, 0, 0, 1, 4, 0, 0xC0, 0x79, 0xFF, 200, 100, 50, 9, 0, 0, 0, 0, 0, 0, 0, 1}};
  picture p;
  p.pixels = pixels.as_span().as_bytes();
  p.width = 3;
  p.height = 1;
  array<std::byte, 64> out{};
  const auto n = write_qoi(p, out, work);
  ASSERT_TRUE(n);
  EXPECT_TRUE(same(span<const std::byte>(out).first(*n), file.as_span().as_bytes()));
}

TEST(Picture, IsValid) {
  constexpr array<std::byte, 30> memory{};
  picture p;
  p.pixels = memory;
  p.format = picture_format::rgb8;
  p.width = 3;
  p.height = 3;
  EXPECT_TRUE(p.is_valid());
  p.stride = 10;
  EXPECT_TRUE(p.is_valid());
  p.stride = 11;
  EXPECT_FALSE(p.is_valid());
  p.stride = 8;
  EXPECT_FALSE(p.is_valid());
  p.stride = 0;
  p.height = 4;
  EXPECT_FALSE(p.is_valid());
  p.height = 0;
  EXPECT_FALSE(p.is_valid());
  p.height = 0xFFFFFFFF;
  p.width = 0xFFFFFFFF;
  EXPECT_FALSE(p.is_valid());
}

TEST(Picture, KnownPixels) {
  struct known {
    picture_format format;
    array<std::uint8_t, 4> bytes;
  };
  constexpr array<color, 1> c{{{0xFF, 0x82, 0x10, 0x55}}};
  // As ffmpeg has them.
  constexpr array<known, reloco::picture_format_count> all{{
      {picture_format::gray8, {{0x9B}}},
      {picture_format::gray_alpha8, {{0x9B, 0x55}}},
      {picture_format::rgb8, {{0xFF, 0x82, 0x10}}},
      {picture_format::bgr8, {{0x10, 0x82, 0xFF}}},
      {picture_format::rgba8, {{0xFF, 0x82, 0x10, 0x55}}},
      {picture_format::bgra8, {{0x10, 0x82, 0xFF, 0x55}}},
      {picture_format::argb8, {{0x55, 0xFF, 0x82, 0x10}}},
      {picture_format::abgr8, {{0x55, 0x10, 0x82, 0xFF}}},
      {picture_format::rgbx8, {{0xFF, 0x82, 0x10, 0xFF}}},
      {picture_format::bgrx8, {{0x10, 0x82, 0xFF, 0xFF}}},
      {picture_format::rgb565, {{0x02, 0xFC}}},
      {picture_format::rgb565_be, {{0xFC, 0x02}}},
      {picture_format::bgr565, {{0x1F, 0x14}}},
      {picture_format::rgb555, {{0x02, 0x7E}}},
      {picture_format::argb1555, {{0x02, 0x7E}}},
      {picture_format::argb4444, {{0x81, 0x5F}}},
      {picture_format::rgb332, {{0xF0}}},
      {picture_format::xrgb2101010, {{0x40, 0x28, 0xF8, 0x3F}}},
  }};
  for (const known &k : all) {
    const std::size_t step = bytes_per_pixel(k.format);
    array<std::byte, 4> out{};
    store_pixels(c, out.as_span().first(step), k.format);
    EXPECT_TRUE(same(out.as_span().first(step), k.bytes.as_span().as_bytes().first(step)))
        << static_cast<int>(k.format) << ' ' << std::to_integer<int>(out[0]) << ' ' << std::to_integer<int>(out[1]);
    // White, black, and all there is in between are the same when they come back.
    for (unsigned v = 0; v < 256; ++v) {
      const auto n = static_cast<std::uint8_t>(v);
      array<color, 1> gray{{{n, n, n, 255}}};
      store_pixels(gray, out.as_span().first(step), k.format);
      const array<std::byte, 4> first = out;
      load_pixels(out.as_span().first(step), k.format, gray);
      EXPECT_EQ(gray[0].a, 255);
      EXPECT_NEAR(gray[0].r, n, k.format == picture_format::rgb332 ? 19 : 9);
      EXPECT_TRUE((n != 0 && n != 255) || (gray[0].r == n && gray[0].g == n && gray[0].b == n));
      store_pixels(gray, out.as_span().first(step), k.format);
      EXPECT_TRUE(same(first, out));
    }
  }
}

picture picture_of(span<const std::byte> pixels RELOCO_LIFETIMEBOUND, std::uint32_t width, std::uint32_t height,
                   picture_format f) {
  picture p;
  p.pixels = pixels;
  p.width = width;
  p.height = height;
  p.format = f;
  return p;
}

TEST(Convert, AllFormats) {
  for (const picture_format from : formats) {
    const std::size_t stride = 71 * bytes_per_pixel(from) + 5;
    const bytes pixels = pattern(71, 9, from, stride);
    picture p = picture_of(pixels, 71, 9, from);
    p.stride = stride;
    for (const picture_format to : formats) {
      bytes out(picture_size(71, 9, to));
      const auto q = convert_picture(p, to, out);
      ASSERT_TRUE(q);
      EXPECT_TRUE(q->is_valid());
      EXPECT_TRUE(same_as(q->pixels, p, to)) << static_cast<int>(from) << ' ' << static_cast<int>(to);
      bytes less(out.size() - 1);
      const auto none = convert_picture(p, to, less);
      EXPECT_EQ(none.error(), error::capacity_exceeded);
    }
  }
  bytes out(4);
  const auto none = convert_picture(picture{}, picture_format::rgb8, out);
  EXPECT_EQ(none.error(), error::invalid_argument);
}

TEST(Convert, Blend) {
  constexpr color red{255, 0, 0, 255};
  constexpr color white{255, 255, 255, 255};
  EXPECT_EQ(blend(red, white), red);
  EXPECT_EQ(blend(color{9, 9, 9, 0}, white), white);
  EXPECT_EQ(blend(color{255, 0, 0, 51}, white), (color{255, 204, 204, 255}));
  EXPECT_EQ(blend(color{255, 0, 0, 0}, color{1, 2, 3, 0}), (color{0, 0, 0, 0}));
  EXPECT_EQ(blend(color{200, 0, 0, 100}, color{1, 2, 3, 0}), (color{200, 0, 0, 100})); // nothing behind it
  constexpr array<std::uint8_t, 8> pixels{{0, 0, 0, 0, 10, 20, 30, 255}};
  const picture p = picture_of(pixels.as_span().as_bytes(), 2, 1, picture_format::rgba8);
  reloco::conversion how;
  how.background = color{1, 2, 3, 255};
  array<std::byte, 8> out{};
  const auto q = convert_picture(p, picture_format::rgba8, out, how);
  ASSERT_TRUE(q);
  constexpr array<std::uint8_t, 8> want{{1, 2, 3, 255, 10, 20, 30, 255}};
  EXPECT_TRUE(same(q->pixels, want.as_span().as_bytes()));
}

/** @brief The average of all bytes, times 100. */
std::size_t average(span<const std::byte> s) {
  std::size_t sum = 0;
  for (const std::byte b : s) {
    sum += std::to_integer<std::size_t>(b);
  }
  return sum * 100 / s.size();
}

TEST(Convert, Dithering) {
  // An even gray becomes black and white pixels that are as bright on average.
  std::vector<std::int16_t> errors(reloco::conversion_errors(100), std::int16_t{99}); // whatever is in them
  reloco::conversion how;
  how.errors = errors;
  constexpr auto two = reloco::gray_palette<1>();
  for (const unsigned gray : {0U, 20U, 100U, 128U, 200U, 255U}) {
    const bytes pixels(10000, static_cast<std::byte>(gray));
    const picture p = picture_of(pixels, 100, 100, picture_format::gray8);
    bytes out(reloco::indexed_size(100, 100, 1));
    const auto q = index_picture(p, 1, two, out, how);
    ASSERT_TRUE(q);
    bytes back(10000);
    const auto shown = convert_picture(*q, picture_format::gray8, back);
    ASSERT_TRUE(shown);
    EXPECT_NEAR(static_cast<double>(average(shown->pixels)), gray * 100.0, 200.0) << gray;
    bytes small(10000);
    const auto r = convert_picture(p, picture_format::rgb332, small, how);
    ASSERT_TRUE(r);
    const auto s = convert_picture(*r, picture_format::gray8, back);
    ASSERT_TRUE(s);
    EXPECT_NEAR(static_cast<double>(average(s->pixels)), gray * 100.0, 200.0) << gray;
  }
  const bytes pixels(10000);
  const picture p = picture_of(pixels, 100, 100, picture_format::gray8);
  std::vector<std::int16_t> few(300);
  reloco::conversion wrong;
  wrong.errors = few;
  bytes out(10000);
  const auto a = convert_picture(p, picture_format::rgb332, out, wrong);
  EXPECT_EQ(a.error(), error::invalid_argument);
  const auto b = index_picture(p, 1, two, out, wrong);
  EXPECT_EQ(b.error(), error::invalid_argument);
}

TEST(Indexed, KnownBits) {
  constexpr auto grays = reloco::gray_palette<2>();
  EXPECT_EQ(grays[1], (color{85, 85, 85, 255}));
  constexpr array<std::uint8_t, 10> pixels{{0, 85, 170, 255, 250, /**/ 100, 1, 2, 3, 90}};
  const picture p = picture_of(pixels.as_span().as_bytes(), 5, 2, picture_format::gray8);
  array<std::byte, 4> out{};
  const auto q = index_picture(p, 2, grays, out);
  ASSERT_TRUE(q);
  EXPECT_TRUE(q->is_valid());
  constexpr array<std::uint8_t, 4> want{{0x1B, 0xC0, 0x40, 0x40}};
  EXPECT_TRUE(same(q->pixels, want.as_span().as_bytes()));

  array<std::byte, 10> back{};
  const auto less = convert_picture(*q, picture_format::gray8, back.as_span().first(9));
  EXPECT_EQ(less.error(), error::capacity_exceeded);
  reloco::indexed_picture few = *q;
  few.palette = grays.as_span().first(3); // and there are pixels with the number 3
  const auto bad = convert_picture(few, picture_format::gray8, back);
  EXPECT_EQ(bad.error(), error::invalid_argument);
  const auto small = index_picture(p, 2, grays, out.as_span().first(3));
  EXPECT_EQ(small.error(), error::capacity_exceeded);
  for (const unsigned bits : {0U, 1U, 3U, 9U}) { // or too many colours
    const auto none = index_picture(p, bits, grays, out);
    EXPECT_EQ(none.error(), error::invalid_argument);
  }
}

TEST(Indexed, PaletteAndPng) {
  std::vector<reloco::palette_workspace> room(1); // too large for the stack
  std::vector<reloco::inflate_workspace> unpack(1);
  std::vector<reloco::basic_deflate_workspace<10>> pack(1);
  const bytes pixels = pattern(90, 40, picture_format::rgba8, 360);
  const picture p = picture_of(pixels, 90, 40, picture_format::rgbx8);
  for (const unsigned bits : {1U, 2U, 4U, 8U}) {
    std::vector<color> memory(std::size_t{1} << bits);
    const auto n = make_palette(p, memory, room.at(0));
    ASSERT_TRUE(n);
    EXPECT_EQ(*n, memory.size());
    const span<const color> palette = span<const color>(memory).first(*n);
    bytes out(reloco::indexed_size(90, 40, bits));
    bytes other(out.size());
    const auto q = index_picture(p, bits, palette, out);
    ASSERT_TRUE(q);
    const auto fast = index_picture(p, bits, palette, other, {}, room.at(0));
    ASSERT_TRUE(fast);
    EXPECT_TRUE(same(q->pixels, fast->pixels)); // the memory makes it faster, not different

    bytes file(png_bound(*q));
    bytes scratch(png_scratch(*q));
    const auto size = write_png(*q, file, scratch, pack.at(0));
    ASSERT_TRUE(size);
    const auto png = reloco::png_reader::open(span<const std::byte>(file).first(*size));
    ASSERT_TRUE(png);
    ASSERT_TRUE(png->is_indexed());
    EXPECT_EQ(png->bits(), bits);
    bytes read(png->indexed_room());
    std::vector<color> colors(std::size_t{1} << bits);
    const auto again = png->read_indexed(read, colors, unpack.at(0));
    ASSERT_TRUE(again);
    EXPECT_TRUE(same(again->pixels, q->pixels));
    EXPECT_TRUE(std::equal(palette.begin(), palette.end(), again->palette.begin(), again->palette.end()));
    // And the usual way.
    bytes a(picture_size(90, 40, picture_format::rgb8));
    const auto one = convert_picture(*q, picture_format::rgb8, a);
    bytes b(png->room(picture_format::rgb8));
    const auto two = png->read(picture_format::rgb8, b, unpack.at(0));
    ASSERT_TRUE(one && two);
    EXPECT_TRUE(same(one->pixels, two->pixels));
    read.resize(read.size() - 1);
    const auto none = png->read_indexed(read, colors, unpack.at(0));
    EXPECT_EQ(none.error(), error::capacity_exceeded);
  }
  // Few colours stay what they are, also transparent ones.
  constexpr array<std::uint8_t, 16> three{{1, 2, 3, 4, 5, 6, 7, 255, 1, 2, 3, 4, 0, 0, 0, 0}};
  const picture few = picture_of(three.as_span().as_bytes(), 4, 1, picture_format::rgba8);
  array<color, 4> colors{};
  const auto n = make_palette(few, colors, room.at(0));
  ASSERT_TRUE(n);
  EXPECT_EQ(*n, 3U);
  array<std::byte, 1> out{};
  const auto q = index_picture(few, 2, colors.as_span().first(3), out);
  ASSERT_TRUE(q);
  bytes file(png_bound(*q));
  bytes scratch(png_scratch(*q));
  const auto size = write_png(*q, file, scratch, pack.at(0));
  ASSERT_TRUE(size);
  const auto png = reloco::png_reader::open(span<const std::byte>(file).first(*size));
  ASSERT_TRUE(png);
  bytes memory(png->room(picture_format::rgba8));
  const auto back = png->read(picture_format::rgba8, memory, unpack.at(0));
  ASSERT_TRUE(back);
  EXPECT_TRUE(same(back->pixels, few.pixels));
}

TEST(Indexed, ReadsSamples) {
  std::vector<reloco::inflate_workspace> work(1); // too large for the stack
  std::size_t read = 0;
  for (const sample &s : samples) {
    const bytes file = file_of(s);
    const auto png = reloco::png_reader::open(file);
    ASSERT_TRUE(png);
    bytes memory(png->indexed_room());
    std::vector<color> colors(256);
    const auto q = png->read_indexed(memory, colors, work.at(0));
    if (!png->is_indexed()) {
      EXPECT_EQ(q.error(), error::unsupported_operation);
      continue;
    }
    ASSERT_TRUE(q);
    bytes out(picture_size(s.width, s.height, picture_format::rgba8));
    const auto p = convert_picture(*q, picture_format::rgba8, out);
    ASSERT_TRUE(p);
    EXPECT_EQ(reloco::crc32::compute(p->pixels), s.crc);
    ++read;
  }
  EXPECT_EQ(read, 2U);
}

constexpr array<reloco::yuv_layout, 5> layouts{{reloco::yuv_layout::i420, reloco::yuv_layout::nv12,
                                                reloco::yuv_layout::nv21, reloco::yuv_layout::yuyv,
                                                reloco::yuv_layout::uyvy}};

TEST(Yuv, KnownColours) {
  // 2 by 2 pixels of red, as every table of BT.601 and BT.709 has it.
  constexpr array<std::uint8_t, 12> red{{255, 0, 0, 255, 0, 0, 255, 0, 0, 255, 0, 0}};
  const picture p = picture_of(red.as_span().as_bytes(), 2, 2, picture_format::rgb8);
  const auto expect = [&p](reloco::yuv_layout l, reloco::yuv_matrix m, reloco::yuv_range r,
                           const array<std::uint8_t, 8> &want, std::size_t size) {
    array<std::byte, 8> out{};
    const auto q = make_yuv(p, l, m, r, out);
    ASSERT_TRUE(q);
    EXPECT_TRUE(same(q->bytes, want.as_span().as_bytes().first(size))) << static_cast<int>(l);
  };
  using reloco::yuv_layout;
  using reloco::yuv_matrix;
  using reloco::yuv_range;
  expect(yuv_layout::i420, yuv_matrix::bt601, yuv_range::limited, {{81, 81, 81, 81, 90, 240}}, 6);
  expect(yuv_layout::nv12, yuv_matrix::bt601, yuv_range::full, {{76, 76, 76, 76, 85, 255}}, 6);
  expect(yuv_layout::nv21, yuv_matrix::bt709, yuv_range::limited, {{63, 63, 63, 63, 240, 102}}, 6);
  expect(yuv_layout::yuyv, yuv_matrix::bt601, yuv_range::limited, {{81, 90, 81, 240, 81, 90, 81, 240}}, 8);
  expect(yuv_layout::uyvy, yuv_matrix::bt601, yuv_range::limited, {{90, 81, 240, 81, 90, 81, 240, 81}}, 8);
}

TEST(Yuv, ThereAndBack) {
  for (const reloco::yuv_layout l : layouts) {
    for (const auto m : {reloco::yuv_matrix::bt601, reloco::yuv_matrix::bt709, reloco::yuv_matrix::bt2020}) {
      for (const auto r : {reloco::yuv_range::limited, reloco::yuv_range::full}) {
        for (const std::uint32_t width : {1U, 2U, 33U, 80U}) {
          for (const std::uint32_t height : {1U, 6U, 7U}) {
            // Even colours for each 2 by 2 pixels: nothing is lost but by rounding.
            bytes pixels(std::size_t{width} * height * 3);
            for (std::size_t y = 0; y < height; ++y) {
              for (std::size_t x = 0; x < width; ++x) {
                const std::size_t n = (y / 2 * width + x / 2) * 3;
                for (std::size_t c = 0; c < 3; ++c) {
                  pixels.at((y * width + x) * 3 + c) = static_cast<std::byte>((n + c) * 41U);
                }
              }
            }
            bytes memory(yuv_size(width, height, l));
            const auto q = make_yuv(picture_of(pixels, width, height, picture_format::rgb8), l, m, r, memory);
            ASSERT_TRUE(q);
            ASSERT_TRUE(q->is_valid());
            bytes out(pixels.size());
            const auto back = convert_yuv(*q, picture_format::rgb8, out);
            ASSERT_TRUE(back);
            int worst = 0;
            for (std::size_t i = 0; i < out.size(); ++i) {
              worst = std::max(worst, std::abs(std::to_integer<int>(out.at(i)) - std::to_integer<int>(pixels.at(i))));
            }
            EXPECT_LE(worst, 3) << static_cast<int>(l) << ' ' << width << ' ' << height;
          }
        }
      }
    }
  }
}

TEST(Yuv, GrayStaysGray) {
  for (const auto r : {reloco::yuv_range::limited, reloco::yuv_range::full}) {
    for (unsigned v = 0; v < 256; ++v) {
      const bytes pixel(1, static_cast<std::byte>(v));
      array<std::byte, 4> out{};
      const auto q = make_yuv(picture_of(pixel, 1, 1, picture_format::gray8), reloco::yuv_layout::i420,
                              reloco::yuv_matrix::bt709, r, out);
      ASSERT_TRUE(q);
      EXPECT_EQ(out[1], std::byte{128});
      EXPECT_EQ(out[2], std::byte{128});
      array<std::byte, 3> back{};
      ASSERT_TRUE(convert_yuv(*q, picture_format::rgb8, back));
      EXPECT_EQ(back[0], back[1]);
      EXPECT_EQ(back[1], back[2]);
      EXPECT_NEAR(std::to_integer<int>(back[0]), static_cast<int>(v), 1);
    }
  }
}

TEST(Yuv, StrideAndSizes) {
  // The same picture with rows further apart.
  const bytes pixels = pattern(7, 5, picture_format::rgb8, 21);
  for (const reloco::yuv_layout l : layouts) {
    bytes memory(yuv_size(7, 5, l));
    const auto q = make_yuv(picture_of(pixels, 7, 5, picture_format::rgb8), l, reloco::yuv_matrix::bt601,
                            reloco::yuv_range::full, memory);
    ASSERT_TRUE(q);
    const std::size_t tight = q->row_stride();
    reloco::yuv_picture wide = *q;
    wide.stride = 20;
    const bool planes = l == reloco::yuv_layout::i420;
    const bool packed = l == reloco::yuv_layout::yuyv || l == reloco::yuv_layout::uyvy;
    bytes far(packed ? 100U : 160U);
    const auto copy = [&](std::size_t from, std::size_t to, std::size_t size) {
      span<std::byte>(far).subspan(to, size).copy_from(span<const std::byte>(memory).subspan(from, size));
    };
    for (std::size_t y = 0; y < 5; ++y) {
      copy(y * tight, y * 20, tight);
    }
    for (std::size_t y = 0; !packed && y < (planes ? 6U : 3U); ++y) {
      const std::size_t row = planes ? 4 : 8;
      copy(35 + y * row, 100 + y * (planes ? 10U : 20U), row);
    }
    wide.bytes = far;
    ASSERT_TRUE(wide.is_valid());
    bytes one(105);
    bytes two(105);
    ASSERT_TRUE(convert_yuv(*q, picture_format::rgb8, one));
    ASSERT_TRUE(convert_yuv(wide, picture_format::rgb8, two));
    EXPECT_TRUE(same(one, two)) << static_cast<int>(l);
    wide.bytes = span<const std::byte>(far).first(far.size() - 1);
    EXPECT_FALSE(wide.is_valid());
    const auto none = convert_yuv(wide, picture_format::rgb8, two);
    EXPECT_EQ(none.error(), error::invalid_argument);
    const auto less = convert_yuv(*q, picture_format::rgb8, span<std::byte>(two).first(104));
    EXPECT_EQ(less.error(), error::capacity_exceeded);
    const auto small = make_yuv(picture_of(pixels, 7, 5, picture_format::rgb8), l, reloco::yuv_matrix::bt601,
                                reloco::yuv_range::full, span<std::byte>(memory).first(memory.size() - 1));
    EXPECT_EQ(small.error(), error::capacity_exceeded);
  }
  constexpr std::size_t most = std::numeric_limits<std::size_t>::max();
  if constexpr (sizeof(std::size_t) == 4) {
    EXPECT_EQ(yuv_size(0xFFFFFFFF, 0xFFFFFFFF, reloco::yuv_layout::i420), most);
  }
  EXPECT_EQ(yuv_size(0xFFFFFFFF, 0xFFFFFFFF, reloco::yuv_layout::yuyv), most);
}

TEST(ColorMath, Hsv) {
  EXPECT_EQ(to_color(reloco::hsv{0, 255, 255}), (color{255, 0, 0, 255}));
  EXPECT_EQ(to_color(reloco::hsv{256, 255, 255}), (color{255, 255, 0, 255}));
  EXPECT_EQ(to_color(reloco::hsv{512, 255, 255}), (color{0, 255, 0, 255}));
  EXPECT_EQ(to_color(reloco::hsv{1024, 255, 255}), (color{0, 0, 255, 255}));
  EXPECT_EQ(to_color(reloco::hsv{1536, 255, 255}), (color{255, 0, 0, 255}));
  EXPECT_EQ(to_color(reloco::hsv{77, 0, 9}), (color{9, 9, 9, 255}));
  for (unsigned i = 0; i < 40000; ++i) {
    const unsigned n = i * 419; // all over
    const color c{static_cast<std::uint8_t>(n >> 16U), static_cast<std::uint8_t>(n >> 8U), static_cast<std::uint8_t>(n),
                  255};
    const color back = to_color(to_hsv(c));
    EXPECT_NEAR(back.r, c.r, 1);
    EXPECT_NEAR(back.g, c.g, 1);
    EXPECT_NEAR(back.b, c.b, 1);
  }
}

TEST(ColorMath, LightAndAlpha) {
  for (unsigned v = 0; v < 256; ++v) {
    EXPECT_EQ(reloco::linear_to_srgb(reloco::srgb_to_linear(static_cast<std::uint8_t>(v))), v);
  }
  EXPECT_EQ(reloco::srgb_to_linear(255), 65535);
  EXPECT_EQ(reloco::linear_to_srgb(32768), 188); // half the light
  unsigned last = 0;
  for (unsigned v = 0; v < 65536; ++v) {
    const unsigned now = reloco::linear_to_srgb(static_cast<std::uint16_t>(v));
    EXPECT_GE(now, last);
    last = now;
  }
  EXPECT_EQ(premultiply(color{255, 100, 0, 51}), (color{51, 20, 0, 51}));
  EXPECT_EQ(unpremultiply(color{51, 20, 0, 51}), (color{255, 100, 0, 51}));
  EXPECT_EQ(unpremultiply(color{200, 1, 0, 0}), (color{0, 0, 0, 0}));
  EXPECT_EQ(unpremultiply(color{200, 1, 0, 100}), (color{255, 3, 0, 100})); // no such thing, but no harm
}

} // namespace
