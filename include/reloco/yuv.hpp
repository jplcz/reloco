// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file yuv.hpp
 * @brief Pictures of cameras and videos, which have brightness (Y) for each pixel, and colour (U and V) only for two or
 * four together: from and to the formats of `picture.hpp`, in integers, in the caller's memory.
 *
 * @code
 * reloco::yuv_picture frame;
 * frame.bytes = buffer;                                      // of a camera
 * frame.width = 640;
 * frame.height = 480;
 * frame.layout = reloco::yuv_layout::yuyv;
 * auto shown = reloco::convert_yuv(frame, reloco::picture_format::rgb565, out);              // result<picture>
 *
 * auto video = reloco::make_yuv(screen, reloco::yuv_layout::nv12, reloco::yuv_matrix::bt709,
 *                               reloco::yuv_range::limited, memory);                         // result<yuv_picture>
 * @endcode
 *
 * - **Matrix and range are not in the data**: ask the camera or the video. Usually it is BT.601 up to 576 lines and
 *   BT.709 above, `limited` for video and `full` for JPEG and many webcams. The wrong ones give wrong colours.
 * - Reading gives all pixels that share a colour the same U and V; writing takes the average of the pixels.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "picture.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace reloco {

/** @brief Where the values are. */
enum class yuv_layout : std::uint8_t {
  i420, ///< All Y, then all U, then all V; colour for 2 by 2 pixels.
  nv12, ///< All Y, then U and V in turns; colour for 2 by 2 pixels.
  nv21, ///< All Y, then V and U in turns; colour for 2 by 2 pixels.
  yuyv, ///< Y, U, Y, V for two pixels next to each other (YUY2).
  uyvy, ///< U, Y, V, Y for two pixels next to each other.
};
/** @brief Which mixture of red, green and blue is bright. */
enum class yuv_matrix : std::uint8_t { bt601, bt709, bt2020 };
/** @brief Whether black is 0 and white 255 (`full`), or 16 and 235 (`limited`). */
enum class yuv_range : std::uint8_t { limited, full };

namespace detail::yuv {

[[nodiscard]] constexpr bool is_packed(yuv_layout l) noexcept { return l == yuv_layout::yuyv || l == yuv_layout::uyvy; }
[[nodiscard]] constexpr std::size_t row_bytes(std::uint32_t width, yuv_layout l) noexcept {
  return is_packed(l) ? (std::size_t{width} / 2 + width % 2) * 4 : width;
}
/** @brief a * b + c, or the largest number if that is too much. */
[[nodiscard]] constexpr std::size_t times_plus(std::size_t a, std::size_t b, std::size_t c) noexcept {
  constexpr std::size_t most = std::numeric_limits<std::size_t>::max();
  return b != 0 && a > (most - c) / b ? most : a * b + c;
}
/** @brief The bytes of a picture whose rows of Y are @p stride bytes apart. */
[[nodiscard]] constexpr std::size_t size_of(std::uint32_t height, yuv_layout l, std::size_t stride) noexcept {
  const std::size_t luma = times_plus(stride, height, 0);
  if (is_packed(l)) {
    return luma;
  }
  const std::size_t rows = std::size_t{height} / 2 + height % 2;
  return times_plus(l == yuv_layout::i420 ? (stride / 2 + stride % 2) * 2 : stride + stride % 2, rows, luma);
}

/** @brief The values of some rows: from `at` on, every `step` bytes. */
struct RELOCO_POINTER values {
  span<const std::byte> from{};
  std::size_t step{1};
};

} // namespace detail::yuv

/** @brief The bytes of such a picture whose rows touch; the largest number if no memory could hold them. */
[[nodiscard]] constexpr std::size_t yuv_size(std::uint32_t width, std::uint32_t height, yuv_layout l) noexcept {
  return detail::yuv::size_of(height, l, detail::yuv::row_bytes(width, l));
}

struct RELOCO_POINTER yuv_picture {
  span<const std::byte> bytes{};
  std::uint32_t width{0};
  std::uint32_t height{0};
  yuv_layout layout{yuv_layout::nv12};
  yuv_matrix matrix{yuv_matrix::bt601};
  yuv_range range{yuv_range::limited};
  /** @brief Bytes from one row of Y to the next; 0: there is nothing between them. Rows of U and V together are as far
   * apart, those of `i420` half as far each. */
  std::size_t stride{0};

  [[nodiscard]] constexpr std::size_t row_stride() const noexcept {
    return stride == 0 ? detail::yuv::row_bytes(width, layout) : stride;
  }
  /** @brief Whether there are pixels, all of them within `bytes`. */
  [[nodiscard]] constexpr bool is_valid() const noexcept {
    return width != 0 && height != 0 && row_stride() >= detail::yuv::row_bytes(width, layout) &&
           detail::yuv::size_of(height, layout, row_stride()) <= bytes.size();
  }
};

namespace detail::yuv {

/** @brief The numbers of a matrix and a range, of 65536 parts. */
struct factors {
  std::int32_t y{0}; // from Y
  std::int32_t rv{0};
  std::int32_t gu{0};
  std::int32_t gv{0};
  std::int32_t bu{0};
  std::int32_t black{0};
  std::int32_t yr{0}; // to Y
  std::int32_t yg{0};
  std::int32_t yb{0};
  std::int32_t ur{0};
  std::int32_t ub{0};
  std::int32_t vr{0};
  std::int32_t vb{0};
};
[[nodiscard]] constexpr factors factors_of(yuv_matrix m, yuv_range range) noexcept {
  const std::int64_t r = m == yuv_matrix::bt601 ? 2990 : m == yuv_matrix::bt709 ? 2126 : 2627; // of 10000
  const std::int64_t b = m == yuv_matrix::bt601 ? 1140 : m == yuv_matrix::bt709 ? 722 : 593;
  constexpr std::int64_t all = 10000;
  constexpr std::int64_t one = 65536;
  const std::int64_t g = all - r - b;
  const bool full = range == yuv_range::full;
  const std::int64_t bright = full ? 255 : 219;
  const std::int64_t colored = full ? 255 : 224;
  const auto ratio = [](std::int64_t a, std::int64_t c) noexcept {
    return static_cast<std::int32_t>((a + (a >= 0 ? c / 2 : -(c / 2))) / c);
  };
  factors f;
  f.black = full ? 0 : 16;
  f.y = ratio(one * 255, bright);
  f.rv = ratio(one * 2 * (all - r) * 255, all * colored);
  f.bu = ratio(one * 2 * (all - b) * 255, all * colored);
  f.gu = ratio(one * 2 * b * (all - b) * 255, g * all * colored);
  f.gv = ratio(one * 2 * r * (all - r) * 255, g * all * colored);
  f.yr = ratio(one * r * bright, all * 255);
  f.yb = ratio(one * b * bright, all * 255);
  f.yg = ratio(one * bright, 255) - f.yr - f.yb; // so that white is white
  f.ur = ratio(-one * r * colored, 2 * (all - b) * 255);
  f.ub = ratio(one * colored, 2 * 255);
  f.vr = f.ub;
  f.vb = ratio(-one * b * colored, 2 * (all - r) * 255);
  return f;
}

[[nodiscard]] constexpr std::uint8_t limit(std::int32_t v) noexcept {
  return static_cast<std::uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
}

/** @brief Where the values of a row are. */
struct RELOCO_POINTER row_values {
  values y{};
  values u{};
  values v{};
};
/** @brief Of a valid picture that has the row. */
[[nodiscard]] RELOCO_NOINLINE inline row_values row_of(const yuv_picture &from, std::uint32_t y) noexcept {
  const std::size_t stride = from.row_stride();
  const std::size_t half = stride / 2 + stride % 2;
  const span<const std::byte> row = from.bytes.skip_chunks(y, stride);
  values luma{row, 1};
  values u;
  values v;
  if (is_packed(from.layout)) {
    const std::size_t first = from.layout == yuv_layout::yuyv ? 0 : 1;
    luma = {row.subspan(first), 2};
    u = {row.subspan(1 - first), 4};
    v = {row.subspan(3 - first), 4};
  } else {
    const span<const std::byte> chroma = from.bytes.skip_chunks(from.height, stride);
    const std::size_t line = y / 2;
    if (from.layout == yuv_layout::i420) {
      u = {chroma.skip_chunks(line, half), 1};
      v = {chroma.skip_chunks(std::size_t{from.height} / 2 + from.height % 2 + line, half), 1};
    } else {
      const std::size_t first = from.layout == yuv_layout::nv12 ? 0 : 1;
      const span<const std::byte> both = chroma.skip_chunks(line * 2, half);
      u = {both.subspan(first), 2};
      v = {both.subspan(1 - first), 2};
    }
  }
  return {luma, u, v};
}

/** @brief The pixels from the number @p x on, which is even. */
RELOCO_NOINLINE inline void load(const factors &f, const row_values &row, std::size_t x, span<color> to) noexcept {
  const values y = row.y;
  const values u = row.u;
  const values v = row.v;
  const std::size_t last = x + to.size() - 1;
  RELOCO_ASSERT(!to.empty() && saturating_product(last, y.step) < y.from.size() &&
                    saturating_product(last / 2, u.step) < u.from.size() &&
                    saturating_product(last / 2, v.step) < v.from.size(),
                "yuv: fewer pixels than asked for");
  for (color &c : to) {
    RELOCO_UNSAFE("x is at most the last pixel, whose values are there: asserted above") {
      const std::int32_t luma =
          (std::to_integer<std::int32_t>(y.from.unchecked_at(x * y.step)) - f.black) * f.y + 32768;
      const std::int32_t cb = std::to_integer<std::int32_t>(u.from.unchecked_at(x / 2 * u.step)) - 128;
      const std::int32_t cr = std::to_integer<std::int32_t>(v.from.unchecked_at(x / 2 * v.step)) - 128;
      // The numbers may be negative: divided, not shifted, which C++17 leaves to the compiler.
      c = {limit((luma + cr * f.rv) / 65536), limit((luma - cb * f.gu - cr * f.gv) / 65536),
           limit((luma + cb * f.bu) / 65536), 255};
    }
    ++x;
  }
}

RELOCO_NOINLINE inline void take_row(const factors &f, const row_values &row, std::uint32_t width, picture_format to,
                                     span<std::byte> out) noexcept {
  const std::size_t step = bytes_per_pixel(to);
  array<color, pixels::block> block{};
  for (std::size_t x = 0; x < width; x += block.size()) {
    const span<color> some = block.as_span().first(std::min<std::size_t>(block.size(), width - x));
    load(f, row, x, some);
    store_pixels(some, out.subspan(x * step, some.size() * step), to);
  }
}

} // namespace detail::yuv

/** @brief The picture @p from in another format, at the front of @p out, which needs `picture_size` bytes.
 * `invalid_argument` if its values are not all there. */
[[nodiscard]] RELOCO_NOINLINE inline result<picture> convert_yuv(const yuv_picture &from, picture_format to,
                                                                 span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
  if (!from.is_valid()) {
    return reloco::unexpected(error::invalid_argument);
  }
  const std::size_t size = picture_size(from.width, from.height, to);
  if (size > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const detail::yuv::factors f = detail::yuv::factors_of(from.matrix, from.range);
  const std::size_t row = from.width * bytes_per_pixel(to);
  for (std::uint32_t y = 0; y < from.height; ++y) {
    detail::yuv::take_row(f, detail::yuv::row_of(from, y), from.width, to, out.nth_chunk(y, row));
  }
  picture p;
  p.pixels = out.first(size);
  p.width = from.width;
  p.height = from.height;
  p.format = to;
  return p;
}

namespace detail::yuv {

/** @brief Sums of the colours of pixels that share U and V. */
struct sums {
  std::uint16_t r{0};
  std::uint16_t g{0};
  std::uint16_t b{0};
  std::uint16_t n{0};
};
inline constexpr std::size_t block = 16;

[[nodiscard]] constexpr std::byte luma(const factors &f, const color &c) noexcept {
  return static_cast<std::byte>(limit((c.r * f.yr + c.g * f.yg + c.b * f.yb + 32768) / 65536 + f.black));
}
[[nodiscard]] constexpr std::byte chroma(const sums &s, std::int32_t red, std::int32_t blue) noexcept {
  const std::int32_t n = s.n;             // 1, 2 or 4
  const std::int32_t green = -red - blue; // so that gray has none
  const auto part = [n](std::int32_t v) noexcept { return (v * 2 + n) / (2 * n); };
  const std::int32_t v = part(s.r) * red + part(s.g) * green + part(s.b) * blue;
  return static_cast<std::byte>(limit((v + 128 * 65536 + 32768) / 65536));
}

/** @brief Writes the Y of some pixels, every @p step bytes, and adds them up in pairs. */
RELOCO_NOINLINE inline void put_luma(const factors &f, span<const color> from, span<std::byte> to, std::size_t step,
                                     span<sums> pairs) noexcept {
  RELOCO_ASSERT(from.empty() ||
                    (saturating_product(from.size() - 1, step) < to.size() && (from.size() - 1) / 2 < pairs.size()),
                "yuv: no room for the pixels");
  for (std::size_t i = 0; i < from.size(); ++i) {
    RELOCO_UNSAFE("the last pixel has room in both: asserted above") {
      const color &c = from.unchecked_at(i);
      to.unchecked_at(i * step) = luma(f, c);
      sums &s = pairs.unchecked_at(i / 2);
      s.r = static_cast<std::uint16_t>(s.r + c.r);
      s.g = static_cast<std::uint16_t>(s.g + c.g);
      s.b = static_cast<std::uint16_t>(s.b + c.b);
      ++s.n;
    }
  }
}

/** @brief Where the values of a row go: the first place, and how far apart they are. */
struct places {
  std::size_t y{0};
  std::size_t y_step{1};
  std::size_t u{0};
  std::size_t v{0};
  std::size_t step{1};
};
[[nodiscard]] constexpr places places_of(const picture &from, yuv_layout l, std::uint32_t y) noexcept {
  const std::size_t stride = row_bytes(from.width, l);
  places p;
  p.y = stride * y;
  if (is_packed(l)) {
    const std::size_t first = l == yuv_layout::uyvy ? 1 : 0;
    p.u = p.y + 1 - first;
    p.v = p.u + 2;
    p.y += first;
    p.y_step = 2;
    p.step = 4;
    return p;
  }
  const std::size_t half = std::size_t{from.width} / 2 + from.width % 2;
  const std::size_t base = stride * from.height;
  if (l == yuv_layout::i420) {
    p.u = base + half * (y / 2);
    p.v = p.u + half * (std::size_t{from.height} / 2 + from.height % 2);
    return p;
  }
  p.step = 2;
  p.u = base + half * 2 * (y / 2) + (l == yuv_layout::nv21 ? 1U : 0U);
  p.v = base + half * 2 * (y / 2) + (l == yuv_layout::nv21 ? 0U : 1U);
  return p;
}
/** @brief Adds up to `block` pixels from the number @p x of the row @p y on, and writes their Y. */
RELOCO_NOINLINE inline void put_row(const factors &f, const picture &from, std::uint32_t y, std::size_t x,
                                    span<std::byte> to, std::size_t step, span<sums> pairs) noexcept {
  array<color, block> some{};
  const span<color> n = some.as_span().first(std::min<std::size_t>(block, from.width - x));
  load_pixels(from.row(y).skip_chunks(x, bytes_per_pixel(from.format)), from.format, n);
  put_luma(f, n, to, step, pairs);
}
/** @brief One row, or two that share U and V. */
RELOCO_NOINLINE inline void put_rows(const factors &f, const picture &from, std::uint32_t y, const places &to, bool two,
                                     span<std::byte> out) noexcept {
  for (std::size_t x = 0; x < from.width; x += block) {
    array<sums, block / 2> pairs{};
    put_row(f, from, y, x, out.subspan(to.y).skip_chunks(x, to.y_step), to.y_step, pairs);
    if (two) {
      put_row(f, from, y + 1, x, out.subspan(to.y).subspan(from.width).subspan(x), 1, pairs);
    }
    std::size_t at = x / 2 * to.step;
    for (const sums &s : pairs) {
      if (s.n == 0) {
        break;
      }
      out[to.u + at] = chroma(s, f.ur, f.ub);
      out[to.v + at] = chroma(s, f.vr, f.vb);
      at += to.step;
    }
  }
}

} // namespace detail::yuv

/** @brief @p from as a picture of a video, at the front of @p out, which needs `yuv_size` bytes. What is transparent is
 * not looked at. `invalid_argument` if its pixels are not all there. */
[[nodiscard]] RELOCO_NOINLINE inline result<yuv_picture> make_yuv(const picture &from, yuv_layout layout,
                                                                  yuv_matrix matrix, yuv_range range,
                                                                  span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
  using namespace detail::yuv;
  if (!from.is_valid()) {
    return reloco::unexpected(error::invalid_argument);
  }
  const std::size_t size = yuv_size(from.width, from.height, layout);
  if (size > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const factors f = factors_of(matrix, range);
  const bool packed = is_packed(layout);
  for (std::uint32_t y = 0; y < from.height;) {
    const bool two = !packed && from.height - y > 1;
    const places to = places_of(from, layout, y);
    put_rows(f, from, y, to, two, out);
    if (packed && from.width % 2 != 0) { // the pixel that is not there looks like the last one
      const std::size_t last = to.y + (from.width - std::size_t{1}) * to.y_step;
      out[last + 2] = out[last];
    }
    y += two ? 2U : 1U;
  }
  yuv_picture p;
  p.bytes = out.first(size);
  p.width = from.width;
  p.height = from.height;
  p.layout = layout;
  p.matrix = matrix;
  p.range = range;
  return p;
}

} // namespace reloco
