// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file png.hpp
 * @brief Reads and writes PNG pictures, all in the caller's memory: icons and boot logos, screenshots of a device.
 *
 * @code
 * static reloco::inflate_workspace work;
 * auto png = reloco::png_reader::open(file);                              // result; checks the file, but not the
 * pixels auto room = png->room(reloco::picture_format::bgra8);                   // result: how much memory it needs
 * auto p = png->read(reloco::picture_format::bgra8, memory, work);        // result<picture>, at the front of the
 * memory
 *
 * static reloco::deflate_workspace pack;                                  // or a smaller one, see deflate.hpp
 * auto size = reloco::write_png(screen, out, scratch, pack);              // result<std::size_t>
 * // scratch: png_scratch(screen) bytes; png_bound(screen) is always enough for out
 * @endcode
 *
 * - Every kind of PNG is read: gray, colours, palettes, 1 to 16 bits, transparent colours, and interlaced ones. What
 *   does not fit the format that you ask for is converted: 16 bits lose the lower ones, colours become brightness, and
 *   without alpha, transparency is just left out. Gamma and colour profiles are ignored.
 * - `room` is more than the picture's own pixels: usually by one byte for each row, by the size of the file if that
 *   has its data in several parts, and by a second picture if it is interlaced. **Look at `room` before you get the
 *   memory**: a file of a few bytes may declare a picture of any size.
 * - A file that is damaged or ends too early is `bad_message`.
 * - Most of the time of writing goes into packing: `deflate_level::fastest` takes a fifth of it, for a file that is a
 *   tenth larger. `qoi.hpp` is faster still, both ways.
 */

#include "adler32.hpp"
#include "array.hpp"
#include "crc.hpp"
#include "deflate.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "inflate.hpp"
#include "lifetime.hpp"
#include "picture.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace reloco {

namespace detail::png {

inline constexpr array<std::uint8_t, 8> signature{{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'}};
inline constexpr std::size_t chunk_around = 12; // length, type and CRC

[[nodiscard]] constexpr std::uint32_t load32(span<const std::byte> s) noexcept {
  return std::to_integer<std::uint32_t>(s[0]) << 24U | std::to_integer<std::uint32_t>(s[1]) << 16U |
         std::to_integer<std::uint32_t>(s[2]) << 8U | std::to_integer<std::uint32_t>(s[3]);
}
constexpr void store32(span<std::byte> s, std::uint32_t v) noexcept {
  for (std::size_t i = 0; i < 4; ++i) {
    s[i] = static_cast<std::byte>(v >> (24U - 8U * i) & 0xFFU);
  }
}
[[nodiscard]] constexpr std::uint32_t name(char a, char b, char c, char d) noexcept {
  return static_cast<std::uint32_t>(static_cast<unsigned char>(a)) << 24U |
         static_cast<std::uint32_t>(static_cast<unsigned char>(b)) << 16U |
         static_cast<std::uint32_t>(static_cast<unsigned char>(c)) << 8U | static_cast<unsigned char>(d);
}
inline constexpr std::uint32_t ihdr = name('I', 'H', 'D', 'R');
inline constexpr std::uint32_t plte = name('P', 'L', 'T', 'E');
inline constexpr std::uint32_t trns = name('t', 'R', 'N', 'S');
inline constexpr std::uint32_t idat = name('I', 'D', 'A', 'T');
inline constexpr std::uint32_t iend = name('I', 'E', 'N', 'D');

struct RELOCO_POINTER chunk {
  std::uint32_t type{0};
  span<const std::byte> data{};
  span<const std::byte> rest{}; // of the file, after it
};
/** @brief The chunk at the front of @p at; its CRC is not looked at. */
[[nodiscard]] inline result<chunk> next_chunk(span<const std::byte> at RELOCO_LIFETIMEBOUND) noexcept {
  if (at.size() < chunk_around || load32(at) > at.size() - chunk_around) {
    return reloco::unexpected(error::bad_message);
  }
  const std::size_t size = load32(at);
  chunk c;
  c.type = load32(at.subspan(4, 4));
  c.data = at.subspan(8, size);
  c.rest = at.subspan(size + chunk_around);
  return c;
}

/** @brief One of the passes in which an interlaced picture comes: every @p dx-th pixel from @p x on. */
struct pass {
  std::uint8_t x{0};
  std::uint8_t y{0};
  std::uint8_t dx{1};
  std::uint8_t dy{1};
};
inline constexpr array<pass, 7> passes{
    {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}}};
[[nodiscard]] constexpr std::uint32_t share(std::uint32_t size, unsigned first, unsigned step) noexcept {
  return size <= first ? 0 : (size - first - 1U) / step + 1U;
}

/** @brief What stands for a pixel, from those to its left, above, and above left. */
[[nodiscard]] constexpr unsigned paeth(unsigned a, unsigned b, unsigned c) noexcept {
  const unsigned pa = b > c ? b - c : c - b;
  const unsigned pb = a > c ? a - c : c - a;
  const unsigned sum = a + b;
  const unsigned pc = sum > 2 * c ? sum - 2 * c : 2 * c - sum;
  return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}
[[nodiscard]] constexpr unsigned predict(unsigned filter, unsigned a, unsigned b, unsigned c) noexcept {
  switch (filter) {
  case 1:
    return a;
  case 2:
    return b;
  case 3:
    return (a + b) / 2U;
  case 4:
    return paeth(a, b, c);
  default:
    return 0;
  }
}

/** @brief Undoes the filter of a row, whose first byte says which. @p above: the row above, without that byte, or
 * nothing. @p bpp: bytes from a pixel to the next. */
[[nodiscard]] inline bool unfilter(span<std::byte> row, span<const std::byte> above, std::size_t bpp) noexcept {
  const auto filter = std::to_integer<unsigned>(row[0]);
  const span<std::byte> bytes = row.subspan(1);
  if (filter == 0) {
    return true;
  }
  if (filter > 4) {
    return false;
  }
  const std::size_t n = bytes.size();
  // Each filter has a loop of its own, as this is where the time goes.
  if (filter == 2) {
    if (!above.empty()) {
      for (std::size_t i = 0; i < n; ++i) {
        bytes[i] = static_cast<std::byte>(std::to_integer<unsigned>(bytes[i]) + std::to_integer<unsigned>(above[i]));
      }
    }
    return true;
  }
  const auto up = [&above](std::size_t i) noexcept { return above.empty() ? 0U : std::to_integer<unsigned>(above[i]); };
  for (std::size_t i = 0; i < std::min(bpp, n); ++i) {
    bytes[i] = static_cast<std::byte>(std::to_integer<unsigned>(bytes[i]) + predict(filter, 0, up(i), 0));
  }
  if (filter == 1 || (filter == 4 && above.empty())) {
    for (std::size_t i = bpp; i < n; ++i) {
      bytes[i] =
          static_cast<std::byte>(std::to_integer<unsigned>(bytes[i]) + std::to_integer<unsigned>(bytes[i - bpp]));
    }
  } else if (filter == 3) {
    for (std::size_t i = bpp; i < n; ++i) {
      bytes[i] = static_cast<std::byte>(std::to_integer<unsigned>(bytes[i]) +
                                        (std::to_integer<unsigned>(bytes[i - bpp]) + up(i)) / 2U);
    }
  } else {
    for (std::size_t i = bpp; i < n; ++i) {
      bytes[i] =
          static_cast<std::byte>(std::to_integer<unsigned>(bytes[i]) +
                                 paeth(std::to_integer<unsigned>(bytes[i - bpp]), std::to_integer<unsigned>(above[i]),
                                       std::to_integer<unsigned>(above[i - bpp])));
    }
  }
  return true;
}

/** @brief a * b + c, or the largest number if that is too much. */
[[nodiscard]] constexpr std::size_t times_plus(std::size_t a, std::size_t b, std::size_t c) noexcept {
  constexpr std::size_t most = std::numeric_limits<std::size_t>::max();
  return b != 0 && a > (most - c) / b ? most : a * b + c;
}
[[nodiscard]] constexpr std::size_t plus(std::size_t a, std::size_t b) noexcept { return times_plus(a, 1, b); }

} // namespace detail::png

/** @brief A PNG file; see the file comment. */
class RELOCO_POINTER png_reader {
public:
  /** @brief Looks at the file's parts and their checksums. */
  [[nodiscard]] static RELOCO_NOINLINE result<png_reader>
  open(span<const std::byte> file RELOCO_LIFETIMEBOUND) noexcept {
    using namespace detail::png;
    if (file.size() < signature.size() ||
        !std::equal(signature.begin(), signature.end(), file.begin(),
                    [](std::uint8_t a, std::byte b) noexcept { return std::byte{a} == b; })) {
      return reloco::unexpected(error::bad_message);
    }
    png_reader r;
    span<const std::byte> at = file.subspan(signature.size());
    for (bool first = true;; first = false) {
      const auto c = next_chunk(at);
      if (!c || crc32::compute(at.subspan(4, c->data.size() + 4)) != load32(at.subspan(8 + c->data.size(), 4)) ||
          first != (c->type == ihdr) || !r.take(c->type, c->data, at)) {
        return reloco::unexpected(error::bad_message);
      }
      if (c->type == iend) {
        break;
      }
      at = c->rest;
    }
    if (r.parts_ == 0 || (r.color_ == 3 && r.palette_.empty())) {
      return reloco::unexpected(error::bad_message);
    }
    return r;
  }

  [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
  [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
  /** @brief Whether anything may be transparent. */
  [[nodiscard]] bool has_alpha() const noexcept { return color_ >= 4 || !transparent_.empty(); }
  [[nodiscard]] bool is_gray() const noexcept { return (color_ & 2U) == 0; }
  [[nodiscard]] unsigned bits() const noexcept { return bits_; } ///< Of one number in the file: 1, 2, 4, 8 or 16.

  /** @brief The bytes that `read` needs; the largest number there is if no memory could be enough. */
  [[nodiscard]] std::size_t room(picture_format f) const noexcept {
    const std::size_t raw = raw_size();
    const std::size_t made = made_size(f);
    const std::size_t both = interlaced_ ? detail::png::plus(raw, made) : std::max(raw, made);
    return detail::png::plus(both, joined_size());
  }

  /** @brief Reads the picture into the front of @p memory, which has at least `room(f)` bytes, all of which it uses. */
  [[nodiscard]] RELOCO_NOINLINE result<picture> read(picture_format f, span<std::byte> memory RELOCO_LIFETIMEBOUND,
                                                     inflate_workspace &work) const noexcept {
    const std::size_t needed = room(f);
    if (needed == std::numeric_limits<std::size_t>::max() || needed > memory.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    // The rows as they were packed go to the end, so that the pixels that are made of them never catch up with them.
    const std::size_t raw = raw_size();
    const std::size_t begin = needed - joined_size() - raw;
    if (const auto r = unpack(memory.subspan(begin, raw), memory.subspan(begin + raw, joined_size()), work); !r) {
      return reloco::unexpected(r.error());
    }
    std::size_t at = begin;
    for (std::size_t i = 0; i < (interlaced_ ? detail::png::passes.size() : 1); ++i) {
      const detail::png::pass p = interlaced_ ? detail::png::passes[i] : detail::png::pass{};
      const std::uint32_t w = detail::png::share(width_, p.x, p.dx);
      const std::uint32_t h = detail::png::share(height_, p.y, p.dy);
      if (w == 0 || h == 0) {
        continue;
      }
      const std::size_t size = row_size(w);
      if (!unfilter_all(memory.subspan(at, size * h), size)) {
        return reloco::unexpected(error::bad_message);
      }
      for (std::uint32_t y = 0; y < h; ++y, at += size) {
        if (!convert(memory, at + 1, w, y, p, f)) {
          return reloco::unexpected(error::bad_message);
        }
      }
    }
    picture result;
    result.pixels = memory.first(made_size(f));
    result.width = width_;
    result.height = height_;
    result.format = f;
    return result;
  }

private:
  png_reader() noexcept = default;

  [[nodiscard]] RELOCO_NOINLINE bool take(std::uint32_t type,
                                          span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                          span<const std::byte> at RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    using namespace detail::png;
    if (type == ihdr) {
      return take_header(data);
    }
    if (type == idat) {
      if (parts_ != 0 && last_ != idat) { // they come one after another
        return false;
      }
      if (parts_ == 0) {
        first_ = at;
      }
      ++parts_;
      packed_ += data.size();
    } else if (type == plte) {
      if (parts_ != 0 || !palette_.empty() || data.empty() || data.size() % 3 != 0 || data.size() > 768 || is_gray()) {
        return false;
      }
      palette_ = data;
    } else if (type == trns) {
      const std::size_t wanted = color_ == 0 ? 2 : color_ == 2 ? 6 : 0;
      if (parts_ != 0 || color_ >= 4 || data.empty() ||
          (color_ == 3 ? data.size() > palette_.size() / 3 : data.size() != wanted)) {
        return false;
      }
      transparent_ = data;
    } else if (type != iend && (type >> 24U & 0x20U) == 0) { // something new that one has to know
      return false;
    }
    last_ = type;
    return true;
  }
  [[nodiscard]] bool take_header(span<const std::byte> data) noexcept {
    using detail::png::load32;
    constexpr std::uint32_t most = 0x7FFFFFFF;
    if (data.size() != 13) {
      return false;
    }
    width_ = load32(data);
    height_ = load32(data.subspan(4));
    bits_ = std::to_integer<std::uint8_t>(data[8]);
    color_ = std::to_integer<std::uint8_t>(data[9]);
    interlaced_ = data[12] == std::byte{1};
    const bool small = bits_ == 1 || bits_ == 2 || bits_ == 4;
    const bool good = color_ == 0   ? small || bits_ == 8 || bits_ == 16
                      : color_ == 3 ? small || bits_ == 8
                                    : (color_ == 2 || color_ == 4 || color_ == 6) && (bits_ == 8 || bits_ == 16);
    return good && width_ != 0 && height_ != 0 && width_ <= most && height_ <= most && data[10] == std::byte{0} &&
           data[11] == std::byte{0} && std::to_integer<unsigned>(data[12]) <= 1;
  }

  [[nodiscard]] unsigned channels() const noexcept { return color_ == 2 ? 3 : color_ == 4 ? 2 : color_ == 6 ? 4 : 1; }
  /** @brief The bytes of a row of @p w pixels, with the one that names its filter. */
  [[nodiscard]] std::size_t row_size(std::uint32_t w) const noexcept {
    const unsigned pixel = channels() * bits_;
    if (pixel >= 8) {
      return detail::png::times_plus(w, pixel / 8U, 1);
    }
    return (std::size_t{w} + 8U / pixel - 1U) / (8U / pixel) + 1U;
  }
  [[nodiscard]] std::size_t raw_size() const noexcept {
    using namespace detail::png;
    if (!interlaced_) {
      return times_plus(row_size(width_), height_, 0);
    }
    std::size_t sum = 0;
    for (const pass &p : passes) {
      const std::uint32_t w = share(width_, p.x, p.dx);
      if (w != 0) {
        sum = plus(sum, times_plus(row_size(w), share(height_, p.y, p.dy), 0));
      }
    }
    return sum;
  }
  [[nodiscard]] std::size_t made_size(picture_format f) const noexcept {
    return detail::png::times_plus(detail::png::times_plus(width_, bytes_per_pixel(f), 0), height_, 0);
  }
  [[nodiscard]] std::size_t joined_size() const noexcept { return parts_ > 1 ? packed_ : 0; }

  /** @brief Unpacks the data into all of @p raw; @p joined has room for it if it is in several parts. */
  [[nodiscard]] result<void> unpack(span<std::byte> raw, span<std::byte> joined,
                                    inflate_workspace &work) const noexcept {
    const auto first = detail::png::next_chunk(first_);
    if (!first) {
      return reloco::unexpected(first.error());
    }
    span<const std::byte> packed = first->data;
    if (!joined.empty()) {
      span<const std::byte> from = first_;
      for (std::size_t at = 0; at < joined.size();) {
        const auto c = detail::png::next_chunk(from);
        if (!c || c->data.size() > joined.size() - at) {
          return reloco::unexpected(error::bad_message);
        }
        joined.subspan(at, c->data.size()).copy_from(c->data);
        at += c->data.size();
        from = c->rest;
      }
      packed = joined;
    }
    const auto done = zlib_decompress(packed, raw, work);
    if (!done || done->produced != raw.size()) {
      return reloco::unexpected(error::bad_message);
    }
    return {};
  }

  [[nodiscard]] RELOCO_NOINLINE bool unfilter_all(span<std::byte> rows, std::size_t size) const noexcept {
    const std::size_t bpp = std::max(1U, channels() * bits_ / 8U);
    if (!detail::png::unfilter(rows.first(size), {}, bpp)) {
      return false;
    }
    for (std::size_t at = size; at < rows.size(); at += size) {
      const auto [above, row] = rows.split_at(at);
      if (!detail::png::unfilter(row.first(size), above.subspan(at - size + 1), bpp)) {
        return false;
      }
    }
    return true;
  }

  struct color {
    std::uint8_t r{0};
    std::uint8_t g{0};
    std::uint8_t b{0};
    std::uint8_t a{255};
  };
  /** @brief The @p x-th pixel of the row that begins at @p from; nothing if the palette does not have it. */
  [[nodiscard]] bool load(span<const std::byte> row, std::size_t x, color &c) const noexcept {
    const auto byte = [&row](std::size_t i) noexcept { return std::to_integer<std::uint8_t>(row[i]); };
    if (bits_ < 8) {
      const unsigned per_byte = 8U / bits_;
      const unsigned shift = (per_byte - 1U - static_cast<unsigned>(x % per_byte)) * bits_;
      const unsigned most = (1U << bits_) - 1U;
      const unsigned v = byte(x / per_byte) >> shift & most;
      if (color_ == 3) {
        return look_up(v, c);
      }
      const auto g = static_cast<std::uint8_t>(v * (255U / most));
      c = {g, g, g, is_transparent(v, v, v) ? std::uint8_t{0} : std::uint8_t{255}};
      return true;
    }
    if (color_ == 3) {
      return look_up(byte(x), c);
    }
    const std::size_t step = bits_ / 8U;
    const std::size_t at = x * channels() * step;
    if (color_ == 0 || color_ == 4) {
      c.r = c.g = c.b = byte(at);
      c.a = color_ == 4 ? byte(at + step) : std::uint8_t{255};
    } else {
      c = {byte(at), byte(at + step), byte(at + 2 * step), color_ == 6 ? byte(at + 3 * step) : std::uint8_t{255}};
    }
    if (!transparent_.empty()) {
      const auto whole = [&](std::size_t i) noexcept {
        return step == 1 ? unsigned{byte(at + i)}
                         : static_cast<unsigned>(byte(at + 2 * i)) << 8U | byte(at + 2 * i + 1);
      };
      const bool gray = color_ == 0;
      if (is_transparent(whole(0), gray ? whole(0) : whole(1), gray ? whole(0) : whole(2))) {
        c.a = 0;
      }
    }
    return true;
  }
  [[nodiscard]] bool look_up(std::size_t i, color &c) const noexcept {
    if (i >= palette_.size() / 3) {
      return false;
    }
    const auto part = [&](std::size_t n) noexcept { return std::to_integer<std::uint8_t>(palette_[i * 3 + n]); };
    c = {part(0), part(1), part(2),
         i < transparent_.size() ? std::to_integer<std::uint8_t>(transparent_[i]) : std::uint8_t{255}};
    return true;
  }
  /** @brief Whether this is the colour that stands for "nothing here". */
  [[nodiscard]] bool is_transparent(unsigned r, unsigned g, unsigned b) const noexcept {
    const auto part = [&](std::size_t i) noexcept {
      return std::to_integer<unsigned>(transparent_[i]) << 8U | std::to_integer<unsigned>(transparent_[i + 1]);
    };
    return transparent_.size() == 6   ? part(0) == r && part(2) == g && part(4) == b
           : transparent_.size() == 2 ? part(0) == r
                                      : false;
  }
  static void store(span<std::byte> to, const color &c, picture_format f) noexcept {
    if (f == picture_format::gray8) {
      const bool gray = c.r == c.g && c.g == c.b;
      to[0] =
          gray ? std::byte{c.r} : static_cast<std::byte>((c.r * 77U + c.g * 150U + c.b * 29U + 128U) >> 8U); // BT.601
      return;
    }
    const bool blue_first = f == picture_format::bgra8;
    to[0] = std::byte{blue_first ? c.b : c.r};
    to[1] = std::byte{c.g};
    to[2] = std::byte{blue_first ? c.r : c.b};
    if (f != picture_format::rgb8) {
      to[3] = std::byte{c.a};
    }
  }

  /** @brief Makes the pixels of a row, whose bytes begin at @p from in the same memory, further on. */
  [[nodiscard]] RELOCO_NOINLINE bool convert(span<std::byte> memory, std::size_t from, std::uint32_t w, std::uint32_t y,
                                             const detail::png::pass &p, picture_format f) const noexcept {
    const std::size_t pixel = bytes_per_pixel(f);
    const std::size_t size = row_size(w) - 1;
    std::size_t to = (std::size_t{width_} * (p.y + std::size_t{y} * p.dy) + p.x) * pixel;
    const std::size_t step = p.dx * pixel;
    for (std::size_t x = 0; x < w; ++x, to += step) {
      color c;
      if (!load(memory.subspan(from, size), x, c)) {
        return false;
      }
      store(memory.subspan(to, pixel), c, f);
    }
    return true;
  }

  std::uint32_t width_{0};
  std::uint32_t height_{0};
  std::uint32_t last_{0};
  std::uint8_t bits_{0};
  std::uint8_t color_{0}; // 0 gray, 2 RGB, 3 palette, 4 gray and alpha, 6 RGB and alpha
  bool interlaced_{false};
  span<const std::byte> palette_{};
  span<const std::byte> transparent_{}; // the palette's alpha, or one colour
  span<const std::byte> first_{};       // the file from the first IDAT on
  std::size_t parts_{0};
  std::size_t packed_{0};
};

/** @brief The bytes of `scratch` that `write_png` needs. */
[[nodiscard]] constexpr std::size_t png_scratch(const picture &p) noexcept { return (p.row_bytes() + 1) * p.height; }
/** @brief A size that is always enough for `write_png`. */
[[nodiscard]] constexpr std::size_t png_bound(const picture &p) noexcept {
  return deflate_bound(png_scratch(p)) + detail::png::signature.size() + 3 * detail::png::chunk_around + 13;
}

namespace detail::png {

/** @brief A byte of a row in the order that PNG has: red first. */
[[nodiscard]] constexpr unsigned source(span<const std::byte> row, std::size_t i, bool blue_first) noexcept {
  return std::to_integer<unsigned>(row[!blue_first || (i & 1U) != 0 ? i : i ^ 2U]);
}

/** @brief Writes a row with one of the filters. */
inline void filter_row(span<const std::byte> row, span<const std::byte> above, unsigned filter, std::size_t bpp,
                       bool blue_first, span<std::byte> out) noexcept {
  out[0] = static_cast<std::byte>(filter);
  for (std::size_t i = 0; i < row.size(); ++i) {
    const unsigned a = i >= bpp ? source(row, i - bpp, blue_first) : 0;
    const unsigned b = above.empty() ? 0 : source(above, i, blue_first);
    const unsigned c = i >= bpp && !above.empty() ? source(above, i - bpp, blue_first) : 0;
    out[i + 1] = static_cast<std::byte>(source(row, i, blue_first) - predict(filter, a, b, c));
  }
}
/** @brief How far the bytes of a filtered row are from 0, which tells how well they will pack. */
[[nodiscard]] inline std::size_t weight(span<const std::byte> filtered) noexcept {
  std::size_t sum = 0;
  for (const std::byte b : filtered.subspan(1)) {
    const auto v = std::to_integer<unsigned>(b);
    sum += v < 128 ? v : 256 - v;
  }
  return sum;
}
/** @brief Tries all filters, and leaves the row with the best. */
RELOCO_NOINLINE inline void best_filter(span<const std::byte> row, span<const std::byte> above, std::size_t bpp,
                                        bool blue_first, span<std::byte> out) noexcept {
  unsigned best = 0;
  std::size_t least = std::numeric_limits<std::size_t>::max();
  for (unsigned filter = 0; filter < 5; ++filter) {
    filter_row(row, above, filter, bpp, blue_first, out);
    const std::size_t w = weight(out);
    if (w < least) {
      least = w;
      best = filter;
    }
  }
  if (best != 4) {
    filter_row(row, above, best, bpp, blue_first, out);
  }
}

/** @brief Puts what is around the data of a chunk, which is there already: its end. */
[[nodiscard]] inline std::size_t close_chunk(span<std::byte> out, std::size_t at, std::uint32_t type,
                                             std::size_t size) noexcept {
  store32(out.subspan(at, 4), static_cast<std::uint32_t>(size));
  store32(out.subspan(at + 4, 4), type);
  const std::uint32_t crc = crc32::compute(span<const std::byte>(out).subspan(at + 4, size + 4));
  store32(out.subspan(at + 8 + size, 4), crc);
  return at + size + chunk_around;
}

} // namespace detail::png

/**
 * @brief Writes @p p as a PNG file into @p out: its size. @p scratch has `png_scratch(p)` bytes. @p work and @p level
 * are those of `deflate.hpp`. `invalid_argument` for a picture whose pixels are not all there, `capacity_exceeded` if
 * one of the memories is too small.
 */
[[nodiscard]] RELOCO_NOINLINE inline result<std::size_t>
write_png(const picture &p, span<std::byte> out, span<std::byte> scratch, detail::deflate_space work,
          deflate_level level = deflate_level::balanced) noexcept {
  using namespace detail::png;
  if (!p.is_valid() || p.width > 0x7FFFFFFF || p.height > 0x7FFFFFFF) {
    return reloco::unexpected(error::invalid_argument);
  }
  constexpr std::size_t before = signature.size() + 13 + chunk_around + 8; // up to the data of IDAT
  constexpr std::size_t after = 4 + chunk_around;
  const std::size_t row = p.row_bytes() + 1;
  if (scratch.size() / row < p.height || out.size() < before + after) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const std::size_t bpp = bytes_per_pixel(p.format);
  for (std::uint32_t y = 0; y < p.height; ++y) {
    best_filter(p.row(y), y == 0 ? span<const std::byte>() : p.row(y - 1), bpp, p.format == picture_format::bgra8,
                scratch.subspan(row * y, row));
  }
  for (std::size_t i = 0; i < signature.size(); ++i) {
    out[i] = std::byte{signature[i]};
  }
  const span<std::byte> header = out.subspan(signature.size() + 8, 13);
  store32(header, p.width);
  store32(header.subspan(4), p.height);
  header[8] = std::byte{8};
  header[9] = p.format == picture_format::gray8 ? std::byte{0} : bpp == 3 ? std::byte{2} : std::byte{6};
  header[10] = header[11] = header[12] = std::byte{0};
  std::size_t at = close_chunk(out, signature.size(), ihdr, 13);
  const auto size = zlib_compress(span<const std::byte>(scratch).first(row * p.height),
                                  out.subspan(before, out.size() - before - after), work, level);
  if (!size) {
    return reloco::unexpected(size.error());
  }
  if (*size > 0x7FFFFFFF) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  at = close_chunk(out, at, idat, *size);
  return close_chunk(out, at, iend, 0);
}

} // namespace reloco
