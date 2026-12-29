// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file qoi.hpp
 * @brief Reads and writes pictures in the "Quite OK Image Format" (.qoi): a little larger than PNG, many times faster,
 * and with 256 bytes of memory besides the picture's own, which are yours, too.
 *
 * @code
 * reloco::qoi_workspace work;
 * auto size = reloco::write_qoi(picture, out, work);                // result<std::size_t>; qoi_bound(picture) is
 * enough
 *
 * auto info = reloco::read_qoi_info(file);                          // result: width, height
 * if (info && info->room(reloco::picture_format::rgba8) <= memory.size()) {
 *   auto p = reloco::read_qoi(file, reloco::picture_format::rgba8, memory, work);  // result<picture>, in the memory
 * }
 * @endcode
 *
 * A file that is no picture is `bad_message`, and so is one that ends too early; too little room is
 * `capacity_exceeded`.
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "picture.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace reloco {

struct qoi_info {
  std::uint32_t width{0};
  std::uint32_t height{0};
  bool alpha{false}; ///< Whether anything may be transparent.
  /** @brief The bytes that the pixels need; the largest number there is if no memory could hold them. */
  [[nodiscard]] constexpr std::size_t room(picture_format f) const noexcept {
    const std::size_t pixel = bytes_per_pixel(f);
    constexpr std::size_t most = std::numeric_limits<std::size_t>::max();
    return width == 0 || height <= most / pixel / width ? width * pixel * height : most;
  }
};

namespace detail::qoi {

struct pixel {
  std::uint8_t r{0};
  std::uint8_t g{0};
  std::uint8_t b{0};
  std::uint8_t a{255};
  friend constexpr bool operator==(const pixel &x, const pixel &y) noexcept {
    return x.r == y.r && x.g == y.g && x.b == y.b && x.a == y.a;
  }
};
[[nodiscard]] constexpr std::size_t place(const pixel &p) noexcept {
  return (p.r * 3U + p.g * 5U + p.b * 7U + p.a * 11U) % 64U;
}
[[nodiscard]] constexpr std::uint8_t low(unsigned v) noexcept { return static_cast<std::uint8_t>(v & 0xFFU); }

inline constexpr std::size_t header_size = 14;
inline constexpr std::size_t end_size = 8; // seven times 0, and 1

[[nodiscard]] constexpr pixel load(span<const std::byte> at, picture_format f) noexcept {
  const auto byte = [&at](std::size_t i) noexcept { return std::to_integer<std::uint8_t>(at[i]); };
  switch (f) {
  case picture_format::gray8:
    return {byte(0), byte(0), byte(0), 255};
  case picture_format::rgb8:
    return {byte(0), byte(1), byte(2), 255};
  case picture_format::rgba8:
    return {byte(0), byte(1), byte(2), byte(3)};
  case picture_format::bgra8:
    return {byte(2), byte(1), byte(0), byte(3)};
  }
  return {};
}
constexpr void store(const pixel &p, span<std::byte> at, picture_format f) noexcept {
  switch (f) {
  case picture_format::gray8:
    at[0] = static_cast<std::byte>((p.r * 77U + p.g * 150U + p.b * 29U + 128U) >> 8U); // BT.601
    return;
  case picture_format::rgb8:
  case picture_format::rgba8:
    at[0] = std::byte{p.r};
    at[1] = std::byte{p.g};
    at[2] = std::byte{p.b};
    break;
  case picture_format::bgra8:
    at[0] = std::byte{p.b};
    at[1] = std::byte{p.g};
    at[2] = std::byte{p.r};
    break;
  }
  if (f != picture_format::rgb8) {
    at[3] = std::byte{p.a};
  }
}

/** @brief The bytes of a file, one after another; the caller knows that there is room. */
struct RELOCO_POINTER output {
  void put(unsigned v) noexcept { out[size++] = std::byte{low(v)}; }
  [[nodiscard]] std::size_t left() const noexcept { return out.size() - size; }
  span<std::byte> out;
  std::size_t size{0};
};

} // namespace detail::qoi

/** @brief Memory for `read_qoi` and `write_qoi`. Reusable, one call at a time; contents don't matter. */
struct qoi_workspace {
  array<detail::qoi::pixel, 64> seen{};
};

/** @brief The size of the picture in @p file. */
[[nodiscard]] inline result<qoi_info> read_qoi_info(span<const std::byte> file) noexcept {
  const auto byte = [&file](std::size_t i) noexcept { return std::to_integer<std::uint32_t>(file[i]); };
  if (file.size() < detail::qoi::header_size || byte(0) != 'q' || byte(1) != 'o' || byte(2) != 'i' || byte(3) != 'f') {
    return reloco::unexpected(error::bad_message);
  }
  qoi_info info;
  for (std::size_t i = 0; i < 4; ++i) {
    info.width = info.width << 8U | byte(4 + i);
    info.height = info.height << 8U | byte(8 + i);
  }
  info.alpha = byte(12) == 4;
  if (info.width == 0 || info.height == 0 || (byte(12) != 3 && byte(12) != 4) || byte(13) > 1) {
    return reloco::unexpected(error::bad_message);
  }
  return info;
}

/** @brief Reads the picture in @p file into the front of @p out. Without alpha, transparency is just left out. */
[[nodiscard]] inline result<picture> read_qoi(span<const std::byte> file, picture_format format,
                                              span<std::byte> out RELOCO_LIFETIMEBOUND, qoi_workspace &work) noexcept {
  using namespace detail::qoi;
  const auto info = read_qoi_info(file);
  if (!info) {
    return reloco::unexpected(info.error());
  }
  const std::size_t size = info->room(format);
  if (size > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const std::size_t step = bytes_per_pixel(format);
  work.seen.fill(pixel{0, 0, 0, 0});
  pixel p;
  unsigned run = 0;
  std::size_t in = header_size;
  for (std::size_t at = 0; at < size; at += step) {
    if (run != 0) {
      --run;
    } else {
      const std::size_t left = file.size() - in;
      const unsigned tag = left != 0 ? std::to_integer<unsigned>(file[in]) : 0;
      const std::size_t length = tag == 0xFFU ? 5 : tag == 0xFEU ? 4 : tag >> 6U == 2U ? 2 : 1;
      if (left < length) {
        return reloco::unexpected(error::bad_message);
      }
      const auto byte = [&file, in](std::size_t i) noexcept { return std::to_integer<std::uint8_t>(file[in + i]); };
      if (tag >= 0xFEU) {
        p = {byte(1), byte(2), byte(3), tag == 0xFFU ? byte(4) : p.a};
      } else if (tag >> 6U == 0) {
        p = work.seen[tag];
      } else if (tag >> 6U == 1) {
        p = {low(p.r + (tag >> 4U & 3U) - 2U), low(p.g + (tag >> 2U & 3U) - 2U), low(p.b + (tag & 3U) - 2U), p.a};
      } else if (tag >> 6U == 2) {
        const unsigned green = (tag & 63U) - 32U;
        const unsigned more = byte(1);
        p = {low(p.r + green + (more >> 4U) - 8U), low(p.g + green), low(p.b + green + (more & 15U) - 8U), p.a};
      } else {
        run = tag & 63U;
      }
      in += length;
      work.seen[place(p)] = p;
    }
    store(p, out.subspan(at, step), format);
  }
  if (run != 0 || file.size() - in < end_size) {
    return reloco::unexpected(error::bad_message);
  }
  picture result;
  result.pixels = out.first(size);
  result.width = info->width;
  result.height = info->height;
  result.format = format;
  return result;
}

/** @brief A size that is always enough for `write_qoi`. */
[[nodiscard]] constexpr std::size_t qoi_bound(const picture &p) noexcept {
  const bool alpha = p.format == picture_format::rgba8 || p.format == picture_format::bgra8;
  return detail::qoi::header_size + detail::qoi::end_size +
         std::size_t{p.width} * p.height * (alpha ? std::size_t{5} : std::size_t{4});
}

/** @brief Writes @p p as a .qoi file: its size. `invalid_argument` for a picture whose pixels are not all there. */
[[nodiscard]] inline result<std::size_t> write_qoi(const picture &p, span<std::byte> out,
                                                   qoi_workspace &work) noexcept {
  using namespace detail::qoi;
  if (!p.is_valid()) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (out.size() < header_size) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const std::size_t step = bytes_per_pixel(p.format);
  output o{out};
  o.put('q');
  o.put('o');
  o.put('i');
  o.put('f');
  for (unsigned shift = 32; shift != 0; shift -= 8) {
    o.put(p.width >> (shift - 8U));
  }
  for (unsigned shift = 32; shift != 0; shift -= 8) {
    o.put(p.height >> (shift - 8U));
  }
  o.put(step == 4 ? 4 : 3);
  o.put(0); // sRGB
  work.seen.fill(pixel{0, 0, 0, 0});
  pixel last;
  unsigned run = 0;
  for (std::uint32_t y = 0; y < p.height; ++y) {
    const span<const std::byte> row = p.row(y);
    for (std::size_t at = 0; at < row.size(); at += step) {
      const pixel now = load(row.subspan(at, step), p.format);
      if (o.left() < 6) { // the most that one pixel takes, with the run before it
        return reloco::unexpected(error::capacity_exceeded);
      }
      if (now == last) {
        if (++run == 62) {
          o.put(0xC0U | (run - 1U));
          run = 0;
        }
        continue;
      }
      if (run != 0) {
        o.put(0xC0U | (run - 1U));
        run = 0;
      }
      const std::size_t where = place(now);
      const unsigned r = low(static_cast<unsigned>(now.r) - last.r);
      const unsigned g = low(static_cast<unsigned>(now.g) - last.g);
      const unsigned b = low(static_cast<unsigned>(now.b) - last.b);
      const unsigned rg = low(r - g + 8U);
      const unsigned bg = low(b - g + 8U);
      if (work.seen[where] == now) {
        o.put(static_cast<unsigned>(where));
      } else if (now.a != last.a) {
        o.put(0xFF);
        o.put(now.r);
        o.put(now.g);
        o.put(now.b);
        o.put(now.a);
      } else if (low(r + 2U) < 4 && low(g + 2U) < 4 && low(b + 2U) < 4) {
        o.put(0x40U | static_cast<unsigned>(low(r + 2U)) << 4U | static_cast<unsigned>(low(g + 2U)) << 2U |
              low(b + 2U));
      } else if (low(g + 32U) < 64 && rg < 16 && bg < 16) {
        o.put(0x80U | low(g + 32U));
        o.put(rg << 4U | bg);
      } else {
        o.put(0xFE);
        o.put(now.r);
        o.put(now.g);
        o.put(now.b);
      }
      work.seen[where] = now;
      last = now;
    }
  }
  if (o.left() < end_size + (run != 0 ? 1U : 0U)) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  if (run != 0) {
    o.put(0xC0U | (run - 1U));
  }
  for (std::size_t i = 1; i < end_size; ++i) {
    o.put(0);
  }
  o.put(1);
  return o.size;
}

} // namespace reloco
