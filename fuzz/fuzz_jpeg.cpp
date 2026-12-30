// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// jpeg.hpp.
//
// Input: [what] [format] then a file, or [width] [quality] [colours] and pixels.
// Checked: a file gives a picture of the size that it declares, or an error, the same with a workspace full of other
// things, and nothing outside the memory is touched; what is written is read back, close to what it was.

#include "fuzz_common.hpp"

#include <reloco/jpeg.hpp>
#include <reloco/pixel_convert.hpp>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <vector>

namespace {

using reloco::picture;
using reloco::picture_format;
using reloco::span;
using bytes = std::vector<std::byte>;
constexpr std::size_t most = 1U << 20U;

reloco::jpeg_read_workspace unpack;
reloco::jpeg_write_workspace pack;

void read(span<const std::byte> file, picture_format f) {
  const auto j = reloco::jpeg_reader::open(file);
  if (!j || j->room(f) > most) {
    return;
  }
  RELOCO_FUZZ_CHECK(j->orientation() >= 1 && j->orientation() <= 8);
  bytes one(j->room(f)); // of exactly that size, for the sanitizer
  bytes two(j->room(f), std::byte{0xA5});
  const auto fresh = std::make_unique<reloco::jpeg_read_workspace>();
  const auto a = j->read(f, one, unpack);
  const auto b = j->read(f, two, *fresh);
  RELOCO_FUZZ_CHECK(a.has_value() == b.has_value());
  if (a) {
    RELOCO_FUZZ_CHECK(a->is_valid() && a->width == j->width() && a->height == j->height());
    RELOCO_FUZZ_CHECK(std::equal(a->pixels.begin(), a->pixels.end(), b->pixels.begin(), b->pixels.end()));
  }
}
void write(span<const std::byte> in, picture_format f) {
  if (in.size() < 3) {
    return;
  }
  const auto byte = [&in](std::size_t i) { return std::to_integer<unsigned>(in[i]); };
  picture p;
  p.width = byte(0) + 1U;
  const reloco::jpeg_options how{static_cast<std::uint8_t>(byte(1) % 100U + 1U),
                                 static_cast<reloco::jpeg_colors>(byte(2) % 3U)};
  p.pixels = in.subspan(3);
  p.format = f;
  p.height = static_cast<std::uint32_t>(p.pixels.size() / p.row_bytes());
  if (p.height == 0) {
    return;
  }
  bytes out((std::size_t{p.width} + 16) * (std::size_t{p.height} + 16) * 14 + 1000);
  const auto size = write_jpeg(p, out, pack, how);
  RELOCO_FUZZ_CHECK(size);
  const auto j = reloco::jpeg_reader::open(span<const std::byte>(out).first(*size));
  RELOCO_FUZZ_CHECK(j && j->width() == p.width && j->height() == p.height && j->is_gray() == is_gray(f));
  bytes memory(j->room(picture_format::rgb8));
  const auto back = j->read(picture_format::rgb8, memory, unpack);
  RELOCO_FUZZ_CHECK(back);
  if (how.quality == 100 && (how.colors == reloco::jpeg_colors::all || is_gray(f))) {
    bytes was(picture_size(p.width, p.height, picture_format::rgb8));
    RELOCO_FUZZ_CHECK(convert_picture(p, picture_format::rgb8, was));
    for (std::size_t i = 0; i < was.size(); ++i) {
      RELOCO_FUZZ_CHECK(std::abs(std::to_integer<int>(was[i]) - std::to_integer<int>(memory[i])) <= 12);
    }
  }
  bytes small(*size - 1);
  RELOCO_FUZZ_CHECK(!write_jpeg(p, small, pack, how));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::uint8_t what = in.take_byte();
  const auto f = static_cast<picture_format>(in.take_byte() % reloco::picture_format_count);
  if (what % 4 != 0) {
    read(in.bytes(), f);
  } else {
    write(in.bytes(), f);
  }
  return 0;
}
