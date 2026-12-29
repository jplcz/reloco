// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file picture.hpp
 * @brief The pixels of a picture in the caller's memory, which `png.hpp` and `qoi.hpp` read and write.
 */

#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief What the bytes of a pixel are, in the order of their addresses. */
enum class picture_format : std::uint8_t {
  gray8, ///< Brightness.
  rgb8,
  rgba8, ///< Alpha 0 is transparent, 255 is not; it was not multiplied into the colours.
  bgra8, ///< On little-endian machines this is a `uint32_t` 0xAARRGGBB, as many displays have it.
};

[[nodiscard]] constexpr std::size_t bytes_per_pixel(picture_format f) noexcept {
  return f == picture_format::gray8 ? 1 : f == picture_format::rgb8 ? 3 : 4;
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
    return pixels.subspan((stride == 0 ? row_bytes() : stride) * y, row_bytes());
  }
};

} // namespace reloco
