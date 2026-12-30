// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// png.hpp, qoi.hpp, pixel_convert.hpp, indexed_picture.hpp and yuv.hpp.
//
// Input: [what] [format] then a file, a PNG header with rows (packed and put into a file here, so that the fuzzer
// reaches the pixels), or pixels.
// Checked: a file gives a picture of the size that it declares, or an error, and nothing outside the memory is touched;
// all formats agree; what is written is read back.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/deflate.hpp>
#include <reloco/png.hpp>
#include <reloco/qoi.hpp>
#include <reloco/yuv.hpp>

#include <algorithm>
#include <vector>

namespace {

using reloco::picture;
using reloco::picture_format;
using reloco::span;
using bytes = std::vector<std::byte>;
constexpr std::size_t most = 1U << 20U;

reloco::inflate_workspace unpack;
reloco::basic_deflate_workspace<9> pack;
reloco::qoi_workspace qoi;
reloco::palette_workspace colors;

void check_same(const picture &a, const picture &b) {
  RELOCO_FUZZ_CHECK(a.width == b.width && a.height == b.height && a.pixels.size() == b.pixels.size());
  RELOCO_FUZZ_CHECK(std::equal(a.pixels.begin(), a.pixels.end(), b.pixels.begin()));
}

void read_png(span<const std::byte> file, picture_format f) {
  const auto png = reloco::png_reader::open(file);
  if (!png || png->room(f) > most || png->room(picture_format::rgba8) > most) {
    return;
  }
  bytes memory(png->room(f)); // of exactly that size, for the sanitizer
  const auto p = png->read(f, memory, unpack);
  bytes other(png->room(picture_format::rgba8));
  const auto rgba = png->read(picture_format::rgba8, other, unpack);
  RELOCO_FUZZ_CHECK(p.has_value() == rgba.has_value());
  if (!p) {
    return;
  }
  RELOCO_FUZZ_CHECK(p->is_valid() && p->width == png->width() && p->height == png->height());
  bytes same(p->pixels.size());
  const auto q = convert_picture(*rgba, f, same);
  RELOCO_FUZZ_CHECK(q);
  check_same(*p, *q);
  if (!png->is_indexed()) {
    return;
  }
  bytes small(png->indexed_room());
  std::vector<reloco::color> palette(std::size_t{1} << png->bits());
  const auto indexed = png->read_indexed(small, palette, unpack);
  RELOCO_FUZZ_CHECK(indexed);
  const auto r = convert_picture(*indexed, f, same); // not if a pixel has a colour that is not there
  if (r) {
    check_same(*p, *r);
  }
}
void read_qoi_file(span<const std::byte> file, picture_format f) {
  const auto info = reloco::read_qoi_info(file);
  if (!info || info->room(f) > most) {
    return;
  }
  bytes memory(info->room(f));
  const auto p = read_qoi(file, f, memory, qoi);
  RELOCO_FUZZ_CHECK(!p || p->is_valid());
}

/** The first bytes are what a header has, then come up to three more parts, then the rows. */
void read_made(span<const std::byte> in, picture_format f) {
  using namespace reloco::detail::png;
  if (in.size() < 8) {
    return;
  }
  const auto byte = [&in](std::size_t i) { return std::to_integer<unsigned>(in[i]); };
  bytes file(in.size() * 2 + 2000);
  const span<std::byte> out(file);
  for (std::size_t i = 0; i < file_signature.size(); ++i) {
    out[i] = std::byte{file_signature[i]};
  }
  const auto header = out.subspan(16, 13);
  store32(header, byte(0) % 64U + 1U);
  store32(header.subspan(4), byte(1) % 64U + 1U);
  header[8] = static_cast<std::byte>(1U << byte(2) % 5U);
  header[9] = static_cast<std::byte>(byte(3) % 7U);
  header[12] = static_cast<std::byte>(byte(4) % 2U);
  std::size_t at = close_chunk(out, 8, ihdr, 13);
  const std::size_t palette = std::min<std::size_t>(byte(5) * 3U, in.size() - 8);
  const std::size_t transparent = std::min<std::size_t>(byte(6), in.size() - 8);
  const std::size_t part = byte(7) + 1U;
  in = in.subspan(8);
  if (palette != 0) {
    out.subspan(at + 8, palette).copy_from(in.first(palette));
    at = close_chunk(out, at, plte, palette);
  }
  if (transparent != 0) {
    out.subspan(at + 8, transparent).copy_from(in.first(transparent));
    at = close_chunk(out, at, trns, transparent);
  }
  bytes packed(reloco::deflate_bound(in.size()));
  const auto n = zlib_compress(in, packed, pack, reloco::deflate_level::fastest);
  RELOCO_FUZZ_CHECK(n);
  for (std::size_t from = 0; from < *n && at + 2 * chunk_around + 256 < out.size(); from += part) {
    const std::size_t size = std::min(part, *n - from);
    out.subspan(at + 8, size).copy_from(span<const std::byte>(packed).subspan(from, size));
    at = close_chunk(out, at, idat, size);
  }
  at = close_chunk(out, at, iend, 0);
  read_png(span<const std::byte>(file).first(at), f);
}

void write_both(span<const std::byte> in, picture_format f) {
  if (in.size() < 2) {
    return;
  }
  picture p;
  p.width = std::to_integer<std::uint32_t>(in[0]) + 1U;
  p.stride = p.width * bytes_per_pixel(f) + std::to_integer<std::size_t>(in[1]) % 4U;
  p.pixels = in.subspan(2);
  p.format = f;
  p.height = static_cast<std::uint32_t>(p.pixels.size() / p.stride);
  if (p.height == 0) {
    return;
  }
  bytes plain(picture_size(p.width, p.height, f)); // without what a format has no use for
  RELOCO_FUZZ_CHECK(convert_picture(p, f, plain));
  picture same = p;
  same.pixels = plain;
  same.stride = 0;

  bytes out(png_bound(p));
  bytes scratch(png_scratch(p));
  const auto n = write_png(p, out, scratch, pack);
  RELOCO_FUZZ_CHECK(n);
  const auto png = reloco::png_reader::open(span<const std::byte>(out).first(*n));
  RELOCO_FUZZ_CHECK(png);
  bytes memory(png->room(f));
  const auto back = png->read(f, memory, unpack);
  RELOCO_FUZZ_CHECK(back);
  check_same(*back, same);

  bytes file(qoi_bound(p));
  const auto size = write_qoi(p, file, qoi);
  RELOCO_FUZZ_CHECK(size);
  const auto again = read_qoi(span<const std::byte>(file).first(*size), f, memory, qoi);
  RELOCO_FUZZ_CHECK(again);
  check_same(*again, same);
}

/** To a palette, and to what videos have, and back. */
void convert(span<const std::byte> in, picture_format f) {
  if (in.size() < 6) {
    return;
  }
  const auto byte = [&in](std::size_t i) { return std::to_integer<unsigned>(in[i]); };
  picture p;
  p.width = byte(0) + 1U;
  p.format = f;
  const unsigned bits = 1U << byte(1) % 4U;
  const auto to = static_cast<picture_format>(byte(2) % reloco::picture_format_count);
  const auto layout = static_cast<reloco::yuv_layout>(byte(3) % 5U);
  const auto matrix = static_cast<reloco::yuv_matrix>(byte(4) % 3U);
  const auto range = static_cast<reloco::yuv_range>(byte(4) / 3U % 2U);
  const unsigned flags = byte(5);
  p.pixels = in.subspan(6);
  p.height = static_cast<std::uint32_t>(p.pixels.size() / (p.width * bytes_per_pixel(f)));
  if (p.height == 0) {
    return;
  }
  std::vector<std::int16_t> errors(reloco::conversion_errors(p.width));
  reloco::conversion how;
  if (flags % 2U != 0) {
    how.errors = errors;
  }
  if (flags / 2U % 2U != 0) {
    how.background = reloco::color{static_cast<std::uint8_t>(flags), 7, 200, static_cast<std::uint8_t>(~flags)};
  }
  bytes out(picture_size(p.width, p.height, to));
  RELOCO_FUZZ_CHECK(convert_picture(p, to, out, how));

  std::vector<reloco::color> palette(1U + flags / 4U % (1U << bits));
  const auto n = make_palette(p, palette, colors);
  RELOCO_FUZZ_CHECK(n && *n != 0 && *n <= palette.size());
  const auto chosen = span<const reloco::color>(palette).first(*n);
  bytes one(reloco::indexed_size(p.width, p.height, bits));
  bytes two(one.size());
  const auto a = index_picture(p, bits, chosen, one, how);
  const auto b = index_picture(p, bits, chosen, two, how, colors);
  RELOCO_FUZZ_CHECK(a && b && one == two);
  RELOCO_FUZZ_CHECK(convert_picture(*a, to, out));

  bytes video(yuv_size(p.width, p.height, layout));
  const auto y = make_yuv(p, layout, matrix, range, video);
  RELOCO_FUZZ_CHECK(y && y->is_valid());
  RELOCO_FUZZ_CHECK(convert_yuv(*y, to, out));
}
/** Whatever a camera may say. */
void read_yuv(span<const std::byte> in, picture_format f) {
  if (in.size() < 6) {
    return;
  }
  const auto byte = [&in](std::size_t i) { return std::to_integer<unsigned>(in[i]); };
  reloco::yuv_picture p;
  p.width = byte(0);
  p.height = byte(1);
  p.stride = byte(2);
  p.layout = static_cast<reloco::yuv_layout>(byte(3) % 5U);
  p.matrix = static_cast<reloco::yuv_matrix>(byte(4) % 3U);
  p.range = static_cast<reloco::yuv_range>(byte(5) % 2U);
  const bytes exact(in.begin() + 6, in.end()); // for the sanitizer
  p.bytes = exact;
  bytes out(picture_size(p.width, p.height, f));
  RELOCO_FUZZ_CHECK(convert_yuv(p, f, out).has_value() == p.is_valid());
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::uint8_t what = in.take_byte();
  const auto f = static_cast<picture_format>(in.take_byte() % reloco::picture_format_count);
  switch (what % 6) {
  case 0:
    read_png(in.bytes(), f);
    break;
  case 1:
    read_qoi_file(in.bytes(), f);
    break;
  case 2:
    read_made(in.bytes(), f);
    break;
  case 3:
    write_both(in.bytes(), f);
    break;
  case 4:
    convert(in.bytes(), f);
    break;
  default:
    read_yuv(in.bytes(), f);
  }
  return 0;
}
