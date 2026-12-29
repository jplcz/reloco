// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pixel_convert.hpp
 * @brief Converts pictures (`picture.hpp`) from one format to another, for a display, a file, or a printer, in the
 * caller's memory.
 *
 * @code
 * auto shown = reloco::convert_picture(logo, reloco::picture_format::rgb565_be, out);       // result<picture>
 *
 * reloco::conversion how;
 * how.background = reloco::color{255, 255, 255};       // what shows through where the picture is transparent
 * how.errors = room;                                   // dithers: conversion_errors(width) numbers
 * auto smooth = reloco::convert_picture(photo, reloco::picture_format::rgb332, out, how);
 * @endcode
 *
 * - `out` needs `picture_size(width, height, format)` bytes, and must not be where the picture is.
 * - Without a background, a format that has no alpha gets the colours as they are, as if nothing were transparent.
 * - Dithering (Floyd and Steinberg) hands on to the pixels around it what a pixel could not show, so that few colours
 *   look like many. Without it, each pixel gets the closest colour there is.
 * - `indexed_picture.hpp` has pictures with a palette, and `yuv.hpp` those of cameras and videos.
 */

#include "array.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "picture.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief The size of `conversion::errors` for pictures of this width. */
[[nodiscard]] constexpr std::size_t conversion_errors(std::uint32_t width) noexcept {
  return (std::size_t{width} + 2) * 3;
}

struct RELOCO_POINTER conversion {
  optional<color> background{}; ///< To put the picture on; the result has no transparent pixels then.
  span<std::int16_t> errors{};  ///< `conversion_errors(width)` numbers, whatever is in them; empty: no dithering.
};

/** @brief @p top as it looks in front of @p bottom. */
[[nodiscard]] constexpr color blend(const color &top, const color &bottom) noexcept {
  if (top.a == 255) {
    return top;
  }
  const std::uint32_t behind = bottom.a * (255U - top.a); // both of 255 parts
  const std::uint32_t whole = top.a * 255U + behind;
  if (whole == 0) {
    return {0, 0, 0, 0};
  }
  const auto mix = [&](std::uint8_t t, std::uint8_t b) noexcept {
    return static_cast<std::uint8_t>((t * (top.a * 255U) + b * behind + whole / 2U) / whole);
  };
  return {mix(top.r, bottom.r), mix(top.g, bottom.g), mix(top.b, bottom.b),
          static_cast<std::uint8_t>((whole + 127U) / 255U)};
}

namespace detail::pixels {

/** @brief Spreads what the pixels of a row could not show over those to come. */
class RELOCO_POINTER diffuser {
public:
  /** @brief @p errors: `conversion_errors(width)`, or nothing for no dithering. */
  diffuser(span<std::int16_t> errors RELOCO_LIFETIMEBOUND) noexcept : errors_(errors) { // NOLINT: from what it is
    errors_.fill(0);
  }
  [[nodiscard]] bool active() const noexcept { return !errors_.empty(); }
  void begin_row() noexcept {
    at_ = 0;
    right_.fill(0);
    corner_.fill(0);
  }
  /** @brief The next pixel, with what is left of those before it. */
  [[nodiscard]] color wanted(const color &c) const noexcept {
    const span<const std::int16_t> above = errors_.subspan(at_ + 3, 3);
    const auto part = [&](std::uint8_t v, std::size_t i) noexcept {
      return static_cast<std::uint8_t>(std::clamp((v * 16 + 8 + above[i] + right_[i]) >> 4, 0, 255));
    };
    return {part(c.r, 0), part(c.g, 1), part(c.b, 2), c.a};
  }
  /** @brief What came out for it. */
  void got(const color &want, const color &is) noexcept {
    const array<int, 3> error{{want.r - is.r, want.g - is.g, want.b - is.b}};
    const span<std::int16_t> below = errors_.subspan(at_, 6);
    for (std::size_t i = 0; i < 3; ++i) {
      below[i] = static_cast<std::int16_t>(below[i] + 3 * error[i]);
      below[i + 3] = static_cast<std::int16_t>(corner_[i] + 5 * error[i]);
      corner_[i] = error[i];
      right_[i] = 7 * error[i];
    }
    at_ += 3;
  }

private:
  span<std::int16_t> errors_; // for the pixel x: at 3 * (x + 1); up to `at_` of the next row, then of this one
  std::size_t at_{0};
  array<int, 3> right_{};
  array<int, 3> corner_{};
};

/** @brief What is left of a colour in a format. */
[[nodiscard]] constexpr color shown(const color &c, const layout &l) noexcept {
  if (l.gray) {
    const std::uint8_t v = c.brightness();
    return {v, v, v, c.a};
  }
  return {l.r.load(l.r.store(c.r)), l.g.load(l.g.store(c.g)), l.b.load(l.b.store(c.b)), c.a};
}

/** @brief The background, and the dithering, for some pixels of a row. */
RELOCO_NOINLINE inline void prepare(span<color> some, const optional<color> &background, diffuser &d,
                                    const layout &l) noexcept {
  if (background.has_value()) {
    for (color &c : some) {
      c = blend(c, *background);
    }
  }
  if (d.active()) {
    for (color &c : some) {
      const color want = d.wanted(c);
      const color is = shown(want, l);
      d.got(want, is);
      c = is;
    }
  }
}

} // namespace detail::pixels

/**
 * @brief The picture @p from in another format, at the front of @p out. `invalid_argument` if its pixels are not all
 * there, or `how.errors` has another size than it should; `capacity_exceeded` if @p out is too small.
 */
[[nodiscard]] RELOCO_NOINLINE inline result<picture> convert_picture(const picture &from, picture_format to,
                                                                     span<std::byte> out RELOCO_LIFETIMEBOUND,
                                                                     const conversion &how = {}) noexcept {
  if (!from.is_valid() || (!how.errors.empty() && how.errors.size() != conversion_errors(from.width))) {
    return reloco::unexpected(error::invalid_argument);
  }
  const std::size_t size = picture_size(from.width, from.height, to);
  if (size > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const std::size_t in_step = bytes_per_pixel(from.format);
  const std::size_t out_step = bytes_per_pixel(to);
  const detail::pixels::layout l = detail::pixels::layout_of(to);
  detail::pixels::diffuser d(how.errors);
  array<color, detail::pixels::block> block{};
  std::size_t at = 0;
  for (std::uint32_t y = 0; y < from.height; ++y) {
    const span<const std::byte> row = from.row(y);
    d.begin_row();
    for (std::size_t x = 0; x < from.width;) {
      const span<color> some = block.as_span().first(std::min<std::size_t>(block.size(), from.width - x));
      load_pixels(row.subspan(x * in_step), from.format, some);
      if (d.active() || how.background.has_value()) {
        detail::pixels::prepare(some, how.background, d, l);
      }
      store_pixels(some, out.subspan(at, some.size() * out_step), to);
      at += some.size() * out_step;
      x += some.size();
    }
  }
  picture p;
  p.pixels = out.first(size);
  p.width = from.width;
  p.height = from.height;
  p.format = to;
  return p;
}

} // namespace reloco
