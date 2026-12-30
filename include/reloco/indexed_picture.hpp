// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file indexed_picture.hpp
 * @brief Pictures whose pixels are numbers of colours in a palette, in 1, 2, 4 or 8 bits: small icons, and e-paper and
 * other displays that show few colours or grays. All in the caller's memory.
 *
 * @code
 * // A photo on an e-paper display with 4 grays:
 * constexpr auto grays = reloco::gray_palette<2>();
 * auto page = reloco::index_picture(photo, 2, grays, out, how);               // result<indexed_picture>; how: see
 * below
 *
 * // As few bytes as possible for a screenshot, with the colours that fit it best:
 * static reloco::palette_workspace work;                                      // 21 KiB
 * reloco::array<reloco::color, 256> colors;
 * auto n = reloco::make_palette(screen, colors, work);                        // result<std::size_t>: how many
 * auto small = reloco::index_picture(screen, 8, colors.as_span().first(*n), out, {}, work);
 *
 * auto back = reloco::convert_picture(*small, reloco::picture_format::rgb565, pixels);      // result<picture>
 * @endcode
 *
 * - The leftmost pixel is in the highest bits of a byte, and each row begins with a new byte, as in PNG, which
 *   `write_png` writes them as.
 * - `conversion` (see `pixel_convert.hpp`) has a background and dithering, which makes most of few colours.
 * - `make_palette` gives the picture's own colours if they are few enough, and otherwise some that are close to all.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "picture.hpp"
#include "pixel_convert.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief A picture with a palette. */
struct RELOCO_POINTER indexed_picture {
  span<const std::byte> pixels{};
  std::uint32_t width{0};
  std::uint32_t height{0};
  unsigned bits{8}; ///< Of a pixel: 1, 2, 4 or 8.
  span<const color> palette{};
  std::size_t stride{0}; ///< Bytes from one row to the next; 0: there is nothing between them.

  [[nodiscard]] constexpr std::size_t row_bytes() const noexcept {
    const std::size_t in_byte = 8U / bits;
    return width / in_byte + (width % in_byte != 0 ? 1U : 0U);
  }
  /** @brief Whether there are pixels, all of them within `pixels`, and a palette. Whether it has a colour for each
   * number is only seen when they are read. */
  [[nodiscard]] constexpr bool is_valid() const noexcept {
    if ((bits != 1 && bits != 2 && bits != 4 && bits != 8) || width == 0 || height == 0 || palette.empty() ||
        palette.size() > std::size_t{1} << bits) {
      return false;
    }
    const std::size_t row = row_bytes();
    const std::size_t step = stride == 0 ? row : stride;
    return step >= row && row <= pixels.size() && (pixels.size() - row) / step >= height - std::size_t{1};
  }
  /** @brief The bytes of the row @p y, for a valid picture that has it. */
  [[nodiscard]] constexpr span<const std::byte> row(std::uint32_t y) const noexcept {
    return pixels.skip_chunks(y, stride == 0 ? row_bytes() : stride).first(row_bytes());
  }
};

/** @brief The bytes of such a picture whose rows touch; the largest number if no memory could hold them. */
[[nodiscard]] constexpr std::size_t indexed_size(std::uint32_t width, std::uint32_t height, unsigned bits) noexcept {
  constexpr std::size_t most = static_cast<std::size_t>(-1);
  const std::size_t in_byte = 8U / bits;
  const std::size_t row = width / in_byte + (width % in_byte != 0 ? 1U : 0U);
  return row == 0 || height <= most / row ? row * height : most;
}

/** @brief All grays that @p Bits bits can tell apart, from black to white. */
template <unsigned Bits> [[nodiscard]] constexpr array<color, std::size_t{1} << Bits> gray_palette() noexcept {
  static_assert(Bits == 1 || Bits == 2 || Bits == 4 || Bits == 8, "a pixel has 1, 2, 4 or 8 bits");
  array<color, std::size_t{1} << Bits> p{};
  for (std::size_t i = 0; i < p.size(); ++i) {
    const auto v = static_cast<std::uint8_t>(i * 255U / (p.size() - 1));
    p[i] = {v, v, v, 255};
  }
  return p;
}

/** @brief How different two colours look. Eyes see green best, and blue worst. */
[[nodiscard]] constexpr std::uint32_t color_distance(const color &x, const color &y) noexcept {
  const auto square = [](int d) noexcept { return static_cast<std::uint32_t>(d * d); };
  return 4U * square(x.g - y.g) + 2U * square(x.r - y.r) + square(x.b - y.b) * 3U / 2U + 3U * square(x.a - y.a);
}
/** @brief The number of the colour in @p palette, which has some, that looks most like @p c; the first of several. */
[[nodiscard]] constexpr std::size_t closest_color(span<const color> palette, const color &c) noexcept {
  std::size_t best = 0;
  std::uint32_t least = static_cast<std::uint32_t>(-1);
  std::size_t i = 0;
  for (const color &p : palette) {
    if (const std::uint32_t distance = color_distance(p, c); distance < least) {
      least = distance;
      best = i;
    }
    ++i;
  }
  return best;
}

/** @brief Memory for `make_palette`, and for `index_picture`, if you like. Reusable, one call at a time; contents don't
 * matter. */
struct palette_workspace {
  /** @brief Some of all colours, in steps of 16: from `low` to `high`, both included. */
  struct box {
    array<std::uint8_t, 3> low{};
    array<std::uint8_t, 3> high{};
    std::uint32_t pixels{0};
  };
  array<std::uint32_t, 4096> count{};
  array<box, 256> boxes{};
  // Of a palette: its colours in the order of their red, green or blue, their numbers, and where those with at least
  // each value of it begin.
  array<color, 256> sorted{};
  array<std::uint8_t, 256> number{};
  array<std::uint16_t, 257> first{};
};

namespace detail::pixels {

/** @brief Finds the closest colours of a palette, without looking at all of them if there is memory. */
class RELOCO_POINTER color_finder {
public:
  color_finder(span<const color> palette RELOCO_LIFETIMEBOUND,
               optional<palette_workspace &> work RELOCO_LIFETIMEBOUND) noexcept
      : palette_(palette), work_(work) {
    if (!work_.has_value()) {
      return;
    }
    palette_workspace &w = *work_;
    choose_axis();
    w.first.fill(0);
    for (const color &c : palette_) {
      ++w.first[along(c) + std::size_t{1}];
    }
    for (std::size_t v = 1; v < w.first.size(); ++v) {
      w.first[v] = static_cast<std::uint16_t>(w.first[v] + w.first[v - 1]);
    }
    for (std::size_t i = 0; i < palette_.size(); ++i) {
      const std::size_t to = w.first[along(palette_[i])]++;
      w.sorted[to] = palette_[i];
      w.number[to] = static_cast<std::uint8_t>(i);
    }
    for (std::size_t v = w.first.size() - 1; v > 0; --v) { // each has become the one after it
      w.first[v] = w.first[v - 1];
    }
    w.first[0] = 0;
    // An entry of `count` is a colour, and its number in the lowest 8 bits. An empty one looks like black, so that has
    // to be right; no other colour is looked for in its place.
    w.count.fill(0);
    w.count[0] = static_cast<std::uint32_t>(search(color{}));
  }
  [[nodiscard]] std::size_t find(const color &c) noexcept {
    if (!work_.has_value()) {
      return closest_color(palette_, c);
    }
    if (c.a != 255) {
      return search(c);
    }
    const std::uint32_t key = std::uint32_t{c.r} << 24U | std::uint32_t{c.g} << 16U | std::uint32_t{c.b} << 8U;
    const std::size_t place = (c.r ^ static_cast<unsigned>(c.g) << 2U ^ static_cast<unsigned>(c.b) << 4U) & 4095U;
    const std::uint32_t entry = work_->count[place];
    if ((entry & 0xFFFFFF00U) == key) {
      return entry & 0xFFU;
    }
    const std::size_t n = search(c);
    work_->count[place] = key | static_cast<std::uint32_t>(n);
    return n;
  }

private:
  [[nodiscard]] std::uint8_t along(const color &c) const noexcept { return axis_ == 0 ? c.r : axis_ == 1 ? c.g : c.b; }
  /** @brief The one of red, green and blue in which the palette differs most, as `color_distance` sees it. */
  RELOCO_NOINLINE void choose_axis() noexcept {
    std::uint32_t most = 0;
    for (const unsigned axis : array<unsigned, 3>{{0, 1, 2}}) {
      axis_ = axis;
      std::uint8_t low = 255;
      std::uint8_t high = 0;
      for (const color &c : palette_) {
        low = std::min(low, along(c));
        high = std::max(high, along(c));
      }
      const std::uint32_t weight = axis == 0 ? 2 : axis == 1 ? 4 : 1; // of 1.5 for blue: never too much
      const auto wide = static_cast<std::uint32_t>(high >= low ? high - low : 0);
      if (weight * wide * wide >= most) {
        most = weight * wide * wide;
        chosen_ = axis;
        weight_ = static_cast<int>(weight);
      }
    }
    axis_ = chosen_;
  }
  /** @brief From the colours that are as much of it outwards, until that alone is too different. */
  [[nodiscard]] RELOCO_NOINLINE std::size_t search(const color &c) const noexcept {
    const palette_workspace &w = *work_;
    const std::size_t size = palette_.size();
    const int here = along(c);
    std::size_t up = w.first[along(c)];
    std::size_t down = up;
    std::uint32_t least = static_cast<std::uint32_t>(-1);
    std::size_t best = 0;
    auto look = [&](std::size_t i) noexcept {
      RELOCO_UNSAFE("both loops below stay under the size of the palette, which is at most 256") {
        const color &p = w.sorted.unchecked_at(i);
        const int apart = along(p) - here;
        if (static_cast<std::uint32_t>(weight_ * apart * apart) > least) {
          return false;
        }
        const std::uint32_t distance = color_distance(p, c);
        const std::size_t number = w.number.unchecked_at(i);
        if (distance < least || (distance == least && number < best)) {
          least = distance;
          best = number;
        }
      }
      return true;
    };
    for (bool more_up = up < size, more_down = down > 0; more_up || more_down;) {
      if (more_up) {
        more_up = look(up) && ++up < size;
      }
      if (more_down) {
        more_down = look(down - 1) && --down > 0;
      }
    }
    return best;
  }

  span<const color> palette_;
  optional<palette_workspace &> work_;
  unsigned axis_{1};
  unsigned chosen_{1};
  int weight_{4};
};

/** @brief The last colour, as pixels are often like the one before. */
struct number_of {
  color of{};
  std::size_t number{0};
};
/** @brief Writes the numbers of some pixels of a row, whose bits begin with a byte. */
RELOCO_NOINLINE inline void put_numbers(span<const color> some, const optional<color> &background, diffuser &d,
                                        span<const color> palette, color_finder &numbers, number_of &last,
                                        unsigned bits, span<std::byte> out) noexcept {
  std::size_t at = 0;
  unsigned byte = 0;
  unsigned used = 0;
  for (const color &c : some) {
    color want = background.has_value() ? blend(c, *background) : c;
    if (d.active()) {
      want = d.wanted(want);
    }
    if (want != last.of) {
      last.of = want;
      last.number = numbers.find(want);
    }
    if (d.active()) {
      d.got(want, palette[last.number]);
    }
    byte = byte << bits | static_cast<unsigned>(last.number);
    used += bits;
    if (used == 8) {
      out[at++] = static_cast<std::byte>(byte & 0xFFU);
      used = 0;
    }
  }
  if (used != 0) {
    out[at++] = static_cast<std::byte>(byte << (8U - used) & 0xFFU);
  }
}

/** @brief The colours of the pixels from the number @p x on; false if the palette does not have one of them. */
[[nodiscard]] RELOCO_NOINLINE inline bool look_up(span<const std::byte> row, unsigned bits, std::size_t x,
                                                  span<const color> palette, span<color> to) noexcept {
  RELOCO_ASSERT(row.size() >= ((x + to.size()) * bits + 7U) / 8U, "picture: fewer pixels than asked for");
  const unsigned most = (1U << bits) - 1U;
  std::size_t bit = x * bits;
  for (color &c : to) {
    RELOCO_UNSAFE("the row has all these pixels (asserted above), and i is compared before it is used") {
      const unsigned byte = std::to_integer<unsigned>(row.unchecked_at(bit / 8U));
      const std::size_t i = byte >> (8U - bits - bit % 8U) & most;
      if (i >= palette.size()) {
        return false;
      }
      c = palette.unchecked_at(i);
    }
    bit += bits;
  }
  return true;
}

} // namespace detail::pixels

/** @brief @p from with the colours themselves, at the front of @p out, which needs `picture_size` bytes.
 * `invalid_argument` if its pixels are not all there, or the palette does not have the colour of one. */
[[nodiscard]] RELOCO_NOINLINE inline result<picture>
convert_picture(const indexed_picture &from, picture_format to, span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
  if (!from.is_valid()) {
    return reloco::unexpected(error::invalid_argument);
  }
  const std::size_t size = picture_size(from.width, from.height, to);
  if (size > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const std::size_t step = bytes_per_pixel(to);
  array<color, detail::pixels::block> block{};
  std::size_t at = 0;
  for (std::uint32_t y = 0; y < from.height; ++y) {
    const span<const std::byte> row = from.row(y);
    for (std::size_t x = 0; x < from.width; x += block.size()) {
      const span<color> some = block.as_span().first(std::min<std::size_t>(block.size(), from.width - x));
      if (!detail::pixels::look_up(row, from.bits, x, from.palette, some)) {
        return reloco::unexpected(error::invalid_argument);
      }
      store_pixels(some, out.subspan(at, some.size() * step), to);
      at += some.size() * step;
    }
  }
  picture p;
  p.pixels = out.first(size);
  p.width = from.width;
  p.height = from.height;
  p.format = to;
  return p;
}

/**
 * @brief @p from with the colours of @p palette only, at the front of @p out, which needs `indexed_size` bytes.
 * `invalid_argument` if its pixels are not all there, the palette is empty or too large for @p bits, or `how.errors`
 * has another size than it should. With @p memory, whatever is in it, it is many times faster for large palettes.
 */
[[nodiscard]] RELOCO_NOINLINE inline result<indexed_picture>
index_picture(const picture &from, unsigned bits, span<const color> palette RELOCO_LIFETIMEBOUND,
              span<std::byte> out RELOCO_LIFETIMEBOUND, const conversion &how = {},
              optional<palette_workspace &> memory = nullopt) noexcept {
  indexed_picture p;
  p.width = from.width;
  p.height = from.height;
  p.bits = bits;
  p.palette = palette;
  if (!from.is_valid() || (bits != 1 && bits != 2 && bits != 4 && bits != 8) || palette.empty() ||
      palette.size() > std::size_t{1} << bits ||
      (!how.errors.empty() && how.errors.size() != conversion_errors(from.width))) {
    return reloco::unexpected(error::invalid_argument);
  }
  const std::size_t size = indexed_size(from.width, from.height, bits);
  if (size > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const std::size_t in_step = bytes_per_pixel(from.format);
  detail::pixels::diffuser d(how.errors);
  detail::pixels::color_finder numbers(palette, memory);
  detail::pixels::number_of last{palette[0], numbers.find(palette[0])};
  array<color, detail::pixels::block> block{}; // a whole number of bytes, for any number of bits
  std::size_t at = 0;
  for (std::uint32_t y = 0; y < from.height; ++y) {
    d.begin_row();
    for (std::size_t x = 0; x < from.width; x += block.size()) {
      const span<color> some = block.as_span().first(std::min<std::size_t>(block.size(), from.width - x));
      load_pixels(from.row(y).subspan(x * in_step), from.format, some);
      const std::size_t bytes = (some.size() * bits + 7U) / 8U;
      detail::pixels::put_numbers(some, how.background, d, palette, numbers, last, bits, out.subspan(at, bytes));
      at += bytes;
    }
  }
  p.pixels = out.first(size);
  return p;
}

namespace detail::pixels {

using color_box = palette_workspace::box;
using color_counts = span<const std::uint32_t>;

[[nodiscard]] constexpr std::size_t bin(std::size_t r, std::size_t g, std::size_t b) noexcept {
  return r << 8U | g << 4U | b;
}
/** @brief Calls @p f with the place and the number of pixels of all colours in the box that there are. */
template <typename F> void for_each_bin(color_counts count, const color_box &box, F &&f) noexcept {
  array<std::uint8_t, 3> at{};
  for (at[0] = box.low[0]; at[0] <= box.high[0]; ++at[0]) {
    for (at[1] = box.low[1]; at[1] <= box.high[1]; ++at[1]) {
      for (at[2] = box.low[2]; at[2] <= box.high[2]; ++at[2]) {
        if (const std::uint32_t n = count[bin(at[0], at[1], at[2])]; n != 0) {
          f(at, n);
        }
      }
    }
  }
}
/** @brief Makes the box no larger than its colours need. */
RELOCO_NOINLINE inline void shrink(color_counts count, color_box &box) noexcept {
  color_box little;
  little.low.fill(15);
  little.high.fill(0);
  for_each_bin(count, box, [&little](const array<std::uint8_t, 3> &at, std::uint32_t n) noexcept {
    little.pixels += n;
    for (std::size_t i = 0; i < 3; ++i) {
      little.low[i] = std::min(little.low[i], at[i]);
      little.high[i] = std::max(little.high[i], at[i]);
    }
  });
  box = little;
}
/** @brief Cuts the box in two with about as many pixels each: this one keeps the lower half, the other is returned. It
 * has more than one colour. */
[[nodiscard]] RELOCO_NOINLINE inline color_box cut(color_counts count, color_box &box) noexcept {
  std::size_t axis = 1; // green, if there is nothing to choose
  for (const std::size_t i : array<std::size_t, 2>{{0, 2}}) {
    if (box.high[i] - box.low[i] > box.high[axis] - box.low[axis]) {
      axis = i;
    }
  }
  array<std::uint32_t, 16> along{};
  for_each_bin(count, box,
               [&along, axis](const array<std::uint8_t, 3> &at, std::uint32_t n) noexcept { along[at[axis]] += n; });
  std::uint8_t last = box.low[axis];
  std::uint32_t sum = along[last];
  while (last + 1 < box.high[axis] && sum < box.pixels / 2) {
    ++last;
    sum += along[last];
  }
  color_box other = box;
  box.high[axis] = last;
  other.low[axis] = static_cast<std::uint8_t>(last + 1);
  shrink(count, box);
  shrink(count, other);
  return other;
}

/** @brief The colours of the picture itself, if @p out has room for all. */
[[nodiscard]] RELOCO_NOINLINE inline optional<std::size_t> own_colors(const picture &p, span<color> out) noexcept {
  const std::size_t step = bytes_per_pixel(p.format);
  array<color, block> buffer{};
  std::size_t n = 0;
  color last;
  for (std::uint32_t y = 0; y < p.height; ++y) {
    for (std::size_t x = 0; x < p.width; x += buffer.size()) {
      const span<color> some = buffer.as_span().first(std::min<std::size_t>(buffer.size(), p.width - x));
      load_pixels(p.row(y).subspan(x * step), p.format, some);
      for (const color &c : some) {
        if (n != 0 && c == last) {
          continue;
        }
        last = c;
        const span<const color> known = out.first(n);
        if (std::find(known.begin(), known.end(), c) != known.end()) {
          continue;
        }
        if (n == out.size()) {
          return nullopt;
        }
        out[n++] = c;
      }
    }
  }
  return n;
}

} // namespace detail::pixels

/**
 * @brief Chooses colours for `index_picture`, at most `out.size()` and 256: how many. If the picture has more, the
 * result has no transparent ones: give `index_picture` a background then. `invalid_argument` if the pixels are not all
 * there, or @p out is empty.
 */
[[nodiscard]] RELOCO_NOINLINE inline result<std::size_t> make_palette(const picture &p, span<color> out,
                                                                      palette_workspace &work) noexcept {
  if (!p.is_valid() || out.empty()) {
    return reloco::unexpected(error::invalid_argument);
  }
  const span<color> colors = out.first(std::min<std::size_t>(out.size(), 256));
  if (const auto own = detail::pixels::own_colors(p, colors); own.has_value()) {
    return *own;
  }
  // Boxes around all colours, cut in two where most pixels are ("median cut").
  work.count.fill(0);
  const std::size_t step = bytes_per_pixel(p.format);
  {
    array<color, detail::pixels::block> block{};
    for (std::uint32_t y = 0; y < p.height; ++y) {
      for (std::size_t x = 0; x < p.width; x += block.size()) {
        const span<color> some = block.as_span().first(std::min<std::size_t>(block.size(), p.width - x));
        load_pixels(p.row(y).subspan(x * step), p.format, some);
        for (const color &c : some) {
          std::uint32_t &n = work.count[detail::pixels::bin(c.r >> 4U, c.g >> 4U, c.b >> 4U)];
          n += n != static_cast<std::uint32_t>(-1) ? 1U : 0U;
        }
      }
    }
  }
  const detail::pixels::color_counts count = work.count;
  work.boxes[0].low.fill(0);
  work.boxes[0].high.fill(15);
  detail::pixels::shrink(count, work.boxes[0]);
  std::size_t n = 1;
  while (n < colors.size()) {
    std::size_t largest = n;
    std::uint64_t most = 0;
    for (std::size_t i = 0; i < n; ++i) {
      const palette_workspace::box &b = work.boxes[i];
      std::uint64_t wide = 0;
      for (std::size_t axis = 0; axis < 3; ++axis) {
        wide = std::max<std::uint64_t>(wide, static_cast<std::uint64_t>(b.high[axis] - b.low[axis]));
      }
      if (saturating_product(wide, b.pixels) > most) {
        most = wide * b.pixels;
        largest = i;
      }
    }
    if (largest == n) {
      break; // each box has one colour
    }
    work.boxes[n] = detail::pixels::cut(count, work.boxes[largest]);
    ++n;
  }
  for (std::size_t i = 0; i < n; ++i) {
    array<std::uint64_t, 3> sum{};
    detail::pixels::for_each_bin(count, work.boxes[i],
                                 [&sum](const array<std::uint8_t, 3> &at, std::uint32_t pixels) noexcept {
                                   for (std::size_t c = 0; c < 3; ++c) {
                                     sum[c] += std::uint64_t{pixels} * (at[c] * 17U); // 15 is 255
                                   }
                                 });
    const std::uint64_t all = std::max<std::uint64_t>(work.boxes[i].pixels, 1);
    const auto part = [&sum, all](std::size_t c) noexcept {
      return static_cast<std::uint8_t>((sum[c] + all / 2) / all);
    };
    colors[i] = {part(0), part(1), part(2), 255};
  }
  return n;
}

} // namespace reloco
