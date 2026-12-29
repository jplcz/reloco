// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// png.hpp and qoi.hpp. The samples were made for these tests, and their pixels checked with libpng.

#include <reloco/array.hpp>
#include <reloco/base64.hpp>
#include <reloco/crc.hpp>
#include <reloco/error.hpp>
#include <reloco/picture.hpp>
#include <reloco/png.hpp>
#include <reloco/qoi.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <vector>

namespace {

using reloco::array;
using reloco::error;
using reloco::picture;
using reloco::picture_format;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

constexpr array<picture_format, 4> formats{
    {picture_format::gray8, picture_format::rgb8, picture_format::rgba8, picture_format::bgra8}};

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
std::uint8_t at(span<const std::byte> s, std::size_t i) { return std::to_integer<std::uint8_t>(s[i]); }

/** What a pixel of @p rgba is in another format. */
void expect_same(const picture &rgba, const picture &p) {
  ASSERT_EQ(p.width, rgba.width);
  ASSERT_EQ(p.height, rgba.height);
  ASSERT_TRUE(p.is_valid());
  const std::size_t step = bytes_per_pixel(p.format);
  for (std::size_t i = 0; i < std::size_t{p.width} * p.height; ++i) {
    const auto want = rgba.pixels.subspan(i * 4, 4);
    const auto got = p.pixels.subspan(i * step, step);
    if (step == 1) {
      const unsigned y = (at(want, 0) * 299U + at(want, 1) * 587U + at(want, 2) * 114U) / 1000U;
      EXPECT_NEAR(static_cast<int>(at(got, 0)), static_cast<int>(y), 2);
      continue;
    }
    const std::size_t red = p.format == picture_format::bgra8 ? 2 : 0;
    EXPECT_EQ(got[red], want[0]);
    EXPECT_EQ(got[1], want[1]);
    EXPECT_EQ(got[2 - red], want[2]);
    if (step == 4) {
      EXPECT_EQ(got[3], want[3]);
    }
  }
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
      expect_same(*rgba, *p);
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
      EXPECT_EQ(png->has_alpha(), bytes_per_pixel(f) == 4);
      bytes memory(png->room(f));
      const auto back = png->read(f, memory, work.at(0));
      ASSERT_TRUE(back);
      for (std::uint32_t y = 0; y < p.height; ++y) {
        EXPECT_TRUE(same(back->row(y), p.row(y))) << width << ' ' << y;
      }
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
      EXPECT_EQ(info->alpha, bytes_per_pixel(f) == 4);
      EXPECT_EQ(info->room(f), pixels.size());
      bytes memory(info->room(f));
      const auto back = read_qoi(file, f, memory, work);
      ASSERT_TRUE(back);
      EXPECT_TRUE(same(back->pixels, pixels));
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

} // namespace
