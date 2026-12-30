// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file qr_code.hpp
 * @brief Makes QR codes, for a display, a label or a terminal, without allocating.
 *
 * @code
 * reloco::qr_code<10> code;                                      // up to version 10: 57 * 57 modules
 * if (auto ok = code.encode("https://example.org/setup?id=42"); !ok) return ok;
 * for (unsigned y = 0; y < code.size(); ++y)
 *   for (unsigned x = 0; x < code.size(); ++x)
 *     draw(x + 4, y + 4, code.is_dark(x, y));                     // with 4 light ones around it
 * @endcode
 *
 * | `MaxVersion` | Modules   | Bytes of text, with `low` to `high` protection | Size of the object |
 * |--------------|-----------|------------------------------------------------|--------------------|
 * | 3            | 29 * 29   | 53 to 24                                       | 0.3 KiB            |
 * | 10           | 57 * 57   | 271 to 119                                     | 1.2 KiB            |
 * | 20           | 97 * 97   | 858 to 382                                     | 3.4 KiB            |
 * | 40           | 177 * 177 | 2953 to 1273                                   | 11.3 KiB           |
 *
 * - The code gets the smallest version that will do, and then the best protection that fits in that.
 * - Text of digits only, or of digits, capitals and ` $%*+-./:` only, takes less room. So `HTTPS://EXAMPLE.ORG/A1`
 * makes a smaller code than the same in small letters.
 * - Other text should be UTF-8, which today's readers expect. Bytes are fine too, if the reader takes them.
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "galois.hpp"
#include "int_ops.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief How much of a code may be damaged or covered: about 7, 15, 25 or 30 percent. */
enum class qr_protection : std::uint8_t { low, medium, quartile, high };

namespace detail::qr {

/** @brief Bytes of parity in each block, by protection and version. */
inline constexpr array<array<std::uint8_t, 40>, 4> parity_sizes{{
    {7,  10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28,
     28, 28, 30, 30, 26, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
    {10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26,
     26, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28},
    {13, 22, 18, 26, 18, 24, 18, 22, 20, 24, 28, 26, 24, 20, 30, 24, 28, 28, 26, 30,
     28, 30, 30, 30, 30, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
    {17, 28, 22, 16, 22, 28, 26, 26, 24, 28, 24, 28, 22, 24, 24, 30, 28, 28, 26, 28,
     30, 24, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
}};
/** @brief Blocks, each with a parity of its own. */
inline constexpr array<array<std::uint8_t, 40>, 4> block_counts{{
    {1, 1, 1, 1,  1,  2,  2,  2,  2,  4,  4,  4,  4,  4,  6,  6,  6,  6,  7,  8,
     8, 9, 9, 10, 12, 12, 12, 13, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 24, 25},
    {1,  1,  1,  2,  2,  4,  4,  4,  5,  5,  5,  8,  9,  9,  10, 10, 11, 13, 14, 16,
     17, 17, 18, 20, 21, 23, 25, 26, 28, 29, 31, 33, 35, 37, 38, 40, 43, 45, 47, 49},
    {1,  1,  2,  2,  4,  4,  6,  6,  8,  8,  8,  10, 12, 16, 12, 17, 16, 18, 21, 20,
     23, 23, 25, 27, 29, 34, 34, 35, 38, 40, 43, 45, 48, 51, 53, 56, 59, 62, 65, 68},
    {1,  1,  2,  4,  4,  4,  5,  6,  8,  8,  11, 11, 16, 16, 18, 16, 19, 21, 25, 25,
     25, 34, 30, 32, 35, 37, 40, 42, 45, 48, 51, 54, 57, 60, 63, 66, 70, 74, 77, 81},
}};

[[nodiscard]] constexpr unsigned size_of(unsigned version) noexcept { return 17 + 4 * version; }

/** @brief Bytes of data and parity in a code. */
[[nodiscard]] constexpr std::size_t capacity(unsigned version) noexcept {
  std::size_t bits = (std::size_t{16} * version + 128) * version + 64;
  if (version >= 2) {
    const std::size_t marks = version / 7 + 2;
    bits -= (25 * marks - 10) * marks - 55;
    bits -= version >= 7 ? 36U : 0U;
  }
  return bits / 8;
}

/** @brief How the bytes are divided into blocks. The later blocks may have one byte of data more. */
struct layout {
  std::size_t blocks{0};
  std::size_t parity{0};  // of each block
  std::size_t shorter{0}; // how many blocks have `data` bytes, and not one more
  std::size_t data{0};
  std::size_t all_data{0};

  [[nodiscard]] constexpr std::size_t start_of(std::size_t block) const noexcept {
    return block * data + (block > shorter ? block - shorter : 0);
  }
  [[nodiscard]] constexpr std::size_t size_of(std::size_t block) const noexcept {
    return data + (block >= shorter ? 1U : 0U);
  }
  /** @brief Where the byte is that comes at @p i in the code: one of each block in turn, first the data. */
  [[nodiscard]] constexpr std::size_t place(std::size_t i) const noexcept {
    if (i >= all_data) {
      const std::size_t p = i - all_data;
      return all_data + p % blocks * parity + p / blocks;
    }
    const std::size_t row = i / blocks;
    return row < data ? start_of(i % blocks) + row : start_of(i - data * blocks + shorter) + data;
  }
};
[[nodiscard]] constexpr layout layout_of(unsigned version, qr_protection p) noexcept {
  layout l;
  const std::size_t all = capacity(version);
  l.blocks = block_counts[static_cast<std::size_t>(p)][version - 1];
  l.parity = parity_sizes[static_cast<std::size_t>(p)][version - 1];
  l.shorter = l.blocks - all % l.blocks;
  l.data = all / l.blocks - l.parity;
  l.all_data = all - l.blocks * l.parity;
  return l;
}

enum class mode : std::uint8_t { digits = 1, capitals = 2, bytes = 4 };

/** @brief The value of @p c among digits, capitals and some signs, or 45. */
[[nodiscard]] constexpr unsigned capital_value(char c) noexcept {
  if (c >= '0' && c <= '9') {
    return static_cast<unsigned>(c - '0');
  }
  if (c >= 'A' && c <= 'Z') {
    return static_cast<unsigned>(c - 'A') + 10U;
  }
  constexpr string_view signs = " $%*+-./:";
  unsigned at = 0;
  while (at < signs.size() && signs[at] != c) {
    ++at;
  }
  return 36U + at;
}
[[nodiscard]] constexpr mode mode_of(string_view text) noexcept {
  mode m = mode::digits;
  for (const char c : text) {
    const unsigned v = capital_value(c);
    if (v > 44) {
      return mode::bytes;
    }
    m = v > 9 ? mode::capitals : m;
  }
  return m;
}
/** @brief Bits of the number of characters. */
[[nodiscard]] constexpr unsigned count_bits(mode m, unsigned version) noexcept {
  const unsigned step = version < 10 ? 0U : version < 27 ? 1U : 2U;
  return m == mode::bytes ? (step == 0 ? 8U : 16U) : (m == mode::digits ? 10U : 9U) + 2U * step;
}
[[nodiscard]] constexpr std::size_t text_bits(mode m, std::size_t size) noexcept {
  return m == mode::bytes      ? size * 8
         : m == mode::capitals ? size / 2 * 11 + size % 2 * 6
                               : size / 3 * 10 + (size % 3 == 0 ? 0U : size % 3 * 3 + 1U);
}

/** @brief Modules in a square, a bit each. */
template <unsigned MaxVersion> class grid {
public:
  constexpr void clear() noexcept { bits_ = {}; }
  [[nodiscard]] constexpr bool get(unsigned x, unsigned y) const noexcept {
    const std::size_t at = place(x, y);
    return (static_cast<unsigned>(bits_[at / 8]) >> (at % 8) & 1U) != 0;
  }
  constexpr void set(unsigned x, unsigned y, bool dark) noexcept {
    const std::size_t at = place(x, y);
    const unsigned bit = 1U << (at % 8);
    bits_[at / 8] = static_cast<std::uint8_t>(dark ? bits_[at / 8] | bit : bits_[at / 8] & ~bit);
  }

private:
  static constexpr std::size_t side = size_of(MaxVersion);
  [[nodiscard]] static constexpr std::size_t place(unsigned x, unsigned y) noexcept { return y * side + x; }
  array<std::uint8_t, (side * side + 7) / 8> bits_{};
};

/** @brief Whether @p mask, 0 to 7, turns the module at @p x and @p y. */
[[nodiscard]] constexpr bool is_turned(unsigned mask, unsigned x, unsigned y) noexcept {
  switch (mask) {
  case 0:
    return (x + y) % 2 == 0;
  case 1:
    return y % 2 == 0;
  case 2:
    return x % 3 == 0;
  case 3:
    return (x + y) % 3 == 0;
  case 4:
    return (x / 3 + y / 2) % 2 == 0;
  case 5:
    return x * y % 2 + x * y % 3 == 0;
  case 6:
    return (x * y % 2 + x * y % 3) % 2 == 0;
  default:
    return ((x + y) % 2 + x * y % 3) % 2 == 0;
  }
}

/** @brief Counts what makes a line hard to read: long runs, and what looks like a corner. */
class line_penalty {
public:
  constexpr void add(bool dark) noexcept {
    run_ = dark == ((last_ & 1U) != 0) && seen_ != 0 ? run_ + 1U : 1U;
    points_ += run_ == 5 ? 3U : run_ > 5 ? 1U : 0U;
    last_ = (last_ << 1U | (dark ? 1U : 0U)) & 0x7FFU;
    ++seen_;
    points_ += seen_ >= 11 && (last_ == 0x5D0U || last_ == 0x05DU) ? 40U : 0U;
  }
  [[nodiscard]] constexpr std::uint32_t points() const noexcept { return points_; }

private:
  std::uint32_t points_{0};
  unsigned last_{0};
  unsigned run_{0};
  unsigned seen_{0};
};

} // namespace detail::qr

struct qr_options {
  qr_protection protection{qr_protection::medium}; ///< At least; it is more if that needs no larger version.
  unsigned min_version{1};                         ///< For codes that all have the same size.
};

/** @brief A QR code of version 1 to @p MaxVersion; see the file comment. */
template <unsigned MaxVersion = 10> class qr_code {
  static_assert(MaxVersion >= 1 && MaxVersion <= 40, "qr_code: MaxVersion is 1 to 40");

public:
  /** @brief Becomes the code of @p text. `capacity_exceeded` if it does not fit; there is no code then. */
  [[nodiscard]] result<void> encode(string_view text, const qr_options &options = {}) noexcept {
    size_ = 0;
    const detail::qr::mode m = detail::qr::mode_of(text);
    unsigned version = std::max(options.min_version, 1U);
    while (version <= MaxVersion && !fits(m, text.size(), version, options.protection)) {
      ++version;
    }
    if (version > MaxVersion) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    protection_ = options.protection;
    while (protection_ != qr_protection::high && fits(m, text.size(), version, next(protection_))) {
      protection_ = next(protection_);
    }
    size_ = detail::qr::size_of(version);
    const auto layout = detail::qr::layout_of(version, protection_);
    write_text(text, m, layout.all_data);
    add_parity(layout);
    draw_patterns();
    draw_words(layout);
    choose_mask();
    return {};
  }

  /** @brief Modules on each side, 21 to 177; 0 if there is no code. */
  [[nodiscard]] constexpr unsigned size() const noexcept { return size_; }
  /** @brief Whether the module in column @p x and row @p y is dark; those outside are light. */
  [[nodiscard]] constexpr bool is_dark(unsigned x, unsigned y) const noexcept {
    return x < size_ && y < size_ && dark_.get(x, y);
  }
  [[nodiscard]] constexpr unsigned version() const noexcept { return size_ == 0 ? 0 : (size_ - 17) / 4; }
  [[nodiscard]] constexpr qr_protection protection() const noexcept { return protection_; }

private:
  [[nodiscard]] static constexpr qr_protection next(qr_protection p) noexcept {
    return static_cast<qr_protection>(static_cast<unsigned>(p) + 1U);
  }
  [[nodiscard]] static constexpr bool fits(detail::qr::mode m, std::size_t size, unsigned version,
                                           qr_protection p) noexcept {
    const std::size_t room = saturating_product(detail::qr::layout_of(version, p).all_data, 8U);
    const unsigned count = detail::qr::count_bits(m, version);
    return size <= room && size < std::size_t{1} << count &&
           saturating_sum(4U, count, detail::qr::text_bits(m, size)) <= room;
  }

  constexpr void put(std::size_t &at, unsigned value, unsigned bits) noexcept {
    for (unsigned i = bits; i-- != 0; ++at) {
      words_[at / 8] |= static_cast<std::byte>((value >> i & 1U) << (7U - at % 8));
    }
  }
  constexpr void write_text(string_view text, detail::qr::mode m, std::size_t room) noexcept {
    words_ = {};
    std::size_t at = 0;
    put(at, static_cast<unsigned>(m), 4);
    put(at, static_cast<unsigned>(text.size()), detail::qr::count_bits(m, version()));
    const std::size_t group = m == detail::qr::mode::digits ? 3 : m == detail::qr::mode::capitals ? 2 : 1;
    for (std::size_t i = 0; i < text.size(); i += group) {
      const std::size_t n = std::min(group, text.size() - i);
      unsigned v = 0;
      for (std::size_t k = 0; k < n; ++k) {
        const char c = text[i + k];
        v = m == detail::qr::mode::bytes ? static_cast<unsigned char>(c)
                                         : v * (group == 3 ? 10U : 45U) + detail::qr::capital_value(c);
      }
      put(at, v, static_cast<unsigned>(detail::qr::text_bits(m, n)));
    }
    at = std::min(at + 4, room * 8); // zeros that end the text
    bool odd = true;
    for (std::size_t i = (at + 7) / 8; i < room; ++i, odd = !odd) {
      words_[i] = odd ? std::byte{0xEC} : std::byte{0x11};
    }
  }
  void add_parity(const detail::qr::layout &l) noexcept {
    using field = gf256<>;
    array<std::byte, 30> generator{};
    const span<std::byte> g = generator.as_span().first(l.parity);
    g[l.parity - 1] = std::byte{1};
    for (std::size_t root = 0; root < l.parity; ++root) { // times (x - 2^root)
      const auto r = field::power(root);
      for (std::size_t i = 0; i < l.parity; ++i) {
        const auto v = field::mul(std::to_integer<std::uint8_t>(g[i]), r);
        g[i] = static_cast<std::byte>(v) ^ (i + 1 < l.parity ? g[i + 1] : std::byte{0});
      }
    }
    const auto [data, all_parity] = words_.as_span().split_at(l.all_data);
    for (std::size_t block = 0; block < l.blocks; ++block) {
      const span<std::byte> parity = all_parity.nth_chunk(block, l.parity);
      const std::size_t start = l.start_of(block);
      for (const std::byte b : data.subspan(start, l.size_of(block))) {
        const std::byte factor = b ^ parity[0];
        for (std::size_t k = 0; k + 1 < l.parity; ++k) {
          parity[k] = parity[k + 1];
        }
        parity[l.parity - 1] = std::byte{0};
        field::mul_add(parity, std::to_integer<std::uint8_t>(factor), g);
      }
    }
  }

  constexpr void fix(unsigned x, unsigned y, bool dark) noexcept {
    dark_.set(x, y, dark);
    fixed_.set(x, y, true);
  }
  constexpr void draw_patterns() noexcept {
    dark_.clear();
    fixed_.clear();
    for (unsigned i = 0; i < size_; ++i) {
      fix(6, i, i % 2 == 0);
      fix(i, 6, i % 2 == 0);
    }
    for (unsigned y = 0; y < 8; ++y) { // the corners, each with a light line around it
      for (unsigned x = 0; x < 8; ++x) {
        const unsigned ring = std::max(x > 3 ? x - 3U : 3U - x, y > 3 ? y - 3U : 3U - y);
        const bool dark = ring != 2 && ring != 4;
        fix(x, y, dark);
        fix(size_ - 1 - x, y, dark);
        fix(x, size_ - 1 - y, dark);
      }
    }
    const unsigned marks = version() == 1 ? 0U : version() / 7 + 2;
    for (unsigned i = 0; i < marks; ++i) {
      for (unsigned k = 0; k < marks; ++k) {
        const bool corner = (i == 0 && (k == 0 || k == marks - 1)) || (i == marks - 1 && k == 0);
        for (unsigned at = 0; at < (corner ? 0U : 25U); ++at) {
          const unsigned x = at % 5;
          const unsigned y = at / 5;
          fix(mark(i, marks) - 2 + x, mark(k, marks) - 2 + y, x % 4 == 0 || y % 4 == 0 || at == 12);
        }
      }
    }
    if (version() >= 7) {
      unsigned rest = version();
      for (unsigned i = 0; i < 12; ++i) {
        rest = rest << 1U ^ (rest >> 11U) * 0x1F25U;
      }
      const unsigned bits = version() << 12U | rest;
      for (unsigned i = 0; i < 18; ++i) {
        fix(size_ - 11 + i % 3, i / 3, (bits >> i & 1U) != 0);
        fix(i / 3, size_ - 11 + i % 3, (bits >> i & 1U) != 0);
      }
    }
    draw_format(0);
  }
  /** @brief The center of mark @p i of @p count in each direction. */
  [[nodiscard]] constexpr unsigned mark(unsigned i, unsigned count) const noexcept {
    const unsigned step = version() == 32 ? 26U : (version() * 4 + count * 2 + 1) / (count * 2 - 2) * 2;
    return i == 0 ? 6U : size_ - 7 - (count - 1 - i) * step;
  }
  constexpr void draw_format(unsigned mask) noexcept {
    constexpr array<std::uint8_t, 4> level{{1, 0, 3, 2}};
    const unsigned data = static_cast<unsigned>(level[static_cast<std::size_t>(protection_)]) << 3U | mask;
    unsigned rest = data;
    for (unsigned i = 0; i < 10; ++i) {
      rest = rest << 1U ^ (rest >> 9U) * 0x537U;
    }
    const unsigned bits = (data << 10U | rest) ^ 0x5412U;
    for (unsigned i = 0; i < 15; ++i) {
      const bool dark = (bits >> i & 1U) != 0;
      if (i < 8) {
        fix(8, i + (i > 5 ? 1U : 0U), dark);
        fix(size_ - 1 - i, 8, dark);
      } else {
        fix(i == 8 ? 7U : 14U - i, 8, dark);
        fix(8, size_ - 15 + i, dark);
      }
    }
    fix(8, size_ - 8, true);
  }
  /** @brief In pairs of columns from the right, up and down in turn. */
  constexpr void draw_words(const detail::qr::layout &l) noexcept {
    const std::size_t all = detail::qr::capacity(version()) * 8;
    std::size_t at = 0;
    bool up = true;
    for (unsigned right = size_ - 1; right < size_; right -= right == 8 ? 3U : 2U, up = !up) {
      for (unsigned i = 0; i < size_ * 2; ++i) {
        const unsigned x = right - i % 2;
        const unsigned y = up ? size_ - 1 - i / 2 : i / 2;
        if (at < all && !fixed_.get(x, y)) {
          dark_.set(x, y, (std::to_integer<unsigned>(words_[l.place(at / 8)]) >> (7U - at % 8) & 1U) != 0);
          ++at;
        }
      }
    }
  }
  constexpr void turn(unsigned mask) noexcept {
    for (unsigned y = 0; y < size_; ++y) {
      for (unsigned x = 0; x < size_; ++x) {
        if (!fixed_.get(x, y) && detail::qr::is_turned(mask, x, y)) {
          dark_.set(x, y, !dark_.get(x, y));
        }
      }
    }
  }
  constexpr void choose_mask() noexcept {
    unsigned best = 0;
    std::uint32_t least = 0xFFFFFFFFU;
    for (unsigned mask = 0; mask < 8; ++mask) {
      draw_format(mask);
      turn(mask);
      const std::uint32_t p = penalty();
      turn(mask); // back again
      if (p < least) {
        least = p;
        best = mask;
      }
    }
    draw_format(best);
    turn(best);
  }
  [[nodiscard]] constexpr std::uint32_t penalty() const noexcept {
    std::uint32_t points = 0;
    std::uint32_t dark = 0;
    for (unsigned a = 0; a < size_; ++a) {
      detail::qr::line_penalty row;
      detail::qr::line_penalty column;
      for (unsigned b = 0; b < size_; ++b) {
        const bool here = dark_.get(b, a);
        row.add(here);
        column.add(dark_.get(a, b));
        dark += here ? 1U : 0U;
        if (a != 0 && b != 0 && dark_.get(b - 1, a) == here && dark_.get(b, a - 1) == here &&
            dark_.get(b - 1, a - 1) == here) {
          points += 3;
        }
      }
      points += row.points() + column.points();
    }
    const std::uint32_t all = size_ * size_;
    const std::uint32_t off = dark * 20 > all * 10 ? dark * 20 - all * 10 : all * 10 - dark * 20;
    return points + off / all * 10; // 10 for each 5 percent from the middle
  }

  detail::qr::grid<MaxVersion> dark_{};
  detail::qr::grid<MaxVersion> fixed_{}; // what is the same whatever the text is
  array<std::byte, detail::qr::capacity(MaxVersion)> words_{};
  unsigned size_{0};
  qr_protection protection_{qr_protection::low};
};

} // namespace reloco
