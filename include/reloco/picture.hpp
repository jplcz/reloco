// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file picture.hpp
 * @brief The pixels of a picture in the caller's memory, which `png.hpp` and `qoi.hpp` read and write, and
 * `pixel_convert.hpp` converts.
 */

#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/**
 * @brief What a pixel is in memory. Names with an 8 list its bytes in the order of their addresses. The others are
 * parts of a number, listed from its highest bits, whose lowest byte comes first.
 */
enum class picture_format : std::uint8_t {
  gray8, ///< Brightness.
  gray_alpha8,
  rgb8,
  bgr8,
  rgba8, ///< Alpha 0 is transparent, 255 is not; it was not multiplied into the colours.
  bgra8, ///< On little-endian machines this is a `uint32_t` 0xAARRGGBB, as many displays have it.
  argb8,
  abgr8,
  rgbx8, ///< The last byte means nothing.
  bgrx8,
  rgb565,
  rgb565_be, ///< With the highest byte first, as small displays on SPI want it.
  bgr565,
  rgb555, ///< The highest bit means nothing.
  argb1555,
  argb4444,
  rgb332,
  xrgb2101010, ///< 10 bits each, of which the upper 8 are used here.
};
inline constexpr std::size_t picture_format_count = 18;

/** @brief One pixel, in sRGB, as nearly all pictures are. */
struct color {
  std::uint8_t r{0};
  std::uint8_t g{0};
  std::uint8_t b{0};
  std::uint8_t a{255}; ///< 0 is transparent.
  friend constexpr bool operator==(const color &x, const color &y) noexcept {
    return x.r == y.r && x.g == y.g && x.b == y.b && x.a == y.a;
  }
  friend constexpr bool operator!=(const color &x, const color &y) noexcept { return !(x == y); }
  /** @brief How bright it is (BT.601). */
  [[nodiscard]] constexpr std::uint8_t brightness() const noexcept {
    return static_cast<std::uint8_t>((r * 77U + g * 150U + b * 29U + 128U) >> 8U);
  }
};

namespace detail::pixels {

/** @brief Where one colour is in a pixel, as a little-endian number. */
struct part {
  std::uint8_t shift{0};
  std::uint8_t bits{0};
  [[nodiscard]] constexpr std::uint32_t most() const noexcept { return (std::uint32_t{1} << bits) - 1U; }
  /** @brief From 0 to 255, however many bits it has; 255 if it has none. */
  [[nodiscard]] constexpr std::uint8_t load(std::uint32_t word) const noexcept {
    if (bits == 0) {
      return 255;
    }
    const std::uint32_t v = word >> shift & most();
    return static_cast<std::uint8_t>(bits == 8 ? v : (v * 255U + most() / 2U) / most());
  }
  [[nodiscard]] constexpr std::uint32_t store(std::uint8_t v) const noexcept {
    return bits == 0 ? 0 : (bits == 8 ? v : (v * most() + 127U) / 255U) << shift;
  }
};
struct layout {
  std::uint8_t bytes{0};
  part r{};
  part g{};
  part b{};
  part a{};
  bool gray{false};
  bool big_endian{false};
  std::uint32_t unused{0}; // bits that are always set
};
[[nodiscard]] constexpr layout layout_of(picture_format f) noexcept {
  switch (f) {
  case picture_format::gray8:
    return {1, {0, 8}, {0, 8}, {0, 8}, {}, true};
  case picture_format::gray_alpha8:
    return {2, {0, 8}, {0, 8}, {0, 8}, {8, 8}, true};
  case picture_format::rgb8:
    return {3, {0, 8}, {8, 8}, {16, 8}};
  case picture_format::bgr8:
    return {3, {16, 8}, {8, 8}, {0, 8}};
  case picture_format::rgba8:
    return {4, {0, 8}, {8, 8}, {16, 8}, {24, 8}};
  case picture_format::bgra8:
    return {4, {16, 8}, {8, 8}, {0, 8}, {24, 8}};
  case picture_format::argb8:
    return {4, {8, 8}, {16, 8}, {24, 8}, {0, 8}};
  case picture_format::abgr8:
    return {4, {24, 8}, {16, 8}, {8, 8}, {0, 8}};
  case picture_format::rgbx8:
    return {4, {0, 8}, {8, 8}, {16, 8}, {}, false, false, 0xFF000000U};
  case picture_format::bgrx8:
    return {4, {16, 8}, {8, 8}, {0, 8}, {}, false, false, 0xFF000000U};
  case picture_format::rgb565:
    return {2, {11, 5}, {5, 6}, {0, 5}};
  case picture_format::rgb565_be:
    return {2, {11, 5}, {5, 6}, {0, 5}, {}, false, true};
  case picture_format::bgr565:
    return {2, {0, 5}, {5, 6}, {11, 5}};
  case picture_format::rgb555:
    return {2, {10, 5}, {5, 5}, {0, 5}};
  case picture_format::argb1555:
    return {2, {10, 5}, {5, 5}, {0, 5}, {15, 1}};
  case picture_format::argb4444:
    return {2, {8, 4}, {4, 4}, {0, 4}, {12, 4}};
  case picture_format::rgb332:
    return {1, {5, 3}, {2, 3}, {0, 2}};
  case picture_format::xrgb2101010:
    return {4, {20, 10}, {10, 10}, {0, 10}};
  }
  return {4, {0, 8}, {8, 8}, {16, 8}, {24, 8}};
}

/** @brief The pixel @p i of @p from, which the caller knows to have it. */
template <picture_format F>
[[nodiscard]] RELOCO_UNSAFE("callers pass the number of a pixel that is there") constexpr color
    load(span<const std::byte> from, std::size_t i) noexcept {
  constexpr layout l = layout_of(F);
  std::uint32_t word = 0;
  for (std::size_t n = 0; n < l.bytes; ++n) {
    RELOCO_UNSAFE("the pixel is there, by the contract") {
      word |= std::to_integer<std::uint32_t>(from.unchecked_at(i * l.bytes + n))
              << 8U * (l.big_endian ? l.bytes - 1U - n : n);
    }
  }
  return {l.r.load(word), l.g.load(word), l.b.load(word), l.a.load(word)};
}
template <picture_format F>
RELOCO_UNSAFE("callers pass the number of a pixel that is there")
constexpr void store(const color &c, span<std::byte> to, std::size_t i) noexcept {
  constexpr layout l = layout_of(F);
  const std::uint32_t word = l.gray ? l.r.store(c.brightness()) | l.a.store(c.a)
                                    : l.r.store(c.r) | l.g.store(c.g) | l.b.store(c.b) | l.a.store(c.a) | l.unused;
  for (std::size_t n = 0; n < l.bytes; ++n) {
    RELOCO_UNSAFE("the pixel is there, by the contract") {
      to.unchecked_at(i * l.bytes + n) =
          static_cast<std::byte>(word >> 8U * (l.big_endian ? l.bytes - 1U - n : n) & 0xFFU);
    }
  }
}

/** @brief Calls @p f with the format as a type, so that the code for it knows it. */
template <typename Function> constexpr void with_format(picture_format f, Function &&call) noexcept {
  switch (f) {
  case picture_format::gray8:
    call(std::integral_constant<picture_format, picture_format::gray8>());
    return;
  case picture_format::gray_alpha8:
    call(std::integral_constant<picture_format, picture_format::gray_alpha8>());
    return;
  case picture_format::rgb8:
    call(std::integral_constant<picture_format, picture_format::rgb8>());
    return;
  case picture_format::bgr8:
    call(std::integral_constant<picture_format, picture_format::bgr8>());
    return;
  case picture_format::rgba8:
    call(std::integral_constant<picture_format, picture_format::rgba8>());
    return;
  case picture_format::bgra8:
    call(std::integral_constant<picture_format, picture_format::bgra8>());
    return;
  case picture_format::argb8:
    call(std::integral_constant<picture_format, picture_format::argb8>());
    return;
  case picture_format::abgr8:
    call(std::integral_constant<picture_format, picture_format::abgr8>());
    return;
  case picture_format::rgbx8:
    call(std::integral_constant<picture_format, picture_format::rgbx8>());
    return;
  case picture_format::bgrx8:
    call(std::integral_constant<picture_format, picture_format::bgrx8>());
    return;
  case picture_format::rgb565:
    call(std::integral_constant<picture_format, picture_format::rgb565>());
    return;
  case picture_format::rgb565_be:
    call(std::integral_constant<picture_format, picture_format::rgb565_be>());
    return;
  case picture_format::bgr565:
    call(std::integral_constant<picture_format, picture_format::bgr565>());
    return;
  case picture_format::rgb555:
    call(std::integral_constant<picture_format, picture_format::rgb555>());
    return;
  case picture_format::argb1555:
    call(std::integral_constant<picture_format, picture_format::argb1555>());
    return;
  case picture_format::argb4444:
    call(std::integral_constant<picture_format, picture_format::argb4444>());
    return;
  case picture_format::rgb332:
    call(std::integral_constant<picture_format, picture_format::rgb332>());
    return;
  case picture_format::xrgb2101010:
    call(std::integral_constant<picture_format, picture_format::xrgb2101010>());
    return;
  }
}

} // namespace detail::pixels

[[nodiscard]] constexpr std::size_t bytes_per_pixel(picture_format f) noexcept {
  return detail::pixels::layout_of(f).bytes;
}
[[nodiscard]] constexpr bool has_alpha(picture_format f) noexcept { return detail::pixels::layout_of(f).a.bits != 0; }
[[nodiscard]] constexpr bool is_gray(picture_format f) noexcept { return detail::pixels::layout_of(f).gray; }

/** @brief Reads as many pixels as @p to takes. They have to be there. */
RELOCO_NOINLINE inline void load_pixels(span<const std::byte> from, picture_format f, span<color> to) noexcept {
  RELOCO_ASSERT(from.size() / bytes_per_pixel(f) >= to.size(), "picture: fewer pixels than asked for");
  detail::pixels::with_format(f, [from, to](auto format) noexcept {
    for (std::size_t i = 0; i < to.size(); ++i) {
      RELOCO_UNSAFE("both have the pixel i: checked above, for all of them") {
        to.unchecked_at(i) = detail::pixels::load<decltype(format)::value>(from, i);
      }
    }
  });
}
/** @brief Writes all of @p from, each as close as the format can. There has to be room. */
RELOCO_NOINLINE inline void store_pixels(span<const color> from, span<std::byte> to, picture_format f) noexcept {
  RELOCO_ASSERT(to.size() / bytes_per_pixel(f) >= from.size(), "picture: no room for the pixels");
  detail::pixels::with_format(f, [from, to](auto format) noexcept {
    for (std::size_t i = 0; i < from.size(); ++i) {
      RELOCO_UNSAFE("both have the pixel i: checked above, for all of them") {
        detail::pixels::store<decltype(format)::value>(from.unchecked_at(i), to, i);
      }
    }
  });
}

/** @brief A picture: rows from top to bottom, of pixels from left to right. */
struct RELOCO_POINTER picture {
  span<const std::byte> pixels{};
  std::uint32_t width{0};
  std::uint32_t height{0};
  picture_format format{picture_format::rgba8};
  std::size_t stride{0}; ///< Bytes from one row to the next; 0: there is nothing between them.

  [[nodiscard]] constexpr std::size_t row_bytes() const noexcept { return width * bytes_per_pixel(format); }
  /** @brief Whether there are pixels, all of them within `pixels`. */
  [[nodiscard]] constexpr bool is_valid() const noexcept {
    if (width == 0 || height == 0 || width > pixels.size() / bytes_per_pixel(format)) {
      return false;
    }
    const std::size_t row = row_bytes();
    const std::size_t step = stride == 0 ? row : stride;
    return step >= row && row <= pixels.size() && (pixels.size() - row) / step >= height - std::size_t{1};
  }
  /** @brief The pixels of the row @p y, for a valid picture that has it. */
  [[nodiscard]] constexpr span<const std::byte> row(std::uint32_t y) const noexcept {
    return pixels.skip_chunks(y, stride == 0 ? row_bytes() : stride).first(row_bytes());
  }
};

/** @brief The bytes that the pixels of such a picture take, one after another; the largest number if none could hold
 * them. */
[[nodiscard]] constexpr std::size_t picture_size(std::uint32_t width, std::uint32_t height, picture_format f) noexcept {
  constexpr std::size_t most = static_cast<std::size_t>(-1);
  const std::size_t pixel = bytes_per_pixel(f);
  return width == 0 || height <= most / pixel / width ? width * pixel * height : most;
}

namespace detail::pixels {
/** @brief How many pixels are converted at once: on the stack, so not many. */
inline constexpr std::size_t block = 16;
} // namespace detail::pixels

} // namespace reloco
