// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file jpeg.ipp
 * @brief Out-of-line bodies for `jpeg.hpp`. Included from there inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail::jpeg {

/** @brief Where the values of a block are, which come from the lowest frequencies to the highest. */
inline constexpr array<std::uint8_t, 64> zigzag{{0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
                                                 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                                                 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
                                                 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63}};

[[nodiscard]] constexpr std::size_t times(std::size_t a, std::size_t b) noexcept { return yuv::times_plus(a, b, 0); }
[[nodiscard]] constexpr std::uint32_t parts(std::uint32_t size, std::uint32_t of) noexcept {
  return size / of + (size % of != 0 ? 1U : 0U);
}
[[nodiscard]] constexpr unsigned value(std::byte b) noexcept { return std::to_integer<unsigned>(b); }
[[nodiscard]] constexpr unsigned load16(span<const std::byte> s) noexcept { return value(s[0]) << 8U | value(s[1]); }

// The transforms calculate modulo 2^32, so that nonsense in a file gives wrong pixels, but nothing worse. With values
// that a writer could have meant, nothing overflows.

/** @brief @p v / 2^n, rounded; @p v is a signed number. */
[[nodiscard]] constexpr std::uint32_t descale(std::uint32_t v, unsigned n) noexcept {
  constexpr std::uint32_t sign = 0x80000000U;
  return ((v + (1U << (n - 1U)) + sign) >> n) - (sign >> n);
}
[[nodiscard]] constexpr std::uint32_t minus(std::uint32_t v) noexcept { return 0U - v; }

/** @brief Eight values that are @p Step apart, from frequencies to samples (Loeffler, Ligtenberg and Moschytz). */
template <std::size_t Step> constexpr void inverse(array<std::uint32_t, 64> &all, std::size_t at, unsigned n) noexcept {
  const auto in = [&all, at](std::size_t i) noexcept { return all[(at + i * Step) % 64]; };
  const std::uint32_t half = (in(2) + in(6)) * 4433U;
  const std::uint32_t e2 = half - in(6) * 15137U;
  const std::uint32_t e3 = half + in(2) * 6270U;
  const std::uint32_t e0 = (in(0) + in(4)) << 13U;
  const std::uint32_t e1 = (in(0) - in(4)) << 13U;
  const array<std::uint32_t, 4> even{{e0 + e3, e1 + e2, e1 - e2, e0 - e3}};

  const std::uint32_t z5 = (in(7) + in(3) + in(5) + in(1)) * 9633U;
  const std::uint32_t z1 = minus((in(7) + in(1)) * 7373U);
  const std::uint32_t z2 = minus((in(5) + in(3)) * 20995U);
  const std::uint32_t z3 = z5 - (in(7) + in(3)) * 16069U;
  const std::uint32_t z4 = z5 - (in(5) + in(1)) * 3196U;
  const array<std::uint32_t, 4> odd{
      {in(1) * 12299U + z1 + z4, in(3) * 25172U + z2 + z3, in(5) * 16819U + z2 + z4, in(7) * 2446U + z1 + z3}};
  for (std::size_t i = 0; i < 4; ++i) {
    all[(at + i * Step) % 64] = descale(even[i] + odd[i], n);
    all[(at + (7 - i) * Step) % 64] = descale(even[i] - odd[i], n);
  }
}
/** @brief The other direction; what comes out of both passes is 8 times too large. */
template <std::size_t Step, bool First> constexpr void forward(array<std::uint32_t, 64> &all, std::size_t at) noexcept {
  const auto in = [&all, at](std::size_t i) noexcept { return all[(at + i * Step) % 64]; };
  const std::uint32_t a0 = in(0) + in(7);
  const std::uint32_t a7 = in(0) - in(7);
  const std::uint32_t a1 = in(1) + in(6);
  const std::uint32_t a6 = in(1) - in(6);
  const std::uint32_t a2 = in(2) + in(5);
  const std::uint32_t a5 = in(2) - in(5);
  const std::uint32_t a3 = in(3) + in(4);
  const std::uint32_t a4 = in(3) - in(4);
  const std::uint32_t half = (a1 - a2 + a0 - a3) * 4433U;
  const std::uint32_t z5 = (a4 + a6 + a5 + a7) * 9633U;
  const std::uint32_t z1 = minus((a4 + a7) * 7373U);
  const std::uint32_t z2 = minus((a5 + a6) * 20995U);
  const std::uint32_t z3 = z5 - (a4 + a6) * 16069U;
  const std::uint32_t z4 = z5 - (a5 + a7) * 3196U;
  const std::uint32_t e0 = a0 + a3 + a1 + a2;
  const std::uint32_t e4 = a0 + a3 - a1 - a2;
  constexpr unsigned n = First ? 11 : 15;
  auto out = [&all, at](std::size_t i, std::uint32_t v) noexcept { all[(at + i * Step) % 64] = v; };
  out(0, First ? e0 << 2U : descale(e0, 2));
  out(4, First ? e4 << 2U : descale(e4, 2));
  out(2, descale(half + (a0 - a3) * 6270U, n));
  out(6, descale(half - (a1 - a2) * 15137U, n));
  out(7, descale(a4 * 2446U + z1 + z3, n));
  out(5, descale(a5 * 16819U + z2 + z4, n));
  out(3, descale(a6 * 25172U + z2 + z3, n));
  out(1, descale(a7 * 12299U + z1 + z4, n));
}

/** @brief Makes the 8 by 8 samples of a block; @p out begins with the first, and its rows are @p stride apart. */
RELOCO_NOINLINE inline void make_samples(const block &from, const array<std::uint16_t, 64> &quantizer,
                                         array<std::uint32_t, 64> &work, span<std::byte> out,
                                         std::size_t stride) noexcept {
  RELOCO_ASSERT(stride >= 8 && out.size() >= saturating_sum(saturating_product(stride, 7U), 8U),
                "jpeg: no room for a block");
  std::uint32_t any = 0;
  for (std::size_t i = 0; i < 64; ++i) {
    const std::int32_t v = from[zigzag[i] % 64U] * std::int32_t{1};
    const std::uint32_t whole = static_cast<std::uint32_t>(v) * quantizer[i];
    work[zigzag[i] % 64U] = whole;
    any |= i == 0 ? 0 : whole;
  }
  const auto sample = [](std::uint32_t v) noexcept {
    const std::uint32_t s = wrapping_add(v, 128U); // v may be negative
    return static_cast<std::byte>(s < 256U ? s : s < 0x80000000U ? 255U : 0U);
  };
  if (any == 0) { // one colour, as in much of a sky
    const std::byte all = sample(descale(work[0], 3));
    for (std::size_t y = 0; y < 8; ++y) {
      const span<std::byte> row = out.skip_chunks(y, stride).first(8);
      std::fill(row.begin(), row.end(), all);
    }
    return;
  }
  for (std::size_t x = 0; x < 8; ++x) {
    inverse<8>(work, x, 11);
  }
  for (std::size_t y = 0; y < 8; ++y) {
    inverse<1>(work, y * 8, 18);
    const span<std::byte> row = out.skip_chunks(y, stride).first(8);
    for (std::size_t x = 0; x < 8; ++x) {
      RELOCO_UNSAFE("x is below 8, the size of the row") { row.unchecked_at(x) = sample(work[y * 8 + x]); }
    }
  }
}

/** @brief The bits of a scan, from the highest of each byte on. A marker ends them; zeros follow. */
struct RELOCO_POINTER bit_source {
  using word = std::size_t;
  static constexpr unsigned size = sizeof(word) * 8U;

  span<const std::byte> from;
  std::size_t at{0};
  word bits{0}; // the next ones are the highest
  unsigned have{0};
  unsigned made_up{0}; // of those, the ones after the end

  explicit bit_source(span<const std::byte> f RELOCO_LIFETIMEBOUND) noexcept : from(f) {}

  RELOCO_NOINLINE void fill() noexcept {
    while (have <= size - 8U) {
      unsigned v = 0;
      std::size_t next = at;
      if (at < from.size()) {
        RELOCO_UNSAFE("compared with the size before each") {
          v = value(from.unchecked_at(at));
          next = v != 0xFF ? at + 1 : at + 1 < from.size() && from.unchecked_at(at + 1) == std::byte{0} ? at + 2 : at;
        }
      }
      if (next == at) {
        v = 0;
        made_up += 8;
      }
      at = next;
      bits |= static_cast<word>(v) << (size - 8U - have);
      have += 8;
    }
  }
  /** @brief The next @p n bits, 1 to 16. */
  [[nodiscard]] unsigned take(unsigned n) noexcept {
    if (have < n) {
      fill();
    }
    const auto v = static_cast<unsigned>(bits >> (size - n));
    bits <<= n;
    have -= n;
    return v;
  }
  [[nodiscard]] unsigned take_maybe(unsigned n) noexcept { return n == 0 ? 0 : take(n); }
  /** @brief The next symbol; one that no file has if there is none. */
  [[nodiscard]] unsigned symbol(const code_table &t) noexcept {
    if (have < 16) {
      fill();
    }
    const auto next = static_cast<std::uint32_t>(bits >> (size - 16U));
    const unsigned found = t.fast[next >> 8U];
    if (found != 0) {
      bits <<= found >> 8U;
      have -= found >> 8U;
      return found & 0xFFU;
    }
    for (unsigned n = 9; n <= 16; ++n) {
      if (next < t.end[n]) {
        bits <<= n;
        have -= n;
        return t.symbols[((next >> (16U - n)) + t.offset[n]) & 0xFFU];
      }
    }
    return none;
  }
  static constexpr unsigned none = 0x100;
  /** @brief Whether more was taken than there is. */
  [[nodiscard]] bool overrun() const noexcept { return made_up > have; }
  void drop() noexcept {
    bits = 0;
    have = made_up = 0;
  }
};
/** @brief A number of @p n bits, of which half are negative. */
[[nodiscard]] inline std::int32_t signed_bits(bit_source &in, unsigned n) noexcept {
  if (n == 0) {
    return 0;
  }
  const auto v = static_cast<std::int32_t>(in.take(n));
  return v < (std::int32_t{1} << (n - 1U)) ? v - (std::int32_t{1} << n) + 1 : v;
}
[[nodiscard]] constexpr std::int16_t narrow(std::int32_t v) noexcept {
  return static_cast<std::int16_t>(static_cast<std::uint16_t>(static_cast<std::uint32_t>(v) & 0xFFFFU));
}

struct scan {
  array<std::uint8_t, 4> components{};
  std::uint8_t count{0};
  std::uint8_t first{0}; // of the 64 values
  std::uint8_t last{63};
  std::uint8_t high{0}; // the bits that earlier scans had are above this
  std::uint8_t low{0};
};

/** @brief A block of a baseline file. */
[[nodiscard]] inline bool read_block(bit_source &in, const code_table &dc, const code_table &ac, std::int32_t &before,
                                     block &to) noexcept {
  to = {};
  const unsigned size = in.symbol(dc);
  if (size > 15) {
    return false;
  }
  before = narrow(before + signed_bits(in, size));
  to[0] = narrow(before);
  for (unsigned k = 1; k < 64; ++k) {
    const unsigned s = in.symbol(ac);
    const unsigned n = s & 15U;
    if (n == 0) {
      if (s == 0) {
        break;
      }
      if (s != 0xF0) {
        return false;
      }
      k += 15;
      continue;
    }
    k += s >> 4U;
    if (k > 63) { // also for a symbol that there is none
      return false;
    }
    to[zigzag[k] % 64U] = narrow(signed_bits(in, n));
  }
  return true;
}
/** @brief The first bits of some values. @p skip: blocks from here on without any. */
[[nodiscard]] inline bool read_first(bit_source &in, const code_table &ac, const scan &s, std::uint32_t &skip,
                                     block &to) noexcept {
  if (skip != 0) {
    --skip;
    return true;
  }
  for (unsigned k = s.first; k <= s.last; ++k) {
    const unsigned symbol = in.symbol(ac);
    if (symbol == bit_source::none) {
      return false;
    }
    const unsigned n = symbol & 15U;
    const unsigned zeros = symbol >> 4U;
    if (n == 0 && zeros != 15) {
      skip = (1U << zeros) - 1U + in.take_maybe(zeros);
      return true;
    }
    k += zeros;
    if (n != 0) {
      if (k > s.last) {
        return false;
      }
      to[zigzag[k % 64U] % 64U] = narrow(signed_bits(in, n) * (std::int32_t{1} << s.low));
    }
  }
  return true;
}
inline void refine(bit_source &in, std::int32_t one, std::int16_t &v) noexcept {
  if (in.take(1) != 0 && (v & one) == 0) {
    v = narrow(v >= 0 ? v + one : v - one);
  }
}
/** @brief One more bit for some values, and those that only have this one. */
[[nodiscard]] inline bool read_more(bit_source &in, const code_table &ac, const scan &s, std::uint32_t &skip,
                                    block &to) noexcept {
  const std::int32_t one = std::int32_t{1} << s.low;
  unsigned k = s.first;
  for (; skip == 0 && k <= s.last; ++k) {
    const unsigned symbol = in.symbol(ac);
    unsigned zeros = symbol >> 4U;
    std::int32_t fresh = 0;
    if (symbol == bit_source::none || (symbol & 15U) > 1) {
      return false;
    }
    if ((symbol & 15U) == 1) {
      fresh = in.take(1) != 0 ? one : -one;
    } else if (zeros != 15) {
      skip = (1U << zeros) + in.take_maybe(zeros);
      break;
    }
    for (; k <= s.last; ++k) {
      std::int16_t &v = to[zigzag[k % 64U] % 64U];
      if (v != 0) {
        refine(in, one, v);
      } else if (zeros == 0) {
        v = narrow(fresh);
        break;
      } else {
        --zeros;
      }
    }
  }
  if (skip != 0) {
    for (; k <= s.last; ++k) {
      std::int16_t &v = to[zigzag[k % 64U] % 64U];
      if (v != 0) {
        refine(in, one, v);
      }
    }
    --skip;
  }
  return true;
}

/** @brief The next part of a file: a marker, and what belongs to it. */
struct RELOCO_POINTER segment {
  unsigned marker{0};
  span<const std::byte> data{};
  std::size_t end{0}; // in the file
};
[[nodiscard]] RELOCO_NOINLINE inline result<segment> next_segment(span<const std::byte> file RELOCO_LIFETIMEBOUND,
                                                                  std::size_t at) noexcept {
  // Between parts there may be fillers, and after a scan what is left of it.
  while (at < file.size() && file[at] != std::byte{0xFF}) {
    ++at;
  }
  while (at < file.size() && file[at] == std::byte{0xFF}) {
    ++at;
  }
  if (at == file.size()) {
    return reloco::unexpected(error::bad_message);
  }
  segment s;
  s.marker = value(file[at]);
  s.end = at + 1;
  if (s.marker == 0 || s.marker == 1 || (s.marker >= 0xD0 && s.marker <= 0xD9)) { // no data
    return s;
  }
  const span<const std::byte> rest = file.subspan(at).subspan(1);
  if (rest.size() < 2 || load16(rest) < 2 || load16(rest) > rest.size()) {
    return reloco::unexpected(error::bad_message);
  }
  const std::size_t size = load16(rest);
  s.data = rest.subspan(2, size - 2);
  s.end += size;
  return s;
}

/** @brief How the camera was held, from the EXIF part @p tiff; 1 if it does not say. */
[[nodiscard]] RELOCO_NOINLINE inline std::uint8_t orientation_in(span<const std::byte> tiff) noexcept {
  if (tiff.size() < 8 || tiff[0] != tiff[1] || (tiff[0] != std::byte{'I'} && tiff[0] != std::byte{'M'})) {
    return 1;
  }
  const bool little = tiff[0] == std::byte{'I'};
  const auto two = [tiff, little](std::size_t at) noexcept {
    const unsigned v = load16(tiff.subspan(at, 2));
    return little ? v >> 8U | (v & 0xFFU) << 8U : v;
  };
  const std::size_t directory = little ? two(6) << 16U | two(4) : two(4) << 16U | two(6);
  if (directory > tiff.size() - 2) {
    return 1;
  }
  const std::size_t entries = std::min<std::size_t>(two(directory), (tiff.size() - 2 - directory) / 12);
  for (std::size_t i = 0; i < entries; ++i) {
    const std::size_t entry = directory + 2 + i * 12;
    if (two(entry) == 0x0112 && two(entry + 2) == 3) {
      const unsigned v = two(entry + 8);
      return static_cast<std::uint8_t>(v >= 1 && v <= 8 ? v : 1U);
    }
  }
  return 1;
}

[[nodiscard]] RELOCO_NOINLINE inline result<void> read_frame(unsigned marker, span<const std::byte> data,
                                                             frame &f) noexcept {
  if (marker > 0xC2) {
    return reloco::unexpected(error::unsupported_operation);
  }
  if (f.count != 0 || data.size() < 6 || data.size() != 6 + std::size_t{3} * value(data[5])) {
    return reloco::unexpected(error::bad_message);
  }
  f.height = load16(data.subspan(1));
  f.width = load16(data.subspan(3));
  const unsigned count = value(data[5]);
  if (data[0] != std::byte{8} || f.height == 0 || count == 2 || count > 4) {
    return reloco::unexpected(error::unsupported_operation);
  }
  if (f.width == 0 || count == 0) {
    return reloco::unexpected(error::bad_message);
  }
  f.count = static_cast<std::uint8_t>(count);
  f.progressive = marker == 0xC2;
  for (std::size_t i = 0; i < count; ++i) {
    const span<const std::byte> from = data.subspan(6 + i * 3, 3);
    component &c = f.components[i];
    c.id = std::to_integer<std::uint8_t>(from[0]);
    c.h = static_cast<std::uint8_t>(value(from[1]) >> 4U);
    c.v = static_cast<std::uint8_t>(value(from[1]) & 15U);
    c.quantizer = std::to_integer<std::uint8_t>(from[2]);
    if (c.h == 0 || c.h > 4 || c.v == 0 || c.v > 4 || c.quantizer > 3) {
      return reloco::unexpected(error::bad_message);
    }
    if (count == 1) { // there is nothing that it could have more or less of
      c.h = c.v = 1;
    }
    f.h = std::max(f.h, c.h);
    f.v = std::max(f.v, c.v);
  }
  f.groups_across = parts(f.width, 8U * f.h);
  f.groups_down = parts(f.height, 8U * f.v);
  for (std::size_t i = 0; i < count; ++i) {
    component &c = f.components[i];
    c.across = f.groups_across * c.h;
    c.down = f.groups_down * c.v;
    c.used_across = parts(parts(f.width * c.h, f.h), 8);
    c.used_down = parts(parts(f.height * c.v, f.v), 8);
  }
  return {};
}

/** @brief The sum of what @p of says for each component. */
template <typename Of> [[nodiscard]] std::size_t sum_of(const frame &f, const Of &of) noexcept {
  std::size_t sum = 0;
  for (std::size_t i = 0; i < f.count; ++i) {
    sum = yuv::times_plus(sum, 1, of(f.components[i]));
  }
  return sum;
}
/** @brief The bytes of the samples of a row of groups. */
[[nodiscard]] inline std::size_t samples_size(const frame &f) noexcept {
  return sum_of(f, [](const component &c) noexcept { return times(c.across, std::size_t{64} * c.v); });
}
/** @brief The bytes of all values, if they are needed. */
[[nodiscard]] inline std::size_t values_size(const frame &f) noexcept {
  return !f.stored ? 0 : sum_of(f, [](const component &c) noexcept { return times(times(c.across, c.down), 128); });
}

[[nodiscard]] RELOCO_NOINLINE inline bool make_code(span<const std::byte> counts, span<const std::byte> symbols,
                                                    code_table &to) noexcept {
  to = {};
  std::uint32_t code = 0;
  std::size_t at = 0;
  for (unsigned n = 1; n <= 16; ++n) {
    const unsigned count = value(counts[n - 1]);
    code <<= 1U;
    if (code + count > (1U << n)) {
      return false;
    }
    to.offset[n] = static_cast<std::uint16_t>((at - code) & 0xFFFFU);
    for (unsigned i = 0; i < count; ++i, ++code, ++at) {
      to.symbols[at] = std::to_integer<std::uint8_t>(symbols[at]);
      if (n <= 8) {
        const span<std::uint16_t> same = to.fast.as_span().subspan(code << (8U - n), std::size_t{1} << (8U - n));
        std::fill(same.begin(), same.end(), static_cast<std::uint16_t>(n << 8U | to.symbols[at]));
      }
    }
    to.end[n] = code << (16U - n);
  }
  to.there = true;
  return true;
}
[[nodiscard]] RELOCO_NOINLINE inline bool read_codes(span<const std::byte> data, read_tables &t) noexcept {
  while (!data.empty()) {
    if (data.size() < 17) {
      return false;
    }
    const unsigned which = value(data[0]);
    std::size_t count = 0;
    for (const std::byte b : data.subspan(1, 16)) {
      count += value(b);
    }
    if (which > 0x1F || (which & 15U) > 3 || count > 256 || count > data.size() - 17 ||
        !make_code(data.subspan(1, 16), data.subspan(17, count), (which >> 4U != 0 ? t.ac : t.dc)[which & 3U])) {
      return false;
    }
    data = data.subspan(17 + count);
  }
  return true;
}
[[nodiscard]] RELOCO_NOINLINE inline bool read_quantizers(span<const std::byte> data, read_tables &t) noexcept {
  while (!data.empty()) {
    const unsigned which = value(data[0]);
    const std::size_t each = (which >> 4U) + std::size_t{1};
    if (each > 2 || (which & 15U) > 3 || data.size() < 1 + 64 * each) {
      return false;
    }
    for (std::size_t i = 0; i < 64; ++i) {
      const unsigned v = each == 1 ? value(data[1 + i]) : load16(data.subspan(1 + i * 2));
      t.quantizers[which & 3U][i] = static_cast<std::uint16_t>(v);
    }
    t.has_quantizer[which & 3U] = true;
    data = data.subspan(1 + 64 * each);
  }
  return true;
}

/** @brief Reads the samples of 16 pixels at most of a row, from the pixel @p x on. */
inline void gather(span<const std::byte> row, unsigned h, unsigned most, std::size_t x,
                   span<std::uint8_t> to) noexcept {
  RELOCO_ASSERT(!to.empty() && (x + to.size() - 1) * h / most < row.size(), "jpeg: fewer samples than asked for");
  RELOCO_UNSAFE("the sample of the last pixel is there: asserted above") {
    if (h == most) {
      for (std::size_t i = 0; i < to.size(); ++i) {
        to.unchecked_at(i) = std::to_integer<std::uint8_t>(row.unchecked_at(x + i));
      }
    } else if (h * 2 == most) {
      for (std::size_t i = 0; i < to.size(); ++i) {
        to.unchecked_at(i) = std::to_integer<std::uint8_t>(row.unchecked_at((x + i) / 2));
      }
    } else {
      for (std::size_t i = 0; i < to.size(); ++i) {
        to.unchecked_at(i) = std::to_integer<std::uint8_t>(row.unchecked_at((x + i) * h / most));
      }
    }
  }
}

enum class color_kind : std::uint8_t { gray, ycc, rgb, cmyk, inverted_cmyk, inverted_ycck };
[[nodiscard]] inline color_kind kind_of(const frame &f) noexcept {
  if (f.count == 1) {
    return color_kind::gray;
  }
  if (f.count == 4) { // Adobe's programs write how much light is left, not how much ink there is
    return f.transform == 0xFF ? color_kind::cmyk
           : f.transform == 2  ? color_kind::inverted_ycck
                               : color_kind::inverted_cmyk;
  }
  const bool named = f.components[0].id == 'R' && f.components[1].id == 'G' && f.components[2].id == 'B';
  return !f.jfif && (f.transform == 0 || (f.transform == 0xFF && named)) ? color_kind::rgb : color_kind::ycc;
}

struct reader {
  static constexpr std::size_t step = pixels::block;
  using samples = array<array<std::uint8_t, step>, 4>;

  RELOCO_NOINLINE static void mix(color_kind kind, const samples &s, span<color> to) noexcept {
    constexpr yuv::factors k = yuv::factors_of(yuv_matrix::bt601, yuv_range::full);
    for (std::size_t i = 0; i < to.size() && i < step; ++i) {
      const std::uint8_t a = s[0][i];
      const std::uint8_t b = s[1][i];
      const std::uint8_t c = s[2][i];
      color out{a, b, c, 255};
      if (kind == color_kind::gray) {
        out = {a, a, a, 255};
      } else if (kind == color_kind::ycc || kind == color_kind::inverted_ycck) {
        const std::int32_t luma = a * 65536 + 32768;
        const std::int32_t cb = b - 128;
        const std::int32_t cr = c - 128;
        out = {yuv::limit((luma + cr * k.rv) / 65536), yuv::limit((luma - cb * k.gu - cr * k.gv) / 65536),
               yuv::limit((luma + cb * k.bu) / 65536), 255};
      }
      if (kind >= color_kind::cmyk) {
        const bool ink = kind == color_kind::cmyk;
        const unsigned light = ink ? 255U - s[3][i] : s[3][i];
        const auto part = [ink, light](std::uint8_t v) noexcept {
          return static_cast<std::uint8_t>(((ink ? 255U - v : v) * light + 127U) / 255U);
        };
        out = {part(out.r), part(out.g), part(out.b), 255};
      }
      RELOCO_UNSAFE("compared with the size") { to.unchecked_at(i) = out; }
    }
  }
  /** @brief Makes the pixels of one row, which is the row @p y of its groups. */
  RELOCO_NOINLINE static void put_row(read_tables &t, const frame &f, span<const std::byte> all, std::uint32_t y,
                                      picture_format to, span<std::byte> out) noexcept {
    array<span<const std::byte>, 4> rows{};
    std::size_t at = 0;
    for (std::size_t i = 0; i < f.count; ++i) {
      const component &c = f.components[i];
      const std::size_t stride = std::size_t{c.across} * 8;
      rows[i] = all.subspan(at).nth_chunk(y * c.v / f.v, stride);
      at += stride * 8 * c.v;
    }
    const color_kind kind = kind_of(f);
    const std::size_t pixel = bytes_per_pixel(to);
    for (std::size_t x = 0; x < f.width; x += step) {
      const std::size_t n = std::min<std::size_t>(step, f.width - x);
      for (std::size_t i = 0; i < f.count; ++i) {
        gather(rows[i], f.components[i].h, f.h, x, t.samples[i].as_span().first(n));
      }
      mix(kind, t.samples, t.colors.as_span().first(n));
      store_pixels(t.colors.as_span().first(n), out.subspan(x * pixel, n * pixel), to);
    }
  }
  /** @brief Makes the pixels of a row of groups, whose samples are there. */
  static void put_group_row(read_tables &t, const frame &f, span<const std::byte> all, std::uint32_t group,
                            picture_format to, span<std::byte> out) noexcept {
    const std::uint32_t rows = 8U * f.v;
    const std::size_t size = f.width * bytes_per_pixel(to);
    for (std::uint32_t y = 0; y < rows && std::uint64_t{group} * rows + y < f.height; ++y) {
      put_row(t, f, all, y, to, out.nth_chunk(std::size_t{group} * rows + y, size));
    }
  }

  /** @brief Goes on after a restart marker, which has to be the next thing. */
  [[nodiscard]] static bool restart(bit_source &in, unsigned number) noexcept {
    in.drop();
    std::size_t at = in.at;
    while (at < in.from.size() && in.from[at] == std::byte{0xFF}) {
      ++at;
    }
    if (at == in.at || at == in.from.size() || value(in.from[at]) != 0xD0U + number % 8U) {
      return false;
    }
    in.at = at + 1;
    return true;
  }

  /** @brief A block of a progressive file, or one that is kept for later. */
  [[nodiscard]] static bool update(bit_source &in, read_tables &t, const frame &f, const scan &s, std::size_t which,
                                   std::uint32_t &skip) noexcept {
    const component &c = f.components[which];
    if (!f.progressive) {
      return read_block(in, t.dc[c.dc], t.ac[c.ac], t.before[which], t.values);
    }
    if (s.first != 0) {
      return s.high == 0 ? read_first(in, t.ac[c.ac], s, skip, t.values) : read_more(in, t.ac[c.ac], s, skip, t.values);
    }
    if (s.high != 0) {
      if (in.take(1) != 0) {
        t.values[0] = narrow(t.values[0] | std::int32_t{1} << s.low);
      }
      return true;
    }
    const unsigned size = in.symbol(t.dc[c.dc]);
    if (size > 15) {
      return false;
    }
    t.before[which] = narrow(t.before[which] + signed_bits(in, size));
    t.values[0] = narrow(t.before[which] * (std::int32_t{1} << s.low));
    return true;
  }

  /** @brief Reads the values of a scan into the memory for all of them. */
  [[nodiscard]] RELOCO_NOINLINE static bool store_scan(bit_source &in, read_tables &t, const frame &f, const scan &s,
                                                       unsigned interval, span<std::byte> all) noexcept {
    const bool alone = s.count == 1;
    const component &only = f.components[s.components[0] % 4U];
    const std::uint32_t across = alone ? only.used_across : f.groups_across;
    const std::uint32_t down = alone ? only.used_down : f.groups_down;
    std::uint32_t skip = 0;
    unsigned left = interval;
    unsigned number = 0;
    for (std::uint32_t y = 0; y < down; ++y) {
      for (std::uint32_t x = 0; x < across; ++x) {
        if (interval != 0 && left-- == 0) {
          if (!restart(in, number++)) {
            return false;
          }
          t.before = {};
          skip = 0;
          left = interval - 1;
        }
        for (std::size_t i = 0; i < s.count; ++i) {
          const std::size_t which = s.components[i] % 4U;
          const component &c = f.components[which];
          const std::size_t first = sum_before(f, which);
          for (unsigned n = 0; n < (alone ? 1U : unsigned{c.h} * c.v); ++n) {
            const std::size_t column = alone ? x : std::size_t{x} * c.h + n % c.h;
            const std::size_t row = alone ? y : std::size_t{y} * c.v + n / c.h;
            const span<std::byte> place =
                all.subspan(first).skip_chunks(row, std::size_t{c.across} * 128).nth_chunk(column, 128);
            t.values.as_span().as_writable_bytes().copy_from(place);
            if (!update(in, t, f, s, which, skip)) {
              return false;
            }
            place.copy_from(t.values.as_span().as_bytes());
          }
        }
        if (in.overrun()) {
          return false;
        }
      }
    }
    return true;
  }
  [[nodiscard]] static std::size_t sum_before(const frame &f, std::size_t which) noexcept {
    std::size_t sum = 0;
    for (std::size_t i = 0; i < which; ++i) {
      sum += std::size_t{f.components[i].across} * f.components[i].down * 128;
    }
    return sum;
  }

  /** @brief Reads the only scan of a file, and makes its pixels on the way. */
  [[nodiscard]] RELOCO_NOINLINE static bool read_all(bit_source &in, read_tables &t, const frame &f, unsigned interval,
                                                     span<std::byte> samples, picture_format to,
                                                     span<std::byte> out) noexcept {
    unsigned left = interval;
    unsigned number = 0;
    for (std::uint32_t y = 0; y < f.groups_down; ++y) {
      for (std::uint32_t x = 0; x < f.groups_across; ++x) {
        if (interval != 0 && left-- == 0) {
          if (!restart(in, number++)) {
            return false;
          }
          t.before = {};
          left = interval - 1;
        }
        if (!read_group(in, t, f, x, samples) || in.overrun()) {
          return false;
        }
      }
      put_group_row(t, f, samples, y, to, out);
    }
    return true;
  }
  [[nodiscard]] static bool read_group(bit_source &in, read_tables &t, const frame &f, std::uint32_t x,
                                       span<std::byte> samples) noexcept {
    std::size_t first = 0;
    for (std::size_t i = 0; i < f.count; ++i) {
      const component &c = f.components[i];
      const std::size_t stride = std::size_t{c.across} * 8;
      for (unsigned n = 0; n < unsigned{c.h} * c.v; ++n) {
        if (!read_block(in, t.dc[c.dc], t.ac[c.ac], t.before[i], t.values)) {
          return false;
        }
        const span<std::byte> to = samples.subspan(first).skip_chunks(n / c.h, stride * 8);
        const std::size_t column = std::size_t{x} * c.h + n % c.h;
        make_samples(t.values, t.quantizers[c.quantizer], t.scratch, to.skip_chunks(column, 8), stride);
      }
      first += stride * 8 * c.v;
    }
    return true;
  }
  /** @brief Makes the pixels from the values of the whole picture. */
  RELOCO_NOINLINE static void show_all(read_tables &t, const frame &f, span<const std::byte> all,
                                       span<std::byte> samples, picture_format to, span<std::byte> out) noexcept {
    for (std::uint32_t y = 0; y < f.groups_down; ++y) {
      std::size_t first = 0;
      std::size_t from = 0;
      for (std::size_t i = 0; i < f.count; ++i) {
        const component &c = f.components[i];
        const std::size_t stride = std::size_t{c.across} * 8;
        for (std::size_t n = 0; n < std::size_t{c.across} * c.v; ++n) {
          t.values.as_span().as_writable_bytes().copy_from(
              all.subspan(from).skip_chunks(std::size_t{y} * c.v, std::size_t{c.across} * 128).nth_chunk(n, 128));
          make_samples(t.values, t.quantizers[c.quantizer], t.scratch,
                       samples.subspan(first).skip_chunks(n / c.across, stride * 8).subspan(n % c.across * 8), stride);
        }
        first += stride * 8 * c.v;
        from += std::size_t{c.across} * c.down * 128;
      }
      put_group_row(t, f, samples, y, to, out);
    }
  }

  /** @brief What a scan has; its codes go to the components of @p f. */
  [[nodiscard]] RELOCO_NOINLINE static bool take_scan(span<const std::byte> data, const read_tables &t, frame &f,
                                                      scan &s) noexcept {
    s = {};
    if (data.empty() || f.count == 0) {
      return false;
    }
    const std::size_t count = value(data[0]);
    if (count == 0 || count > f.count || data.size() != 4 + 2 * count) {
      return false;
    }
    s.count = static_cast<std::uint8_t>(count);
    const span<const std::byte> rest = data.subspan(1 + 2 * count);
    if (f.progressive) {
      s.first = std::to_integer<std::uint8_t>(rest[0]);
      s.last = std::to_integer<std::uint8_t>(rest[1]);
      s.high = static_cast<std::uint8_t>(value(rest[2]) >> 4U);
      s.low = static_cast<std::uint8_t>(value(rest[2]) & 15U);
      if (s.last > 63 || s.first > s.last || s.low > 13 || (s.first == 0 && s.last != 0) ||
          (s.first != 0 && count != 1) || (s.high != 0 && s.high != s.low + 1)) {
        return false;
      }
    }
    unsigned blocks = 0;
    std::size_t next = 0; // they come in the order of the frame
    for (std::size_t i = 0; i < count; ++i) {
      const unsigned codes = value(data[2 + 2 * i]);
      while (next < f.count && std::byte{f.components[next].id} != data[1 + 2 * i]) {
        ++next;
      }
      if (next == f.count || codes >> 4U > 3 || (codes & 15U) > 3) {
        return false;
      }
      component &c = f.components[next];
      c.dc = static_cast<std::uint8_t>(codes >> 4U);
      c.ac = static_cast<std::uint8_t>(codes & 15U);
      blocks += unsigned{c.h} * c.v;
      if ((s.first == 0 && s.high == 0 && !t.dc[c.dc].there) || (s.last != 0 && !t.ac[c.ac].there)) {
        return false;
      }
      s.components[i] = static_cast<std::uint8_t>(next++);
    }
    return count == 1 || blocks <= 10;
  }
};

} // namespace detail::jpeg

RELOCO_API result<jpeg_reader> jpeg_reader::open(span<const std::byte> file) noexcept {
  using namespace detail::jpeg;
  if (file.size() < 2 || load16(file) != 0xFFD8) {
    return reloco::unexpected(error::bad_message);
  }
  jpeg_reader r(file);
  frame &f = r.frame_;
  for (std::size_t at = 2;;) {
    const auto s = next_segment(file, at);
    if (!s) {
      return reloco::unexpected(s.error());
    }
    at = s->end;
    const span<const std::byte> data = s->data;
    const auto begins = [data](string_view with) noexcept {
      return data.size() >= with.size() && string_view::from_bytes(data.first(with.size())) == with;
    };
    if (s->marker >= 0xC0 && s->marker <= 0xCF && s->marker != 0xC4 && s->marker != 0xC8 && s->marker != 0xCC) {
      if (const auto e = read_frame(s->marker, data, f); !e) {
        return reloco::unexpected(e.error());
      }
    } else if (s->marker == 0xE0 && begins(string_view("JFIF", 5))) {
      f.jfif = true;
    } else if (s->marker == 0xE1 && begins(string_view("Exif\0", 6))) {
      f.orientation = orientation_in(data.subspan(6));
    } else if (s->marker == 0xEE && begins("Adobe") && data.size() >= 12) {
      f.transform = std::to_integer<std::uint8_t>(data[11]);
    } else if (s->marker == 0xDA) {
      if (f.count == 0 || data.empty()) {
        break;
      }
      f.stored = f.progressive || data[0] != std::byte{f.count};
      return r;
    } else if (s->marker == 0xD8 || s->marker == 0xD9) {
      break;
    }
  }
  return reloco::unexpected(error::bad_message);
}

RELOCO_API std::size_t jpeg_reader::room(picture_format f) const noexcept {
  using namespace detail::jpeg;
  const std::size_t made = picture_size(frame_.width, frame_.height, f);
  return detail::yuv::times_plus(detail::yuv::times_plus(made, 1, samples_size(frame_)), 1, values_size(frame_));
}

RELOCO_API result<picture> jpeg_reader::read(picture_format format, span<std::byte> memory,
                                             jpeg_read_workspace &work) const noexcept {
  using namespace detail::jpeg;
  constexpr unsigned most_scans = 1000; // of a few bytes each, they could keep a reader busy for hours
  const std::size_t needed = room(format);
  if (needed == std::numeric_limits<std::size_t>::max() || needed > memory.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  read_tables &t = work.tables_;
  frame &f = work.frame_;
  f = frame_;
  t.has_quantizer = {};
  for (std::size_t i = 0; i < 4; ++i) {
    t.dc[i].there = t.ac[i].there = false;
  }
  const auto [out, rest] = memory.split_at(picture_size(f.width, f.height, format));
  const auto [all, more] = rest.split_at(values_size(f));
  const span<std::byte> samples = more.first(samples_size(f));
  std::fill(all.begin(), all.end(), std::byte{0});

  scan s;
  unsigned interval = 0;
  unsigned scans = 0;
  array<bool, 4> seen{};
  for (std::size_t at = 2;;) {
    const auto part = next_segment(file_, at);
    const bool ends = !part || part->marker == 0xD9;
    if (ends && scans != 0) { // some writers leave the end marker out
      break;
    }
    if (ends) {
      return reloco::unexpected(error::bad_message);
    }
    at = part->end;
    const span<const std::byte> data = part->data;
    bool good = true;
    if (part->marker == 0xC4) {
      good = read_codes(data, t);
    } else if (part->marker == 0xDB) {
      good = read_quantizers(data, t);
    } else if (part->marker == 0xDD) {
      good = data.size() == 2;
      interval = good ? load16(data) : 0;
    } else if (part->marker == 0xDA) {
      good = ++scans <= most_scans && reader::take_scan(data, t, f, s);
      for (std::size_t i = 0; good && i < s.count; ++i) {
        const std::size_t which = s.components[i] % 4U;
        seen[which] = true;
        good = t.has_quantizer[f.components[which].quantizer];
      }
      if (good) {
        t.before = {};
        bit_source in(file_.subspan(at));
        good = f.stored ? reader::store_scan(in, t, f, s, interval, all)
                        : reader::read_all(in, t, f, interval, samples, format, out);
        at += in.at;
        if (good && !f.stored) {
          break;
        }
      }
    }
    if (!good) {
      return reloco::unexpected(error::bad_message);
    }
  }
  if (f.stored) {
    for (std::size_t i = 0; i < f.count; ++i) {
      if (!seen[i]) {
        return reloco::unexpected(error::bad_message);
      }
    }
    reader::show_all(t, f, all, samples, format, out);
  }
  picture p;
  p.pixels = out;
  p.width = f.width;
  p.height = f.height;
  p.format = format;
  return p;
}

namespace detail::jpeg {

// The codes and quantizers that the standard proposes, and nearly all writers use (annex K).

struct proposed_code {
  array<std::uint8_t, 16> counts{};
  std::uint8_t size{0};
  array<std::uint8_t, 162> symbols{};
};
inline constexpr proposed_code luma_dc{
    {{0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0}}, 12, {{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}}};
inline constexpr proposed_code chroma_dc{
    {{0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0}}, 12, {{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}}};
inline constexpr proposed_code luma_ac{
    {{0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D}},
    162,
    {{0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71,
      0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72,
      0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37,
      0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
      0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83,
      0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3,
      0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3,
      0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
      0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA}}};
inline constexpr proposed_code chroma_ac{
    {{0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77}},
    162,
    {{0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22,
      0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1,
      0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x35, 0x36,
      0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
      0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A,
      0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A,
      0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA,
      0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
      0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA}}};

/** @brief By symbol: its code, and the length of that above. */
using code_words = array<std::uint32_t, 256>;
[[nodiscard]] constexpr code_words words_of(const proposed_code &from) noexcept {
  code_words to{};
  std::uint32_t code = 0;
  std::size_t at = 0;
  for (std::uint32_t n = 0; n < 16; ++n) {
    for (unsigned i = 0; i < from.counts[n]; ++i) {
      to[from.symbols[at++]] = (n + 1U) << 16U | code++;
    }
    code <<= 1U;
  }
  return to;
}
inline constexpr array<code_words, 2> dc_words{{words_of(luma_dc), words_of(chroma_dc)}};
inline constexpr array<code_words, 2> ac_words{{words_of(luma_ac), words_of(chroma_ac)}};

inline constexpr array<array<std::uint8_t, 64>, 2> proposed_quantizers{
    {{{16, 11,  10,  16, 24, 40, 51, 61, 12,  12,  14,  19,  26, 58, 60, 55,  14,  13,  16,  24, 40, 57,
       69, 56,  14,  17, 22, 29, 51, 87, 80,  62,  18,  22,  37, 56, 68, 109, 103, 77,  24,  35, 55, 64,
       81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98,  112, 100, 103, 99}},
     {{17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99,
       99, 99, 47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
       99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99}}}};
/** @brief What the value @p i, by its place in a block, is divided by. */
[[nodiscard]] inline std::uint32_t quantizer_of(std::size_t which, std::size_t i, unsigned quality) noexcept {
  const std::uint32_t scale = quality < 50 ? 5000U / quality : 200U - 2U * quality;
  return std::min(std::max((proposed_quantizers[which % 2][i % 64] * scale + 50U) / 100U, 1U), 255U);
}

/** @brief The file as it grows. What does not fit is dropped, and noted. */
struct RELOCO_POINTER file_sink {
  span<std::byte> out;
  std::size_t size{0};
  std::uint64_t bits{0};
  unsigned count{0};
  bool full{false};

  explicit file_sink(span<std::byte> o RELOCO_LIFETIMEBOUND) noexcept : out(o) {}

  void byte(unsigned v) noexcept {
    if (size == out.size()) {
      full = true;
      return;
    }
    RELOCO_UNSAFE("compared with the size") { out.unchecked_at(size) = static_cast<std::byte>(v & 0xFFU); }
    ++size;
  }
  void two(unsigned v) noexcept {
    byte(v >> 8U);
    byte(v);
  }
  /** @brief The low @p n bits of @p v, which has no others; at most 27. */
  void put(std::uint32_t v, unsigned n) noexcept {
    bits = bits << n | v;
    count += n;
    while (count >= 8U) {
      count -= 8U;
      const auto b = static_cast<unsigned>(bits >> count & 0xFFU);
      byte(b);
      if (b == 0xFF) {
        byte(0);
      }
    }
  }
  /** @brief @p v, after so many zeros. */
  void number(const code_words &words, unsigned zeros, std::int32_t v) noexcept {
    const auto magnitude = static_cast<std::uint32_t>(v < 0 ? -v : v);
    const unsigned n = magnitude == 0 ? 0 : 32U - leading_zeros(magnitude);
    const std::uint32_t word = words[(zeros << 4U | n) & 0xFFU];
    const std::uint32_t low = static_cast<std::uint32_t>(v < 0 ? v - 1 : v) & ((1U << n) - 1U);
    put((word & 0xFFFFU) << n | low, (word >> 16U) + n);
  }
};

RELOCO_NOINLINE inline void put_block(file_sink &to, const block &values, std::size_t which,
                                      std::int32_t &before) noexcept {
  const code_words &dc = dc_words[which % 2];
  const code_words &ac = ac_words[which % 2];
  to.number(dc, 0, values[0] - before);
  before = values[0];
  unsigned zeros = 0;
  for (std::size_t k = 1; k < 64; ++k) {
    const std::int32_t v = values[zigzag[k] % 64U];
    if (v == 0) {
      ++zeros;
      continue;
    }
    for (; zeros > 15; zeros -= 16) {
      to.put(ac[0xF0] & 0xFFFFU, ac[0xF0] >> 16U);
    }
    to.number(ac, zeros, v);
    zeros = 0;
  }
  if (zeros != 0) {
    to.put(ac[0] & 0xFFFFU, ac[0] >> 16U);
  }
}

/** @brief From samples, 128 less than they are, to the values that are written. */
RELOCO_NOINLINE inline void transform(block &b, const array<std::uint32_t, 64> &reciprocals,
                                      array<std::uint32_t, 64> &work) noexcept {
  for (std::size_t i = 0; i < 64; ++i) {
    work[i] = static_cast<std::uint32_t>(std::int32_t{b[i]});
  }
  for (std::size_t y = 0; y < 8; ++y) {
    forward<1, true>(work, y * 8);
  }
  for (std::size_t x = 0; x < 8; ++x) {
    forward<8, false>(work, x);
  }
  for (std::size_t i = 0; i < 64; ++i) {
    const bool negative = work[i] >= 0x80000000U;
    const std::uint32_t size = negative ? minus(work[i]) : work[i];
    const std::uint32_t half = static_cast<std::uint32_t>((std::uint64_t{1} << 31U) / reciprocals[i]);
    const auto v = static_cast<std::int32_t>(std::min<std::uint64_t>(
        (std::uint64_t{size} + half) * reciprocals[i] >> 32U, i == 0 ? 1024U : 1023U)); // more has no code
    b[i] = narrow(negative ? -v : v);
  }
}

/** @brief Up to 16 rows and columns of a picture, those outside of it like the last ones: their brightness, and the
 * sums of their colours. */
struct RELOCO_POINTER writer {
  const picture &from;
  unsigned h; // blocks of brightness for one of colour
  unsigned v;
  bool gray;

  RELOCO_NOINLINE void take_row(write_tables &t, std::uint32_t x0, std::uint32_t y0, unsigned y) const noexcept {
    constexpr yuv::factors k = yuv::factors_of(yuv_matrix::bt601, yuv_range::full);
    array<color, 16> some{};
    const std::size_t n = std::min<std::size_t>(std::size_t{8} * h, from.width - x0);
    load_pixels(from.row(std::min(y0 + y, from.height - 1)).subspan(x0 * bytes_per_pixel(from.format)), from.format,
                some.as_span().first(n));
    const auto fixed = [](std::int32_t whole) noexcept { return (whole + 1024 * 65536 + 32768) / 65536 - 1024; };
    const auto parts = static_cast<std::int32_t>(h * v);
    for (std::size_t x = 0; x < std::size_t{8} * h; x += h) {
      std::int32_t r = 0;
      std::int32_t g = 0;
      std::int32_t b = 0;
      for (std::size_t i = x; i < x + h; ++i) {
        const color &c = some[std::min(i, n - 1)];
        t.luma[(y / 8 * h + i / 8) % 4][(y % 8 * 8 + i % 8) % 64] =
            narrow(gray ? c.r - 128 : (c.r * k.yr + c.g * k.yg + c.b * k.yb + 32768) / 65536 - 128);
        r += c.r;
        g += c.g;
        b += c.b;
      }
      if (!gray) {
        // Each row adds its share, 8 times too large, so that the sum of them all is rounded only once.
        const std::size_t at = (y / v * 8 + x / h) % 64;
        const auto share = [&](std::int32_t red, std::int32_t blue) noexcept {
          return fixed((r * red - g * (red + blue) + b * blue) / parts * 8);
        };
        t.chroma[0][at] = narrow((y % v == 0 ? 0 : t.chroma[0][at]) + share(k.ur, k.ub));
        t.chroma[1][at] = narrow((y % v == 0 ? 0 : t.chroma[1][at]) + share(k.vr, k.vb));
      }
    }
  }
  void take(write_tables &t, std::uint32_t x0, std::uint32_t y0) const noexcept {
    for (unsigned y = 0; y < 8U * v; ++y) {
      take_row(t, x0, y0, y);
    }
    for (block &b : t.chroma) {
      for (std::int16_t &s : b) {
        s = narrow(std::min((s + 1024 + 4) / 8 - 128, 127));
      }
    }
  }
};

RELOCO_NOINLINE inline void put_codes(file_sink &to, unsigned which, const proposed_code &code) noexcept {
  to.byte(which);
  for (const std::uint8_t n : code.counts) {
    to.byte(n);
  }
  for (std::size_t i = 0; i < code.size; ++i) {
    to.byte(code.symbols[i]);
  }
}
RELOCO_NOINLINE inline void put_headers(file_sink &to, const writer &w, unsigned quality) noexcept {
  constexpr array<std::uint8_t, 20> begin{
      {0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0}};
  for (const std::uint8_t b : begin) {
    to.byte(b);
  }
  const unsigned kinds = w.gray ? 1 : 2;
  const unsigned count = w.gray ? 1 : 3;
  to.two(0xFFDB);
  to.two(2 + 65 * kinds);
  for (unsigned i = 0; i < kinds; ++i) {
    to.byte(i);
    for (const std::uint8_t at : zigzag) {
      to.byte(quantizer_of(i, at, quality));
    }
  }
  to.two(0xFFC0);
  to.two(8 + 3 * count);
  to.byte(8);
  to.two(w.from.height);
  to.two(w.from.width);
  to.byte(count);
  for (unsigned i = 0; i < count; ++i) {
    to.byte(i + 1);
    to.byte(i == 0 ? w.h << 4U | w.v : 0x11);
    to.byte(i == 0 ? 0 : 1);
  }
  to.two(0xFFC4);
  to.two(2 + (17 + 12 + 17 + 162) * kinds);
  put_codes(to, 0x00, luma_dc);
  put_codes(to, 0x10, luma_ac);
  if (!w.gray) {
    put_codes(to, 0x01, chroma_dc);
    put_codes(to, 0x11, chroma_ac);
  }
  to.two(0xFFDA);
  to.two(6 + 2 * count);
  to.byte(count);
  for (unsigned i = 0; i < count; ++i) {
    to.byte(i + 1);
    to.byte(i == 0 ? 0 : 0x11);
  }
  to.byte(0);
  to.byte(63);
  to.byte(0);
}

} // namespace detail::jpeg

RELOCO_API result<std::size_t> write_jpeg(const picture &p, span<std::byte> out, detail::jpeg::write_tables &work,
                                          jpeg_options how) noexcept {
  using namespace detail::jpeg;
  if (!p.is_valid() || p.width > 0xFFFF || p.height > 0xFFFF || how.quality == 0 || how.quality > 100) {
    return reloco::unexpected(error::invalid_argument);
  }
  const bool gray = is_gray(p.format);
  const writer w{p, gray || how.colors == jpeg_colors::all ? 1U : 2U,
                 gray || how.colors != jpeg_colors::quarter ? 1U : 2U, gray};
  for (std::size_t which = 0; which < 2; ++which) {
    for (std::size_t i = 0; i < 64; ++i) {
      // Rounded up, which makes the products exact for all that comes; the transform is 8 times too large.
      const std::uint32_t by = quantizer_of(which, i, how.quality) * 8U;
      work.reciprocals[which][i] = static_cast<std::uint32_t>(((std::uint64_t{1} << 32U) + by - 1U) / by);
    }
  }
  file_sink to(out);
  put_headers(to, w, how.quality);
  array<std::int32_t, 3> before{};
  for (std::uint32_t y = 0; y < p.height && !to.full; y += 8U * w.v) {
    for (std::uint32_t x = 0; x < p.width; x += 8U * w.h) {
      w.take(work, x, y);
      for (std::size_t i = 0; i < std::size_t{w.h} * w.v; ++i) {
        transform(work.luma[i], work.reciprocals[0], work.scratch);
        put_block(to, work.luma[i], 0, before[0]);
      }
      for (std::size_t i = 0; i < (gray ? 0U : 2U); ++i) {
        transform(work.chroma[i], work.reciprocals[1], work.scratch);
        put_block(to, work.chroma[i], 1, before[i + 1]);
      }
    }
  }
  if (to.count != 0) {
    to.put((1U << (8U - to.count)) - 1U, 8U - to.count);
  }
  to.two(0xFFD9);
  if (to.full) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  return to.size;
}
