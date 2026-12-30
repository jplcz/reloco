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
 * - Pictures with a palette or few grays can stay as they are, in 1 to 8 bits: `read_indexed` (indexed_picture.hpp).
 * - A file that is damaged or ends too early is `bad_message`.
 * - Most of the time of writing goes into packing: `deflate_level::fastest` takes a fifth of it, for a file that is a
 *   tenth larger. `qoi.hpp` is faster still, both ways.
 */

#include "adler32.hpp"
#include "array.hpp"
#include "crc.hpp"
#include "deflate.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "indexed_picture.hpp"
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

inline constexpr array<std::uint8_t, 8> file_signature{{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'}};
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
  const int across = static_cast<int>(b) - static_cast<int>(c);
  const int down = static_cast<int>(a) - static_cast<int>(c);
  const int both = across + down;
  const int pa = across < 0 ? -across : across;
  const int pb = down < 0 ? -down : down;
  const int pc = both < 0 ? -both : both;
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

/** @brief Undoes the filter of a row, whose first byte says which. @p above: the row above, without that byte, of the
 * same size, or nothing. @p bpp: bytes from a pixel to the next. */
[[nodiscard]] RELOCO_NOINLINE inline bool unfilter(span<std::byte> row, span<const std::byte> above,
                                                   std::size_t bpp) noexcept {
  const auto filter = std::to_integer<unsigned>(row[0]);
  const span<std::byte> bytes = row.subspan(1);
  const std::size_t n = bytes.size();
  const bool first = above.empty();
  RELOCO_ASSERT(first || above.size() == n, "png: rows of different sizes");
  if (filter == 0 || filter > 4 || (filter == 2 && first)) {
    return filter <= 4;
  }
  const std::size_t head = std::min(bpp, n);
  // Each filter has a loop of its own, as this is where the time goes.
  RELOCO_UNSAFE("i < n, the size of both rows (asserted above), above is not used if there is none, and i - bpp is "
                "only used from bpp on") {
    const auto value = [](std::byte b) noexcept { return std::to_integer<unsigned>(b); };
    if (filter == 2) {
      for (std::size_t i = 0; i < n; ++i) {
        std::byte &b = bytes.unchecked_at(i);
        b = static_cast<std::byte>(value(b) + value(above.unchecked_at(i)));
      }
      return true;
    }
    for (std::size_t i = 0; i < head; ++i) {
      std::byte &b = bytes.unchecked_at(i);
      b = static_cast<std::byte>(value(b) + predict(filter, 0, first ? 0 : value(above.unchecked_at(i)), 0));
    }
    if (filter == 1 || (filter == 4 && first)) {
      for (std::size_t i = head; i < n; ++i) {
        std::byte &b = bytes.unchecked_at(i);
        b = static_cast<std::byte>(value(b) + value(bytes.unchecked_at(i - bpp)));
      }
    } else if (filter == 3) {
      for (std::size_t i = head; i < n; ++i) {
        std::byte &b = bytes.unchecked_at(i);
        const unsigned up = first ? 0 : value(above.unchecked_at(i));
        b = static_cast<std::byte>(value(b) + (value(bytes.unchecked_at(i - bpp)) + up) / 2U);
      }
    } else {
      for (std::size_t i = head; i < n; ++i) {
        std::byte &b = bytes.unchecked_at(i);
        b = static_cast<std::byte>(value(b) + paeth(value(bytes.unchecked_at(i - bpp)), value(above.unchecked_at(i)),
                                                    value(above.unchecked_at(i - bpp))));
      }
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
    if (file.size() < file_signature.size() ||
        !std::equal(file_signature.begin(), file_signature.end(), file.begin(),
                    [](std::uint8_t a, std::byte b) noexcept { return std::byte{a} == b; })) {
      return reloco::unexpected(error::bad_message);
    }
    png_reader r;
    span<const std::byte> at = file.subspan(file_signature.size());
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
      if (!unfilter_all(memory.subspan(at).first_chunks(h, size), size)) {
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

  /** @brief Whether `read_indexed` can read it: it has a palette, or at most 8 bits of gray, and is not interlaced. */
  [[nodiscard]] bool is_indexed() const noexcept {
    return !interlaced_ && (color_ == 3 || (color_ == 0 && bits_ <= 8));
  }
  /** @brief The bytes that `read_indexed` needs; the largest number there is if no memory could be enough. */
  [[nodiscard]] std::size_t indexed_room() const noexcept { return detail::png::plus(raw_size(), joined_size()); }
  /**
   * @brief Reads the picture as it is in the file, with 1 to 8 bits for a pixel, into the front of @p memory, which has
   * at least `indexed_room()` bytes. Its colours go to @p palette, which has room for 2 to the power of `bits()`.
   * `unsupported_operation` unless `is_indexed()`.
   */
  [[nodiscard]] RELOCO_NOINLINE result<indexed_picture> read_indexed(span<std::byte> memory RELOCO_LIFETIMEBOUND,
                                                                     span<color> palette RELOCO_LIFETIMEBOUND,
                                                                     inflate_workspace &work) const noexcept {
    if (!is_indexed()) {
      return reloco::unexpected(error::unsupported_operation);
    }
    const std::size_t numbers = std::size_t{1} << bits_; // a palette may have fewer, or some that no pixel can name
    const std::size_t colors = color_ == 3 ? std::min(palette_.size() / 3, numbers) : numbers;
    const std::size_t needed = indexed_room();
    if (needed == std::numeric_limits<std::size_t>::max() || needed > memory.size() || colors > palette.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const std::size_t raw = raw_size();
    if (const auto r = unpack(memory.first(raw), memory.subspan(raw, joined_size()), work); !r) {
      return reloco::unexpected(r.error());
    }
    const std::size_t size = row_size(width_);
    if (!unfilter_all(memory.first(raw), size)) {
      return reloco::unexpected(error::bad_message);
    }
    for (std::size_t from = 1, to = 0; from < raw; from += size, to += size - 1) { // closer, over the filters' bytes
      const span<std::byte> both = memory.subspan(to, from + size - 1 - to);
      std::copy(both.begin() + static_cast<std::ptrdiff_t>(from - to), both.end(), both.begin());
    }
    for (std::size_t i = 0; i < colors; ++i) {
      if (color_ == 3) {
        RELOCO_UNSAFE("i is below the size of the palette, which `colors` is then") { palette[i] = entry(i); }
      } else {
        const auto v = static_cast<std::uint8_t>(i * 255U / (colors - 1));
        const auto n = static_cast<unsigned>(i);
        palette[i] = {v, v, v, is_transparent(n, n, n) ? std::uint8_t{0} : std::uint8_t{255}};
      }
    }
    indexed_picture p;
    p.pixels = memory.first((size - 1) * height_);
    p.width = width_;
    p.height = height_;
    p.bits = bits_;
    p.palette = palette.first(colors);
    return p;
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
    const bool little = bits_ == 1 || bits_ == 2 || bits_ == 4;
    const bool good = color_ == 0   ? little || bits_ == 8 || bits_ == 16
                      : color_ == 3 ? little || bits_ == 8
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
      if (!detail::png::unfilter(row.first(size), above.last(size).subspan(1), bpp)) {
        return false;
      }
    }
    return true;
  }

  /** @brief The pixels of @p row from the number @p x on, as many as @p to takes: they have to be there. Whether the
   * palette has all their colours. */
  [[nodiscard]] RELOCO_NOINLINE bool load(span<const std::byte> row, std::size_t x, span<color> to) const noexcept {
    const unsigned pixel = channels() * bits_;
    RELOCO_ASSERT(row.size() >= ((x + to.size()) * pixel + 7U) / 8U, "png: fewer pixels than asked for");
    if (color_ == 3) {
      return load_palette(row, x, to);
    }
    if (bits_ == 8) {
      load_pixels(row.skip_chunks(x, channels()),
                  color_ == 0   ? picture_format::gray8
                  : color_ == 2 ? picture_format::rgb8
                  : color_ == 4 ? picture_format::gray_alpha8
                                : picture_format::rgba8,
                  to);
      if (!transparent_.empty()) {
        for (color &c : to) {
          c.a = is_transparent(c.r, c.g, c.b) ? 0 : 255;
        }
      }
      return true;
    }
    if (bits_ == 16) {
      load_wide(row, x, to);
      return true;
    }
    const unsigned scale = 255U / ((1U << bits_) - 1U);
    for (color &c : to) {
      RELOCO_UNSAFE("the pixels up to x + to.size() are in the row: asserted above") {
        const unsigned v = little(row, x++);
        const auto g = static_cast<std::uint8_t>(v * scale);
        c = {g, g, g, is_transparent(v, v, v) ? std::uint8_t{0} : std::uint8_t{255}};
      }
    }
    return true;
  }
  /** @brief The number @p x of a row, of less than 8 bits. */
  [[nodiscard]] RELOCO_UNSAFE("callers pass a pixel of the row") unsigned little(span<const std::byte> row,
                                                                                 std::size_t x) const noexcept {
    const std::size_t bit = x * bits_;
    RELOCO_UNSAFE("the pixel is in the row, by the contract") {
      return std::to_integer<unsigned>(row.unchecked_at(bit / 8U)) >> (8U - bits_ - bit % 8U) & ((1U << bits_) - 1U);
    }
  }
  [[nodiscard]] bool load_palette(span<const std::byte> row, std::size_t x, span<color> to) const noexcept {
    const std::size_t colors = palette_.size() / 3;
    for (color &c : to) {
      RELOCO_UNSAFE("`load` asserted that the row has all these pixels, and i is compared before it is used") {
        const std::size_t i = bits_ == 8 ? std::to_integer<std::size_t>(row.unchecked_at(x)) : little(row, x);
        ++x;
        if (i >= colors) {
          return false;
        }
        c = entry(i);
      }
    }
    return true;
  }
  [[nodiscard]] RELOCO_UNSAFE("callers pass the number of a colour that is there") color
      entry(std::size_t i) const noexcept {
    RELOCO_UNSAFE("the palette has the colour, by the contract, and its alpha is only read if it is there") {
      const auto part = [&](std::size_t n) noexcept {
        return std::to_integer<std::uint8_t>(palette_.unchecked_at(i * 3 + n));
      };
      return {part(0), part(1), part(2),
              i < transparent_.size() ? std::to_integer<std::uint8_t>(transparent_.unchecked_at(i))
                                      : std::uint8_t{255}};
    }
  }
  void load_wide(span<const std::byte> row, std::size_t x, span<color> to) const noexcept {
    const std::size_t step = channels() * std::size_t{2};
    const std::size_t green = is_gray() ? 0 : 1;
    const std::size_t alpha = color_ == 4 ? 1 : 3;
    std::size_t at = x * step;
    for (color &c : to) {
      RELOCO_UNSAFE("`load` asserted that the row has all these pixels, and none is read past its last channel") {
        const auto whole = [&](std::size_t channel) noexcept {
          return std::to_integer<unsigned>(row.unchecked_at(at + channel * 2)) << 8U |
                 std::to_integer<unsigned>(row.unchecked_at(at + channel * 2 + 1));
        };
        const unsigned r = whole(0);
        const unsigned g = whole(green);
        const unsigned b = whole(green * 2);
        c = {static_cast<std::uint8_t>(r >> 8U), static_cast<std::uint8_t>(g >> 8U), static_cast<std::uint8_t>(b >> 8U),
             color_ >= 4 ? static_cast<std::uint8_t>(whole(alpha) >> 8U) : std::uint8_t{255}};
        if (is_transparent(r, g, b)) {
          c.a = 0;
        }
      }
      at += step;
    }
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
  /** @brief Makes the pixels of a row, whose bytes begin at @p from in the same memory, further on. */
  [[nodiscard]] RELOCO_NOINLINE bool convert(span<std::byte> memory, std::size_t from, std::uint32_t w, std::uint32_t y,
                                             const detail::png::pass &p, picture_format f) const noexcept {
    const std::size_t pixel = bytes_per_pixel(f);
    const std::size_t size = row_size(w) - 1;
    std::size_t to = (std::size_t{width_} * (p.y + std::size_t{y} * p.dy) + p.x) * pixel;
    const std::size_t step = p.dx * pixel;
    array<color, detail::pixels::block> block{};
    for (std::size_t x = 0; x < w;) {
      const span<color> some = block.as_span().first(std::min<std::size_t>(block.size(), w - x));
      if (!load(memory.subspan(from, size), x, some)) {
        return false;
      }
      x += some.size();
      if (p.dx == 1) {
        store_pixels(some, memory.subspan(to, some.size() * pixel), f);
        to += some.size() * pixel;
        continue;
      }
      for (std::size_t i = 0; i < some.size(); ++i, to += step) {
        store_pixels(some.subspan(i, 1), memory.subspan(to, pixel), f);
      }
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

namespace detail::png {
/** @brief The format of a file that we write. */
[[nodiscard]] constexpr picture_format written_format(picture_format f) noexcept {
  return is_gray(f) ? (has_alpha(f) ? picture_format::gray_alpha8 : picture_format::gray8)
                    : (has_alpha(f) ? picture_format::rgba8 : picture_format::rgb8);
}
[[nodiscard]] constexpr std::size_t written_bytes(picture_format f) noexcept {
  return bytes_per_pixel(written_format(f));
}
} // namespace detail::png

/** @brief The bytes of `scratch` that `write_png` needs. */
[[nodiscard]] constexpr std::size_t png_scratch(const picture &p) noexcept {
  return (p.width * detail::png::written_bytes(p.format) + 1) * p.height;
}
/** @brief A size that is always enough for `write_png`. */
[[nodiscard]] constexpr std::size_t png_bound(const picture &p) noexcept {
  return deflate_bound(png_scratch(p)) + detail::png::file_signature.size() + 3 * detail::png::chunk_around + 13;
}

namespace detail::png {

/** @brief How far the bytes of a row are from 0 after a filter, which tells how well they will pack. @p above is as
 * long as @p row. */
template <unsigned Filter>
[[nodiscard]] std::size_t weight(span<const std::byte> row, span<const std::byte> above, std::size_t bpp) noexcept {
  RELOCO_ASSERT(above.size() == row.size(), "png: rows of different sizes");
  std::uint32_t sum = 0; // a row has less than 2^24 bytes for that; if more, the choice is not the best
  const auto distance = [](unsigned v) noexcept { return (v & 0xFFU) < 128 ? v & 0xFFU : 256U - (v & 0xFFU); };
  const std::size_t n = row.size();
  const std::size_t head = std::min(bpp, n);
  RELOCO_UNSAFE("i < n, the size of both rows (asserted above), and i - bpp is only used from bpp on") {
    const auto value = [](std::byte b) noexcept { return std::to_integer<unsigned>(b); };
    for (std::size_t i = 0; i < head; ++i) {
      sum += distance(value(row.unchecked_at(i)) - predict(Filter, 0, value(above.unchecked_at(i)), 0));
    }
    for (std::size_t i = head; i < n; ++i) {
      sum += distance(value(row.unchecked_at(i)) - predict(Filter, value(row.unchecked_at(i - bpp)),
                                                           value(above.unchecked_at(i)),
                                                           value(above.unchecked_at(i - bpp))));
    }
  }
  return sum;
}
/** @brief Filters a row where it is, from the end, as each byte needs those before it as they were. */
RELOCO_NOINLINE inline void filter_row(span<std::byte> row, span<const std::byte> above, unsigned filter,
                                       std::size_t bpp) noexcept {
  RELOCO_ASSERT(above.empty() || above.size() == row.size(), "png: rows of different sizes");
  const bool first = above.empty();
  RELOCO_UNSAFE("i < row.size(), which is also above's unless that is not used, and i - bpp is only used from bpp on") {
    const auto value = [](std::byte b) noexcept { return std::to_integer<unsigned>(b); };
    for (std::size_t i = row.size(); filter != 0 && i-- > 0;) {
      const unsigned a = i >= bpp ? value(row.unchecked_at(i - bpp)) : 0;
      const unsigned b = first ? 0 : value(above.unchecked_at(i));
      const unsigned c = first || i < bpp ? 0 : value(above.unchecked_at(i - bpp));
      row.unchecked_at(i) = static_cast<std::byte>(value(row.unchecked_at(i)) - predict(filter, a, b, c));
    }
  }
}
/** @brief The filter that leaves the bytes closest to 0. */
[[nodiscard]] RELOCO_NOINLINE inline unsigned best_filter(span<const std::byte> row, span<const std::byte> above,
                                                          std::size_t bpp) noexcept {
  const array<std::size_t, 5> weights{{weight<0>(row, above, bpp), weight<1>(row, above, bpp),
                                       weight<2>(row, above, bpp), weight<3>(row, above, bpp),
                                       weight<4>(row, above, bpp)}};
  unsigned best = 0;
  for (unsigned i = 1; i < weights.size(); ++i) {
    best = weights[i] < weights[best] ? i : best;
  }
  return best;
}
/** @brief Filters all rows where they are, from the last one, as each needs the one above as it was. */
RELOCO_NOINLINE inline void filter_all(span<std::byte> rows, std::size_t size, std::size_t bpp) noexcept {
  for (std::size_t end = rows.size(); end != 0; end -= size) {
    const auto [before, rest] = rows.split_at(end - size);
    const span<std::byte> row = rest.first(size);
    if (before.empty()) {
      row[0] = std::byte{1}; // the only one with nothing above it: as good a guess as any
      filter_row(row.subspan(1), {}, 1, bpp);
    } else {
      const span<const std::byte> above = before.last(size).subspan(1);
      const unsigned filter = best_filter(row.subspan(1), above, bpp);
      row[0] = static_cast<std::byte>(filter);
      filter_row(row.subspan(1), above, filter, bpp);
    }
  }
}
/** @brief The pixels of @p from, as the file has them. */
RELOCO_NOINLINE inline void put_row(span<const std::byte> from, picture_format f, span<std::byte> to) noexcept {
  const picture_format format = written_format(f);
  if (f == format) {
    to.copy_from(from);
    return;
  }
  const std::size_t in = bytes_per_pixel(f);
  const std::size_t out = bytes_per_pixel(format);
  array<color, pixels::block> block{};
  for (std::size_t x = 0; x < from.size() / in;) {
    const span<color> some = block.as_span().first(std::min(block.size(), from.size() / in - x));
    load_pixels(from.subspan(x * in), f, some);
    store_pixels(some, to.subspan(x * out), format);
    x += some.size();
  }
}

/** @brief Puts what is around the data of a chunk, which is there already: its end. */
[[nodiscard]] inline std::size_t close_chunk(span<std::byte> out, std::size_t at, std::uint32_t type,
                                             std::size_t size) noexcept {
  store32(out.subspan(at, 4), static_cast<std::uint32_t>(size));
  store32(out.subspan(at).subspan(4, 4), type);
  const std::size_t covered = 4 + std::min(size, out.size());
  const std::uint32_t crc = crc32::compute(span<const std::byte>(out).subspan(at).subspan(4, covered));
  store32(out.subspan(at).subspan(8).subspan(size, 4), crc);
  return at + size + chunk_around;
}

struct RELOCO_POINTER file_header {
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint8_t bits{8};
  std::uint8_t color{0};
  span<const reloco::color> palette{};
};
/** @brief Writes a file with these rows, which have their filters. */
[[nodiscard]] RELOCO_NOINLINE inline result<std::size_t> finish_file(const file_header &h, span<const std::byte> rows,
                                                                     span<std::byte> out, deflate_space work,
                                                                     deflate_level level) noexcept {
  const std::size_t colors = h.palette.size();
  const bool alpha =
      std::any_of(h.palette.begin(), h.palette.end(), [](const reloco::color &c) noexcept { return c.a != 255; });
  const std::size_t before = file_signature.size() + 13 + chunk_around + 8 +
                             (colors != 0 ? colors * 3 + chunk_around : 0) +
                             (alpha ? colors + chunk_around : 0); // up to the data of IDAT
  constexpr std::size_t after = 4 + chunk_around;
  if (out.size() < before + after) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  for (std::size_t i = 0; i < file_signature.size(); ++i) {
    out[i] = std::byte{file_signature[i]};
  }
  const span<std::byte> header = out.subspan(file_signature.size() + 8, 13);
  store32(header, h.width);
  store32(header.subspan(4), h.height);
  header[8] = std::byte{h.bits};
  header[9] = std::byte{h.color};
  header[10] = header[11] = header[12] = std::byte{0};
  std::size_t at = close_chunk(out, file_signature.size(), ihdr, 13);
  if (colors != 0) {
    store_pixels(h.palette, out.subspan(at).subspan(8, colors * 3), picture_format::rgb8);
    at = close_chunk(out, at, plte, colors * 3);
  }
  if (alpha) {
    for (std::size_t i = 0; i < colors; ++i) {
      out[at + 8 + i] = std::byte{h.palette[i].a};
    }
    at = close_chunk(out, at, trns, colors);
  }
  const auto size = zlib_compress(rows, out.subspan(before, out.size() - before - after), work, level);
  if (!size) {
    return reloco::unexpected(size.error());
  }
  if (*size > 0x7FFFFFFF) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  at = close_chunk(out, at, idat, *size);
  return close_chunk(out, at, iend, 0);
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
  const std::size_t bpp = written_bytes(p.format);
  const std::size_t row = p.width * bpp + 1;
  if (scratch.size() / row < p.height) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  for (std::uint32_t y = 0; y < p.height; ++y) {
    put_row(p.row(y), p.format, scratch.subspan(row * y + 1, row - 1));
  }
  filter_all(scratch.first(row * p.height), row, bpp);
  file_header h;
  h.width = p.width;
  h.height = p.height;
  h.color = static_cast<std::uint8_t>((is_gray(p.format) ? 0 : 2) + (has_alpha(p.format) ? 4 : 0));
  return finish_file(h, scratch.first(row * p.height), out, work, level);
}

/** @brief The bytes of `scratch` that `write_png` needs. */
[[nodiscard]] constexpr std::size_t png_scratch(const indexed_picture &p) noexcept {
  return (p.row_bytes() + 1) * p.height;
}
/** @brief A size that is always enough for `write_png`. */
[[nodiscard]] constexpr std::size_t png_bound(const indexed_picture &p) noexcept {
  return deflate_bound(png_scratch(p)) + detail::png::file_signature.size() + 5 * detail::png::chunk_around + 13 +
         p.palette.size() * 4;
}
/** @brief The same for a picture with a palette, which stays one. */
[[nodiscard]] RELOCO_NOINLINE inline result<std::size_t>
write_png(const indexed_picture &p, span<std::byte> out, span<std::byte> scratch, detail::deflate_space work,
          deflate_level level = deflate_level::balanced) noexcept {
  using namespace detail::png;
  if (!p.is_valid() || p.width > 0x7FFFFFFF || p.height > 0x7FFFFFFF) {
    return reloco::unexpected(error::invalid_argument);
  }
  const std::size_t row = p.row_bytes() + 1;
  if (scratch.size() / row < p.height) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  for (std::uint32_t y = 0; y < p.height; ++y) {
    const span<std::byte> to = scratch.subspan(row * y, row);
    to[0] = std::byte{0}; // numbers of colours have no order that a filter could use
    to.subspan(1).copy_from(p.row(y));
  }
  file_header h;
  h.width = p.width;
  h.height = p.height;
  h.bits = static_cast<std::uint8_t>(p.bits);
  h.color = 3;
  h.palette = p.palette;
  return finish_file(h, scratch.first(row * p.height), out, work, level);
}

} // namespace reloco
