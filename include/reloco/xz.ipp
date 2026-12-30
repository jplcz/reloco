// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file xz.ipp
 * @brief Out-of-line bodies for `xz.hpp`. Included from there inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail::lzma {

[[nodiscard]] constexpr std::uint32_t load32(span<const std::byte> from, std::size_t at) noexcept {
  return std::to_integer<std::uint32_t>(from[at]) | std::to_integer<std::uint32_t>(from[at + 1]) << 8U |
         std::to_integer<std::uint32_t>(from[at + 2]) << 16U | std::to_integer<std::uint32_t>(from[at + 3]) << 24U;
}
constexpr void store32(span<std::byte> to, std::size_t at, std::uint32_t v) noexcept {
  for (std::size_t i = 0; i < 4; ++i) {
    to[at + i] = static_cast<std::byte>(v >> (8 * i) & 0xFFU);
  }
}
[[nodiscard]] constexpr std::uint32_t swapped(std::uint32_t v) noexcept {
  return v >> 24U | (v >> 8U & 0xFF00U) | (v << 8U & 0xFF0000U) | v << 24U;
}

/** @brief The range decoder. Past the end of its input it reads zeros, and remembers that. */
class RELOCO_POINTER range_decoder {
public:
  explicit range_decoder(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : in_(in) {
    good_ = in.size() >= 5 && in[0] == std::byte{0};
    for (at_ = 1; at_ < 5; ++at_) {
      code_ = code_ << 8U | (good_ ? std::to_integer<std::uint32_t>(in[at_]) : 0U);
    }
  }
  [[nodiscard]] bool good() const noexcept { return good_; }
  [[nodiscard]] std::size_t position() const noexcept { return at_; }
  /** @brief Whether the data can end here. */
  [[nodiscard]] bool finish() noexcept {
    normalize();
    return good_ && code_ == 0;
  }

  RELOCO_ALWAYS_INLINE unsigned bit(std::uint16_t &p) noexcept {
    normalize();
    const std::uint32_t bound = (range_ >> 11U) * p;
    if (code_ < bound) {
      range_ = bound;
      p = static_cast<std::uint16_t>(p + ((2048U - p) >> 5U));
      return 0;
    }
    range_ -= bound;
    code_ -= bound;
    p = static_cast<std::uint16_t>(p - (p >> 5U));
    return 1;
  }
  /** @brief @p count bits that are all as likely. */
  std::uint32_t direct(unsigned count) noexcept {
    std::uint32_t v = 0;
    for (; count != 0; --count) {
      normalize();
      range_ >>= 1U;
      const std::uint32_t one = code_ >= range_ ? 1U : 0U;
      code_ -= one * range_;
      v = v << 1U | one;
    }
    return v;
  }
  /** @brief A number of @p bits bits, the highest first. */
  RELOCO_ALWAYS_INLINE unsigned tree(span<std::uint16_t> model, unsigned bits) noexcept {
    unsigned m = 1;
    for (unsigned i = 0; i < bits; ++i) {
      m = m << 1U | bit(model[m]);
    }
    return m - (1U << bits);
  }
  /** @brief The lowest first. */
  unsigned reverse_tree(span<std::uint16_t> model, unsigned bits) noexcept {
    unsigned m = 1;
    unsigned v = 0;
    for (unsigned i = 0; i < bits; ++i) {
      const unsigned b = bit(model[m]);
      m = m << 1U | b;
      v |= b << i;
    }
    return v;
  }

private:
  RELOCO_ALWAYS_INLINE void normalize() noexcept {
    if (range_ < 1U << 24U) {
      range_ <<= 8U;
      code_ <<= 8U;
      if (at_ < in_.size()) {
        code_ |= std::to_integer<std::uint32_t>(in_[at_]);
        ++at_;
      } else {
        good_ = false;
      }
    }
  }

  span<const std::byte> in_;
  std::size_t at_{0};
  std::uint32_t range_{0xFFFFFFFFU};
  std::uint32_t code_{0};
  bool good_{false};
};

/** @brief Decodes into one piece of memory, which is also the dictionary. */
class RELOCO_POINTER decoder {
public:
  enum class end : std::uint8_t { size, marker };

  decoder(span<std::byte> out RELOCO_LIFETIMEBOUND, lzma_workspace &work RELOCO_LIFETIMEBOUND) noexcept
      : out_(out), work_(work) {}

  [[nodiscard]] std::size_t produced() const noexcept { return at_; }
  /** @brief Matches reach no further back than from here. */
  void forget() noexcept { base_ = at_; }
  /** @brief How far back a match may reach at all. */
  void set_dictionary(std::uint32_t size) noexcept { dictionary_ = size; }
  [[nodiscard]] result<void> set_properties(std::byte b) noexcept {
    auto v = std::to_integer<unsigned>(b);
    if (v >= 9 * 5 * 5) {
      return reloco::unexpected(error::bad_message);
    }
    properties p;
    p.literal_context = static_cast<std::uint8_t>(v % 9);
    v /= 9;
    p.literal_position = static_cast<std::uint8_t>(v % 5);
    p.position = static_cast<std::uint8_t>(v / 5);
    if (p.literal_context + p.literal_position > 4) {
      return reloco::unexpected(error::unsupported_operation); // only possible in the old format, and never used
    }
    work_.properties_ = p;
    return {};
  }
  void reset() noexcept {
    constexpr std::uint16_t half = 1024;
    for (auto &row : work_.is_match_) {
      row.fill(half);
    }
    for (auto &row : work_.is_repeat0_long_) {
      row.fill(half);
    }
    for (auto &row : work_.slots_) {
      row.fill(half);
    }
    work_.is_repeat_.fill(half);
    work_.is_repeat0_.fill(half);
    work_.is_repeat1_.fill(half);
    work_.is_repeat2_.fill(half);
    work_.special_.fill(half);
    work_.align_.fill(half);
    reset(work_.match_length_);
    reset(work_.repeat_length_);
    const properties p = work_.properties_;
    for (std::uint16_t &m :
         work_.literals_.as_span().first(std::size_t{0x300} << (p.literal_context + p.literal_position))) {
      m = half;
    }
    work_.repeats_ = {};
    work_.state_ = 0;
  }
  [[nodiscard]] result<void> copy(span<const std::byte> bytes) noexcept {
    if (bytes.size() > out_.size() - at_) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    out_.subspan(at_, bytes.size()).copy_from(bytes);
    at_ += bytes.size();
    return {};
  }

  /** @brief Decodes up to the size @p limit of the whole output, or, if @p marked, up to the marker of the end. */
  [[nodiscard]] result<end> run(range_decoder &in, std::size_t limit, bool marked) noexcept {
    const properties p = work_.properties_;
    const std::size_t position_mask = (std::size_t{1} << p.position) - 1;
    while (at_ < limit || marked) {
      if (!in.good()) {
        return reloco::unexpected(error::bad_message);
      }
      const std::size_t position = (at_ - base_) & position_mask;
      const std::uint32_t state = work_.state_;
      if (in.bit(work_.is_match_[state][position]) == 0) {
        if (at_ == limit) {
          return reloco::unexpected(error::capacity_exceeded);
        }
        literal(in, p);
        continue;
      }
      std::size_t length = 0;
      if (in.bit(work_.is_repeat_[state]) != 0) {
        length = repeat(in, position);
      } else {
        length = 2 + read_length(in, work_.match_length_, position);
        work_.state_ = state < 7 ? 7 : 10;
        const std::uint32_t distance = read_distance(in, length);
        for (std::size_t i = 3; i != 0; --i) {
          work_.repeats_[i] = work_.repeats_[i - 1];
        }
        work_.repeats_[0] = distance;
        if (distance == 0xFFFFFFFFU) {
          return marked && in.finish() ? result<end>(end::marker) : reloco::unexpected(error::bad_message);
        }
      }
      const std::size_t distance = work_.repeats_[0];
      if (distance >= at_ - base_ || distance >= dictionary_) {
        return reloco::unexpected(error::bad_message);
      }
      if (length > limit - at_) {
        return reloco::unexpected(marked ? error::capacity_exceeded : error::bad_message);
      }
      for (; length != 0; --length, ++at_) {
        out_[at_] = out_[at_ - distance - 1];
      }
    }
    return end::size;
  }

private:
  static void reset(length_model &m) noexcept {
    constexpr std::uint16_t half = 1024;
    m.choice.fill(half);
    m.high.fill(half);
    for (std::size_t i = 0; i < 16; ++i) {
      m.low[i].fill(half);
      m.middle[i].fill(half);
    }
  }

  void literal(range_decoder &in, const properties &p) noexcept {
    const std::uint32_t state = work_.state_;
    const std::size_t here = at_ - base_;
    const unsigned before = here == 0 ? 0U : std::to_integer<unsigned>(out_[at_ - 1]);
    const std::size_t low = here & ((std::size_t{1} << p.literal_position) - 1);
    const std::size_t context = (low << p.literal_context) + (before >> (8U - p.literal_context));
    const span<std::uint16_t> model = work_.literals_.as_span().subspan(0x300 * context, 0x300);
    unsigned symbol = 1;
    if (state >= 7) {
      const std::size_t distance = work_.repeats_[0];
      // A match came before, so that the distance was checked.
      unsigned match = distance < here ? std::to_integer<unsigned>(out_[at_ - distance - 1]) : 0U;
      while (symbol < 0x100) {
        match <<= 1U;
        const unsigned expected = match & 0x100U;
        const unsigned bit = in.bit(model[0x100 + expected + symbol]);
        symbol = symbol << 1U | bit;
        if (expected >> 8U != bit) {
          break;
        }
      }
    }
    while (symbol < 0x100) {
      symbol = symbol << 1U | in.bit(model[symbol]);
    }
    out_[at_] = static_cast<std::byte>(symbol & 0xFFU);
    ++at_;
    work_.state_ = state < 4 ? 0 : state < 10 ? state - 3 : state - 6;
  }
  /** @brief A match at one of the last four distances, which becomes the last one; its length. */
  [[nodiscard]] std::size_t repeat(range_decoder &in, std::size_t position) noexcept {
    const std::uint32_t state = work_.state_;
    if (in.bit(work_.is_repeat0_[state]) == 0) {
      if (in.bit(work_.is_repeat0_long_[state][position]) == 0) {
        work_.state_ = state < 7 ? 9 : 11;
        return 1;
      }
    } else {
      std::size_t which = 1;
      if (in.bit(work_.is_repeat1_[state]) != 0) {
        which = 2 + in.bit(work_.is_repeat2_[state]);
      }
      const std::uint32_t distance = work_.repeats_[which];
      for (; which != 0; --which) {
        work_.repeats_[which] = work_.repeats_[which - 1];
      }
      work_.repeats_[0] = distance;
    }
    work_.state_ = state < 7 ? 8 : 11;
    return 2 + read_length(in, work_.repeat_length_, position);
  }
  [[nodiscard]] static std::size_t read_length(range_decoder &in, length_model &m, std::size_t position) noexcept {
    if (in.bit(m.choice[0]) == 0) {
      return in.tree(m.low[position].as_span(), 3);
    }
    if (in.bit(m.choice[1]) == 0) {
      return std::size_t{8} + in.tree(m.middle[position].as_span(), 3);
    }
    return std::size_t{16} + in.tree(m.high.as_span(), 8);
  }
  [[nodiscard]] std::uint32_t read_distance(range_decoder &in, std::size_t length) noexcept {
    const unsigned slot = in.tree(work_.slots_[length < 6 ? length - 2 : 3].as_span(), 6);
    if (slot < 4) {
      return slot;
    }
    const unsigned bits = (slot >> 1U) - 1;
    const std::uint32_t base = (2U | (slot & 1U)) << bits;
    if (slot < 14) {
      return base + in.reverse_tree(work_.special_.as_span().subspan(base - slot), bits);
    }
    const std::uint32_t high = in.direct(bits - 4) << 4U;
    return base + high + in.reverse_tree(work_.align_.as_span(), 4);
  }

  span<std::byte> out_;
  lzma_workspace &work_;
  std::size_t at_{0};
  std::size_t base_{0};
  std::uint32_t dictionary_{0xFFFFFFFFU};
};

/** @brief LZMA2: pieces of LZMA, or of bytes as they are. How much of @p in it took. */
[[nodiscard]] inline result<std::size_t> run_lzma2(span<const std::byte> in, decoder &to, std::size_t room) noexcept {
  std::size_t at = 0;
  bool need_dictionary = true;
  bool need_properties = true;
  bool need_reset = true;
  for (;;) {
    if (at >= in.size()) {
      return reloco::unexpected(error::bad_message);
    }
    const auto control = std::to_integer<unsigned>(in[at]);
    ++at;
    if (control == 0) {
      return at;
    }
    const std::size_t head = control < 0x80 ? 2 : control < 0xC0 ? 4 : 5;
    if (in.size() - at < head) {
      return reloco::unexpected(error::bad_message);
    }
    const auto two = [&](std::size_t i) noexcept {
      return std::to_integer<std::size_t>(in[at + i]) << 8U | std::to_integer<std::size_t>(in[at + i + 1]);
    };
    const bool fresh = control == 1 || control >= 0xE0;
    if ((control > 2 && control < 0x80) || (need_dictionary && !fresh)) {
      return reloco::unexpected(error::bad_message);
    }
    if (fresh) {
      to.forget();
      need_dictionary = false;
    }
    if (control < 0x80) {
      const std::size_t size = (std::size_t{two(0)} & 0xFFFFU) + 1;
      at += head;
      if (size > in.size() - at) {
        return reloco::unexpected(error::bad_message);
      }
      RELOCO_RETURN_IF_ERROR(to.copy(in.subspan(at, size)));
      need_reset = need_reset || control == 1;
      at += size;
      continue;
    }
    const std::size_t size = (std::size_t{(control & 0x1FU) << 16U | two(0)} & 0x1F'FFFFU) + 1;
    const std::size_t packed = (std::size_t{two(2)} & 0xFFFFU) + 1;
    if (control >= 0xC0) {
      const auto ok = to.set_properties(in[at + 4]);
      if (!ok) {
        return reloco::unexpected(error::bad_message);
      }
      need_properties = false;
    }
    at += head;
    if (need_properties || (need_reset && control < 0xA0) || packed > in.size() - at) {
      return reloco::unexpected(error::bad_message);
    }
    if (control >= 0xA0) {
      to.reset();
      need_reset = false;
    }
    if (size > room - to.produced()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    range_decoder range(in.subspan(at, packed));
    const auto done = to.run(range, to.produced() + size, false);
    if (!done || !range.finish() || range.position() != packed) {
      return reloco::unexpected(error::bad_message);
    }
    at += packed;
  }
}

enum class filter_kind : std::uint8_t {
  delta = 3,
  x86 = 4,
  powerpc = 5,
  arm = 7,
  thumb = 8,
  sparc = 9,
  arm64 = 10,
  riscv = 11
};
struct filter {
  filter_kind kind{};
  std::uint32_t value{0}; // the distance, or the address of the first byte
};

/** @brief The addresses in the calls of x86, which may be at any byte. */
inline void undo_x86(span<std::byte> b, std::uint32_t start) noexcept {
  if (b.size() < 5) {
    return;
  }
  const auto is_end = [](std::byte v) noexcept { return v == std::byte{0} || v == std::byte{0xFF}; };
  std::uint32_t mask = 0;
  std::uint32_t last = start - 5U;
  for (std::size_t i = 0; i <= b.size() - 5;) {
    if ((b[i] & std::byte{0xFE}) != std::byte{0xE8}) {
      ++i;
      continue;
    }
    const std::uint32_t here = wrapping_add(start, static_cast<std::uint32_t>(i)); // an address of the program
    const std::uint32_t offset = here - last;
    last = here;
    mask = offset > 5 ? 0U : mask;
    for (std::uint32_t k = 0; offset <= 5 && k < offset; ++k) {
      mask = (mask & 0x77U) << 1U;
    }
    const std::uint32_t kind = mask >> 1U;
    if (!is_end(b[i + 4]) || kind > 4 || kind == 3) {
      mask |= is_end(b[i + 4]) ? 0x11U : 1U;
      ++i;
      continue;
    }
    std::uint32_t from = load32(b, i + 1);
    std::uint32_t to = 0;
    for (;;) {
      to = from - (here + 5U);
      if (mask == 0) {
        break;
      }
      const std::uint32_t shift = 24U - 8U * (kind == 0 ? 0U : kind == 1 ? 1U : kind == 2 ? 2U : 3U);
      if (!is_end(static_cast<std::byte>(to >> shift & 0xFFU))) {
        break;
      }
      from = to ^ ((shift == 24 ? 0U : 1U << (shift + 8U)) - 1U);
    }
    store32(b, i + 1, (to & 0x01FFFFFFU) | (0U - (to >> 24U & 1U)) << 24U);
    i += 5;
    mask = 0;
  }
}
inline void undo_thumb(span<std::byte> b, std::uint32_t start) noexcept {
  for (std::size_t i = 0; i + 4 <= b.size(); i += 2) {
    const std::uint32_t v = load32(b, i);
    if ((v & 0xF800F800U) != 0xF800F000U) {
      continue;
    }
    const std::uint32_t from = (v & 0x7FFU) << 11U | (v >> 16U & 0x7FFU);
    const std::uint32_t to = ((from << 1U) - (start + static_cast<std::uint32_t>(i) + 4U)) >> 1U;
    store32(b, i, 0xF800F000U | (to >> 11U & 0x7FFU) | (to & 0x7FFU) << 16U);
    i += 2;
  }
}
inline void undo_riscv(span<std::byte> b, std::uint32_t start) noexcept {
  for (std::size_t i = 0; i + 8 <= b.size(); i += 2) {
    const std::uint32_t here = wrapping_add(start, static_cast<std::uint32_t>(i)); // an address of the program
    const std::uint32_t first = load32(b, i);
    if ((first & 0xFFU) == 0xEFU) { // jal, to ra or t0
      if ((first >> 8U & 0x0DU) != 0) {
        continue;
      }
      const std::uint32_t address =
          ((first >> 8U & 0xF0U) << 13U | (first >> 16U & 0xFFU) << 9U | (first >> 24U) << 1U) - here;
      const std::uint32_t second = (first >> 8U & 0x0FU) | (address >> 8U & 0xF0U);
      const std::uint32_t third = (address >> 16U & 0x0FU) | (address >> 7U & 0x10U) | (address << 4U & 0xE0U);
      const std::uint32_t fourth = (address >> 4U & 0x7FU) | (address >> 13U & 0x80U);
      store32(b, i, 0xEFU | second << 8U | third << 16U | fourth << 24U);
      i += 2;
    } else if ((first & 0x7FU) == 0x17U) { // auipc
      if ((first & 0xE80U) != 0) {
        const std::uint32_t next = load32(b, i + 4);
        if (((first << 8U ^ next) & 0xF8003U) != 3) {
          i += 4;
          continue;
        }
        store32(b, i, 0x17U | 2U << 7U | next << 12U);
        store32(b, i + 4, (first & 0xFFFFF000U) + (next >> 20U));
      } else {
        const std::uint32_t base = first >> 27U;
        if (((first - 0x3117U) << 18U) >= (base & 0x1DU)) {
          i += 2;
          continue;
        }
        const std::uint32_t address = swapped(load32(b, i + 4)) - here;
        store32(b, i, 0x17U | base << 7U | ((address + 0x800U) & 0xFFFFF000U));
        store32(b, i + 4, first >> 12U | address << 20U);
      }
      i += 6;
    }
  }
}
/** @brief What @p v at the address @p here was, for machines whose instructions all have four bytes. */
[[nodiscard]] constexpr std::uint32_t undo_word(filter_kind kind, std::uint32_t v, std::uint32_t here) noexcept {
  if (kind == filter_kind::arm && v >> 24U == 0xEBU) {
    return 0xEB000000U | ((((v & 0xFFFFFFU) << 2U) - (here + 8U)) >> 2U & 0xFFFFFFU);
  }
  if (kind == filter_kind::arm64 && v >> 26U == 0x25U) { // bl
    return 0x94000000U | ((v - (here >> 2U)) & 0x03FFFFFFU);
  }
  if (kind == filter_kind::arm64 && (v & 0x9F000000U) == 0x90000000U) { // adrp
    const std::uint32_t from = (v >> 29U & 3U) | (v >> 3U & 0x1FFFFCU);
    if (((from + 0x20000U) & 0x1C0000U) != 0) {
      return v;
    }
    const std::uint32_t to = from - (here >> 12U);
    return (v & 0x9000001FU) | (to & 3U) << 29U | (to & 0x3FFFCU) << 3U | ((0U - (to & 0x20000U)) & 0xE00000U);
  }
  if (kind == filter_kind::powerpc && (v & 0xFC000003U) == 0x48000001U) {
    return 0x48000001U | (((v & 0x03FFFFFCU) - here) & 0x03FFFFFCU);
  }
  if (kind == filter_kind::sparc && (v >> 22U == 0x100U || v >> 22U == 0x1FFU)) {
    const std::uint32_t to = ((v << 2U) - here) >> 2U;
    return ((0U - (to >> 22U & 1U)) << 22U & 0x3FFFFFFFU) | (to & 0x3FFFFFU) | 0x40000000U;
  }
  return v;
}
inline void undo(const filter &f, span<std::byte> b) noexcept {
  switch (f.kind) {
  case filter_kind::delta:
    for (std::size_t i = f.value; i < b.size(); ++i) {
      b[i] =
          static_cast<std::byte>((std::to_integer<unsigned>(b[i]) + std::to_integer<unsigned>(b[i - f.value])) & 0xFFU);
    }
    return;
  case filter_kind::x86:
    return undo_x86(b, f.value);
  case filter_kind::thumb:
    return undo_thumb(b, f.value);
  case filter_kind::riscv:
    return undo_riscv(b, f.value);
  case filter_kind::arm:
  case filter_kind::arm64:
  case filter_kind::powerpc:
  case filter_kind::sparc:
    break;
  }
  const bool big = f.kind == filter_kind::powerpc || f.kind == filter_kind::sparc;
  for (std::size_t i = 0; i + 4 <= b.size(); i += 4) {
    const std::uint32_t v = load32(b, i);
    const std::uint32_t was = undo_word(f.kind, big ? swapped(v) : v, f.value + static_cast<std::uint32_t>(i));
    store32(b, i, big ? swapped(was) : was);
  }
}

/** @brief The numbers of the format: 7 bits in a byte, the lowest first. */
[[nodiscard]] inline result<std::uint64_t> read_number(span<const std::byte> in, std::size_t &at) noexcept {
  std::uint64_t v = 0;
  for (unsigned shift = 0; shift < 63 && at < in.size(); shift += 7) {
    const auto b = std::to_integer<std::uint64_t>(in[at]);
    ++at;
    v |= (b & 0x7FU) << shift;
    if (b < 0x80) {
      return b == 0 && shift != 0 ? result<std::uint64_t>(reloco::unexpected(error::bad_message)) : v;
    }
  }
  return reloco::unexpected(error::bad_message);
}

struct block_header {
  optional<std::uint64_t> packed{};
  optional<std::uint64_t> size{};
  std::uint32_t dictionary{0};
  array<filter, 3> filters{};
  std::size_t filter_count{0};
};
[[nodiscard]] inline result<filter> read_filter(std::uint64_t id, span<const std::byte> settings) noexcept {
  filter f;
  if (id < 3 || id > 11 || id == 6) {
    return reloco::unexpected(error::unsupported_operation);
  }
  f.kind = static_cast<filter_kind>(id);
  if (f.kind == filter_kind::delta) {
    if (settings.size() != 1) {
      return reloco::unexpected(error::unsupported_operation);
    }
    f.value = std::to_integer<std::uint32_t>(settings[0]) + 1U;
    return f;
  }
  if (settings.size() != 0 && settings.size() != 4) {
    return reloco::unexpected(error::unsupported_operation);
  }
  f.value = settings.empty() ? 0U : load32(settings, 0);
  const std::uint32_t align = f.kind == filter_kind::x86                                     ? 1
                              : f.kind == filter_kind::thumb || f.kind == filter_kind::riscv ? 2
                                                                                             : 4;
  return f.value % align == 0 ? result<filter>(f) : reloco::unexpected(error::unsupported_operation);
}
/** @brief @p in is the whole header. */
[[nodiscard]] RELOCO_NOINLINE inline result<block_header> read_block_header(span<const std::byte> in) noexcept {
  const std::size_t end = in.size() - 4;
  if (crc32::compute(in.first(end)) != load32(in, end)) {
    return reloco::unexpected(error::bad_message);
  }
  const auto flags = std::to_integer<unsigned>(in[1]);
  if ((flags & 0x3CU) != 0) {
    return reloco::unexpected(error::unsupported_operation);
  }
  const span<const std::byte> body = in.first(end);
  block_header h;
  std::size_t at = 2;
  if ((flags & 0x40U) != 0) {
    RELOCO_ASSIGN_OR_RETURN(h.packed, read_number(body, at));
    if (*h.packed == 0) {
      return reloco::unexpected(error::bad_message);
    }
  }
  if ((flags & 0x80U) != 0) {
    RELOCO_ASSIGN_OR_RETURN(h.size, read_number(body, at));
  }
  h.filter_count = flags & 3U; // and LZMA2, which is the last
  for (std::size_t i = 0; i <= h.filter_count; ++i) {
    const auto id = read_number(body, at);
    const auto size = read_number(body, at);
    if (!id || !size || *size > body.size() - at) {
      return reloco::unexpected(error::bad_message);
    }
    const span<const std::byte> settings = body.subspan(at, static_cast<std::size_t>(*size));
    at += settings.size();
    if (i != h.filter_count) {
      RELOCO_ASSIGN_OR_RETURN(h.filters[i], read_filter(*id, settings));
      continue;
    }
    if (*id != 0x21 || settings.size() != 1 || settings[0] > std::byte{40}) {
      return reloco::unexpected(error::unsupported_operation);
    }
    const auto bits = std::to_integer<unsigned>(settings[0]);
    h.dictionary = bits == 40 ? 0xFFFFFFFFU : (2U | (bits & 1U)) << (bits / 2 + 11);
  }
  for (; at < body.size(); ++at) {
    if (body[at] != std::byte{0}) {
      return reloco::unexpected(error::unsupported_operation);
    }
  }
  return h;
}

[[nodiscard]] inline bool same(span<const std::byte> a, span<const std::byte> b) noexcept {
  return string_view::from_bytes(a) == string_view::from_bytes(b);
}
inline constexpr array<std::uint8_t, 16> check_sizes{{0, 4, 4, 4, 8, 8, 8, 16, 16, 16, 32, 32, 32, 64, 64, 64}};
[[nodiscard]] RELOCO_NOINLINE inline bool check_sha256(span<const std::byte> data, span<const std::byte> sum) noexcept {
  const auto is = sha256(data);
  return is && same(is->as_span(), sum);
}
[[nodiscard]] inline result<void> check(unsigned kind, span<const std::byte> data, span<const std::byte> sum) noexcept {
  bool good = true;
  if (kind == 1) {
    good = crc32::compute(data) == load32(sum, 0);
  } else if (kind == 4) {
    good = crc64_xz::compute(data) == (load32(sum, 0) | std::uint64_t{load32(sum, 4)} << 32U);
  } else if (kind == 10) {
    good = check_sha256(data, sum);
  } else if (kind != 0) {
    return reloco::unexpected(error::unsupported_operation);
  }
  return good ? result<void>() : reloco::unexpected(error::bad_message);
}

/** @brief A sum over the sizes of all blocks, to compare them with those in the index. */
class sizes {
public:
  void add(std::uint64_t packed, std::uint64_t size) noexcept {
    ++count_;
    add(packed);
    add(size);
  }
  [[nodiscard]] friend bool operator==(const sizes &a, const sizes &b) noexcept {
    return a.count_ == b.count_ && a.sum_.value() == b.sum_.value();
  }

private:
  void add(std::uint64_t v) noexcept {
    for (unsigned i = 0; i < 64; i += 8) {
      sum_.update_byte(static_cast<unsigned char>(v >> i & 0xFFU));
    }
  }
  std::uint64_t count_{0};
  crc64_xz sum_{};
};

struct index {
  std::size_t length{0};
  std::uint64_t size{0}; // of all that is decompressed
  std::uint64_t packed{0};
  sizes all{};
};
/** @brief The index at the start of @p in. */
[[nodiscard]] inline result<index> read_index(span<const std::byte> in) noexcept {
  std::size_t at = 1;
  index x;
  const auto count = read_number(in, at);
  if (!count) {
    return reloco::unexpected(error::bad_message);
  }
  for (std::uint64_t i = 0; i < *count; ++i) {
    const auto packed = read_number(in, at);
    const auto size = read_number(in, at);
    if (!packed || !size || *packed > (std::uint64_t{1} << 63U) - 4 - x.packed ||
        *size >= (std::uint64_t{1} << 63U) - x.size) {
      return reloco::unexpected(error::bad_message);
    }
    x.packed += next_multiple_of<std::uint64_t>(*packed, 4);
    x.size += *size;
    x.all.add(*packed, *size);
  }
  for (; at % 4 != 0; ++at) {
    if (at >= in.size() || in[at] != std::byte{0}) {
      return reloco::unexpected(error::bad_message);
    }
  }
  if (in.size() - at < 4 || crc32::compute(in.first(at)) != load32(in, at)) {
    return reloco::unexpected(error::bad_message);
  }
  x.length = at + 4;
  return x;
}

[[nodiscard]] inline bool is_header(span<const std::byte> in) noexcept {
  constexpr array<unsigned char, 6> magic{{0xFD, '7', 'z', 'X', 'Z', 0}};
  for (std::size_t i = 0; i < magic.size(); ++i) {
    if (in.size() < 12 || in[i] != std::byte{magic[i]}) {
      return false;
    }
  }
  return crc32::compute(in.subspan(6, 2)) == load32(in, 8);
}
/** @brief The 12 bytes at the end of a file, that has the @p flags of its header and an index of @p length bytes. */
[[nodiscard]] inline bool is_footer(span<const std::byte> in, span<const std::byte> flags,
                                    std::size_t length) noexcept {
  return in.size() >= 12 && in[10] == std::byte{'Y'} && in[11] == std::byte{'Z'} && same(in.subspan(8, 2), flags) &&
         crc32::compute(in.subspan(4, 6)) == load32(in, 0) && (std::uint64_t{load32(in, 4)} + 1) * 4 == length;
}

/** @brief The block at the start of @p in, of which the output is at the start of @p out. */
struct block_result {
  std::size_t unpadded{0};
  std::size_t consumed{0};
  std::size_t produced{0};
};
[[nodiscard]] RELOCO_NOINLINE inline result<block_result> read_block(span<const std::byte> in, span<std::byte> out,
                                                                     unsigned kind, lzma_workspace &work) noexcept {
  const std::size_t head = (std::to_integer<std::size_t>(in[0]) + 1) * 4;
  if (head > in.size()) {
    return reloco::unexpected(error::bad_message);
  }
  const auto h = read_block_header(in.first(head));
  if (!h) {
    return reloco::unexpected(h.error());
  }
  if (h->size && *h->size > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  decoder to(out, work);
  to.set_dictionary(h->dictionary);
  const auto packed = run_lzma2(in.subspan(head), to, out.size());
  if (!packed) {
    return reloco::unexpected(packed.error());
  }
  block_result r;
  r.produced = to.produced();
  if ((h->packed && *h->packed != *packed) || (h->size && *h->size != r.produced)) {
    return reloco::unexpected(error::bad_message);
  }
  std::size_t at = head + *packed;
  for (; at % 4 != 0; ++at) {
    if (at == in.size() || in[at] != std::byte{0}) {
      return reloco::unexpected(error::bad_message);
    }
  }
  const std::size_t sum = check_sizes[kind];
  if (sum > in.size() - at) {
    return reloco::unexpected(error::bad_message);
  }
  for (std::size_t i = h->filter_count; i-- != 0;) {
    undo(h->filters[i], out.first(r.produced));
  }
  RELOCO_RETURN_IF_ERROR(check(kind, out.first(r.produced), in.subspan(at, sum)));
  r.unpadded = head + *packed + sum;
  r.consumed = at + sum;
  return r;
}

} // namespace detail::lzma

RELOCO_API result<xz_result> xz_decompress(span<const std::byte> in, span<std::byte> out,
                                           lzma_workspace &work) noexcept {
  if (!detail::lzma::is_header(in)) {
    return reloco::unexpected(error::bad_message);
  }
  const span<const std::byte> flags = in.subspan(6, 2);
  const auto kind = std::to_integer<unsigned>(flags[1]);
  if (flags[0] != std::byte{0} || kind > 15) {
    return reloco::unexpected(error::unsupported_operation);
  }
  xz_result r;
  r.consumed = 12;
  detail::lzma::sizes seen;
  for (;;) {
    if (r.consumed >= in.size()) {
      return reloco::unexpected(error::bad_message);
    }
    if (in[r.consumed] == std::byte{0}) {
      break;
    }
    const auto b = detail::lzma::read_block(in.subspan(r.consumed), out.subspan(r.produced), kind, work);
    if (!b) {
      return reloco::unexpected(b.error());
    }
    seen.add(b->unpadded, b->produced);
    r.consumed += b->consumed;
    r.produced += b->produced;
  }
  const auto x = detail::lzma::read_index(in.subspan(r.consumed));
  if (!x || !(x->all == seen) ||
      !detail::lzma::is_footer(in.subspan(r.consumed).subspan(x->length), flags, x->length)) {
    return reloco::unexpected(error::bad_message);
  }
  r.consumed += x->length + 12;
  return r;
}

RELOCO_API result<std::uint64_t> xz_uncompressed_size(span<const std::byte> in) noexcept {
  while (in.size() >= 4 && detail::lzma::load32(in, in.size() - 4) == 0) {
    in = in.first(in.size() - 4);
  }
  if (in.size() < 32) {
    return reloco::unexpected(error::bad_message);
  }
  const span<const std::byte> footer = in.last(12);
  const std::uint64_t length = (std::uint64_t{detail::lzma::load32(footer, 4)} + 1) * 4;
  if (length > in.size() - 24 ||
      !detail::lzma::is_footer(footer, footer.subspan(8, 2), static_cast<std::size_t>(length))) {
    return reloco::unexpected(error::bad_message);
  }
  const span<const std::byte> tail = in.first(in.size() - 12).last(static_cast<std::size_t>(length));
  if (tail[0] != std::byte{0}) {
    return reloco::unexpected(error::bad_message);
  }
  const auto x = detail::lzma::read_index(tail);
  if (!x || x->length != length || x->packed > in.size() - 24 - length) {
    return reloco::unexpected(error::bad_message);
  }
  return x->size;
}

RELOCO_API result<xz_result> lzma_decompress(span<const std::byte> in, span<std::byte> out,
                                             lzma_workspace &work) noexcept {
  if (in.size() < 13 + 5) {
    return reloco::unexpected(error::bad_message);
  }
  detail::lzma::decoder to(out, work);
  RELOCO_RETURN_IF_ERROR(to.set_properties(in[0]));
  to.reset();
  to.set_dictionary(std::max(detail::lzma::load32(in, 1), std::uint32_t{4096}));
  const std::uint64_t size = detail::lzma::load32(in, 5) | std::uint64_t{detail::lzma::load32(in, 9)} << 32U;
  const bool marked = size == ~std::uint64_t{0};
  if (!marked && size > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  detail::lzma::range_decoder range(in.subspan(13));
  const auto done = to.run(range, marked ? out.size() : static_cast<std::size_t>(size), marked);
  if (!done) {
    return reloco::unexpected(done.error());
  }
  if (!marked && !range.finish()) {
    return reloco::unexpected(error::bad_message);
  }
  return xz_result{13 + range.position(), to.produced()};
}
