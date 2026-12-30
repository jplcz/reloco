// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file brotli.ipp
 * @brief Out-of-line bodies for `brotli.hpp`. Included from there inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail::brotli {

#include "detail/brotli_dictionary.ipp"

/** @brief Of the words of each length, how many there are: 2 to the power of this. */
inline constexpr array<std::uint8_t, 25> word_bits{
    {0, 0, 0, 0, 10, 10, 11, 11, 10, 10, 10, 10, 10, 9, 9, 8, 7, 7, 8, 7, 7, 6, 6, 5, 5}};
/** @brief What may be put in front of a word and after it. */
inline constexpr array<string_view, 50> affixes{
    {" ",    ", ",   " of the ", " of ", "s ",    ".",        " and ",   " in ",  "\"",     " to ",
     "\">",  "\n",   ". ",       "]",    " for ", " a ",      " that ",  "'",     " with ", " from ",
     " by ", "(",    ". The ",   " on ", " as ",  " is ",     "ing ",    "\n\t",  ":",      "ed ",
     "=\"",  " at ", "ly ",      ",",    "='",    ".com/",    ". This ", " not ", "er ",    "al ",
     "ful ", "ive ", "less ",    "est ", "ize ",  "\xc2\xa0", "ous ",    " the ", "e ",     ""}};
struct transform {
  std::uint8_t before;
  std::uint8_t kind; // 0: as it is; 1 to 9: without so many of the last bytes; 10, 11: the first letter or all of
                     // them in upper case; 12 and more: without so many less 11 of the first bytes
  std::uint8_t after;
};
inline constexpr array<transform, 121> transforms{{
    {49, 0, 49},  {49, 0, 0},   {0, 0, 0},    {49, 12, 49}, {49, 10, 0},  {49, 0, 47},  {0, 0, 49},   {4, 0, 0},
    {49, 0, 3},   {49, 10, 49}, {49, 0, 6},   {49, 13, 49}, {49, 1, 49},  {1, 0, 0},    {49, 0, 1},   {0, 10, 0},
    {49, 0, 7},   {49, 0, 9},   {48, 0, 0},   {49, 0, 8},   {49, 0, 5},   {49, 0, 10},  {49, 0, 11},  {49, 3, 49},
    {49, 0, 13},  {49, 0, 14},  {49, 14, 49}, {49, 2, 49},  {49, 0, 15},  {49, 0, 16},  {0, 10, 49},  {49, 0, 12},
    {5, 0, 49},   {0, 0, 1},    {49, 15, 49}, {49, 0, 18},  {49, 0, 17},  {49, 0, 19},  {49, 0, 20},  {49, 16, 49},
    {49, 17, 49}, {47, 0, 49},  {49, 4, 49},  {49, 0, 22},  {49, 11, 49}, {49, 0, 23},  {49, 0, 24},  {49, 0, 25},
    {49, 7, 49},  {49, 1, 26},  {49, 0, 27},  {49, 0, 28},  {0, 0, 12},   {49, 0, 29},  {49, 20, 49}, {49, 18, 49},
    {49, 6, 49},  {49, 0, 21},  {49, 10, 1},  {49, 8, 49},  {49, 0, 31},  {49, 0, 32},  {47, 0, 3},   {49, 5, 49},
    {49, 9, 49},  {0, 10, 1},   {49, 10, 8},  {5, 0, 21},   {49, 11, 0},  {49, 10, 10}, {49, 0, 30},  {0, 0, 5},
    {35, 0, 49},  {47, 0, 2},   {49, 10, 17}, {49, 0, 36},  {49, 0, 33},  {5, 0, 0},    {49, 10, 21}, {49, 10, 5},
    {49, 0, 37},  {0, 0, 30},   {49, 0, 38},  {0, 11, 0},   {49, 0, 39},  {0, 11, 49},  {49, 0, 34},  {49, 11, 8},
    {49, 10, 12}, {0, 0, 21},   {49, 0, 40},  {0, 10, 12},  {49, 0, 41},  {49, 0, 42},  {49, 11, 17}, {49, 0, 43},
    {0, 10, 5},   {49, 11, 10}, {0, 0, 34},   {49, 10, 33}, {49, 0, 44},  {49, 11, 5},  {45, 0, 49},  {0, 0, 33},
    {49, 10, 30}, {49, 11, 30}, {49, 0, 46},  {49, 11, 1},  {49, 10, 34}, {0, 10, 33},  {0, 11, 30},  {0, 11, 1},
    {49, 11, 33}, {49, 11, 21}, {49, 11, 12}, {0, 11, 5},   {49, 11, 34}, {0, 11, 12},  {0, 10, 30},  {0, 11, 34},
    {0, 10, 34},
}};

/** @brief Reads bits, the lowest of each byte first. Past the end there are zeros, and it remembers that. */
class RELOCO_POINTER bit_reader {
public:
  explicit bit_reader(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : in_(in) {}
  /** @brief Whether more was read than there is. */
  [[nodiscard]] bool overrun() const noexcept { return missing_ * 8 > held_; }
  /** @brief At least 32 bits are there, the next one the lowest. */
  RELOCO_ALWAYS_INLINE std::uint64_t peek() noexcept {
    while (held_ < 32) {
      if (at_ < in_.size()) {
        bits_ |= std::to_integer<std::uint64_t>(in_[at_]) << held_;
        ++at_;
      } else {
        ++missing_;
      }
      held_ += 8;
    }
    return bits_;
  }
  RELOCO_ALWAYS_INLINE void skip(unsigned count) noexcept {
    bits_ >>= count;
    held_ -= count;
  }
  RELOCO_ALWAYS_INLINE std::uint32_t take(unsigned count) noexcept {
    const auto v = static_cast<std::uint32_t>(peek() & ((std::uint64_t{1} << count) - 1));
    skip(count);
    return v;
  }
  /** @brief Goes on at the next whole byte; whether what was between were zeros. */
  [[nodiscard]] bool align() noexcept { return take(held_ % 8) == 0 && !overrun(); }
  /** @brief Whole bytes, after `align`; nothing if there are not so many. */
  [[nodiscard]] span<const std::byte> bytes(std::size_t count) noexcept RELOCO_LIFETIMEBOUND {
    at_ = position();
    missing_ = 0;
    bits_ = 0;
    held_ = 0;
    if (count > in_.size() - at_) {
      return {};
    }
    at_ += count;
    return in_.subspan(at_ - count, count);
  }
  /** @brief Of the next whole byte. */
  [[nodiscard]] std::size_t position() const noexcept { return at_ + missing_ - held_ / 8; }

private:
  span<const std::byte> in_;
  std::size_t at_{0};
  std::size_t missing_{0};
  std::uint64_t bits_{0};
  unsigned held_{0};
};

/** @brief The bits of a prefix code for the lengths of others. */
inline constexpr array<std::uint8_t, 18> length_order{{1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9, 10, 11, 12, 13, 14, 15}};
inline constexpr array<std::uint8_t, 16> length_bits{{2, 2, 2, 3, 2, 2, 2, 4, 2, 2, 2, 3, 2, 2, 2, 4}};
inline constexpr array<std::uint8_t, 16> length_values{{0, 4, 3, 2, 0, 4, 3, 1, 0, 4, 3, 2, 0, 4, 3, 5}};

/** @brief Of the commands. */
inline constexpr std::size_t longest_alphabet = 704;
/** @brief How many numbers a code takes in the room besides its symbols: how many there are of each length, and a 1
 * at first if its only symbol takes no bits. */
inline constexpr std::size_t code_head = 16;

struct range {
  std::uint16_t base;
  std::uint8_t bits;
};
inline constexpr array<range, 24> insert_lengths{{{0, 0},   {1, 0},   {2, 0},     {3, 0},     {4, 0},     {5, 0},
                                                  {6, 1},   {8, 1},   {10, 2},    {14, 2},    {18, 3},    {26, 3},
                                                  {34, 4},  {50, 4},  {66, 5},    {98, 5},    {130, 6},   {194, 7},
                                                  {322, 8}, {578, 9}, {1090, 10}, {2114, 12}, {6210, 14}, {22594, 24}}};
inline constexpr array<range, 24> copy_lengths{{{2, 0},   {3, 0},   {4, 0},   {5, 0},   {6, 0},     {7, 0},
                                                {8, 0},   {9, 0},   {10, 1},  {12, 1},  {14, 2},    {18, 2},
                                                {22, 3},  {30, 3},  {38, 4},  {54, 4},  {70, 5},    {102, 5},
                                                {134, 6}, {198, 7}, {326, 8}, {582, 9}, {1094, 10}, {2118, 24}}};
inline constexpr array<range, 26> block_lengths{
    {{1, 2},   {5, 2},   {9, 2},   {13, 2},    {17, 3},    {25, 3},    {33, 3},    {41, 3},    {49, 4},
     {65, 4},  {81, 4},  {97, 4},  {113, 5},   {145, 5},   {177, 5},   {209, 5},   {241, 6},   {305, 6},
     {369, 7}, {497, 8}, {753, 9}, {1265, 10}, {2289, 11}, {4337, 12}, {8433, 13}, {16625, 24}}};

/** @brief The context of a literal from the one before it, for text; the lowest 128 of them. */
inline constexpr array<std::uint8_t, 128> text_context{
    {0,  0,  0,  0,  0,  0,  0,  0,  0,  4,  4,  0,  0,  4,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
     0,  0,  0,  0,  0,  0,  8,  12, 16, 12, 12, 20, 12, 16, 24, 28, 12, 12, 32, 12, 36, 12, 44, 44, 44, 44,
     44, 44, 44, 44, 44, 44, 32, 32, 24, 40, 28, 12, 12, 48, 52, 52, 52, 48, 52, 52, 52, 48, 52, 52, 52, 52,
     52, 48, 52, 52, 52, 52, 52, 48, 52, 52, 52, 52, 52, 24, 12, 28, 12, 12, 12, 56, 60, 60, 60, 56, 60, 60,
     60, 56, 60, 60, 60, 60, 60, 56, 60, 60, 60, 60, 60, 56, 60, 60, 60, 60, 60, 24, 12, 28, 12, 0}};
/** @brief @p last is the byte before the literal, and @p older the one before that. */
[[nodiscard]] RELOCO_ALWAYS_INLINE inline unsigned literal_context(unsigned mode, unsigned last,
                                                                   unsigned older) noexcept {
  const auto text = [](unsigned v) noexcept -> unsigned {
    if (v >= 128) {
      return v >= 224 ? 2 : 0;
    }
    return v > 'Z' ? (v >= 'a' && v <= 'z' ? 3
                      : v == 127           ? 0
                                           : 1)
                   : ((v >= '0' && v <= '9') || v >= 'A' ? 2
                      : v > ' '                          ? 1
                                                         : 0);
  };
  const auto amount = [](unsigned v) noexcept -> unsigned {
    return v < 128 ? (v == 0 ? 0 : v < 16 ? 1 : v < 64 ? 2 : 3) : (v < 192 ? 4 : v < 240 ? 5 : v < 255 ? 6 : 7);
  };
  switch (mode) {
  case 0:
    return last & 63U;
  case 1:
    return last >> 2U;
  case 2:
    return (last < 128 ? text_context[last] : (last < 192 ? last & 1U : 2U + (last & 1U))) | text(older);
  default:
    return amount(last) << 3U | amount(older);
  }
}

/** @brief What there are three of: literals, commands and distances. */
struct category {
  std::uint32_t types{1};
  std::uint32_t type{0};
  std::uint32_t previous{1};
  std::uint32_t left{0};        // until the type changes
  std::uint32_t type_code{0};   // in the room
  std::uint32_t length_code{0}; // also
  std::uint32_t codes{0};       // where the list of its codes is: two numbers each
  std::uint32_t map{0};         // from contexts to codes
};

class RELOCO_POINTER decoder {
public:
  decoder(span<const std::byte> in RELOCO_LIFETIMEBOUND, span<std::byte> out RELOCO_LIFETIMEBOUND,
          span<std::uint16_t> room RELOCO_LIFETIMEBOUND) noexcept
      : in_(in), out_(out), room_(room) {}

  [[nodiscard]] result<brotli_result> run() noexcept {
    RELOCO_RETURN_IF_ERROR(read_window());
    for (;;) {
      const bool last = in_.take(1) != 0;
      if (last && in_.take(1) != 0) {
        break;
      }
      const auto more = read_block(last);
      if (!more) {
        return reloco::unexpected(more.error());
      }
      if (last) {
        break;
      }
    }
    if (!in_.align()) {
      return reloco::unexpected(error::bad_message);
    }
    return brotli_result{in_.position(), at_};
  }

private:
  [[nodiscard]] static reloco::unexpected<error> bad() noexcept { return reloco::unexpected(error::bad_message); }

  [[nodiscard]] result<void> read_window() noexcept {
    unsigned bits = 16;
    if (in_.take(1) != 0) {
      bits = 17 + in_.take(3);
      if (bits == 17) {
        const unsigned little = in_.take(3);
        if (little == 1) {
          return reloco::unexpected(error::unsupported_operation); // a larger window, or nonsense
        }
        bits = little == 0 ? 17 : 8 + little;
      }
    }
    window_ = (std::size_t{1} << bits) - 16;
    return {};
  }
  [[nodiscard]] result<void> read_block(bool last) noexcept {
    const unsigned nibbles = 4 + (in_.take(2) & 3U);
    if (nibbles == 7) { // something that is no data
      if (in_.take(1) != 0) {
        return bad();
      }
      const unsigned size = in_.take(2);
      const std::uint32_t skip = in_.take(8 * size);
      if ((size > 1 && skip >> (8 * (size - 1)) == 0) || !in_.align()) {
        return bad();
      }
      return size != 0 && in_.bytes(std::size_t{skip} + 1).empty() ? result<void>(bad()) : result<void>();
    }
    const std::uint32_t size = in_.take(4 * nibbles);
    if (nibbles > 4 && size >> (4 * (nibbles - 1)) == 0) {
      return bad();
    }
    const std::size_t end = saturating_sum(at_, size, 1U);
    if (end > out_.size()) {
      return reloco::unexpected(in_.overrun() ? error::bad_message : error::capacity_exceeded);
    }
    if (!last && in_.take(1) != 0) {
      if (!in_.align()) {
        return bad();
      }
      const span<const std::byte> bytes = in_.bytes(end - at_);
      if (bytes.empty()) {
        return bad();
      }
      out_.subspan(at_, bytes.size()).copy_from(bytes);
      at_ = end;
      return {};
    }
    RELOCO_RETURN_IF_ERROR(read_head());
    return read_commands(end);
  }

  /** @brief Of the code that is read, or something else for a moment. */
  [[nodiscard]] span<std::uint16_t> lengths() noexcept RELOCO_LIFETIMEBOUND { return room_.first(longest_alphabet); }
  /** @brief A number of 1 to 256. */
  [[nodiscard]] std::uint32_t read_count() noexcept {
    if (in_.take(1) == 0) {
      return 1;
    }
    const unsigned bits = in_.take(3);
    return (1U << bits) + 1 + in_.take(bits);
  }
  [[nodiscard]] result<std::uint32_t> take_room(std::size_t count) noexcept {
    if (count > room_.size() - used_) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    used_ += count;
    return static_cast<std::uint32_t>(used_ - count);
  }
  [[nodiscard]] result<void> read_head() noexcept {
    used_ = longest_alphabet; // first the lengths of the code that is read
    for (std::size_t part = 0; part < parts_.size(); ++part) {
      parts_[part] = {};
      const std::uint32_t types = read_count();
      parts_[part].types = types;
      parts_[part].left = 0xFFFFFFFFU;
      if (types > 1) {
        RELOCO_ASSIGN_OR_RETURN(parts_[part].type_code, read_code(std::size_t{types} + 2));
        RELOCO_ASSIGN_OR_RETURN(parts_[part].length_code, read_code(block_lengths.size()));
        parts_[part].left = read_length(parts_[part].length_code);
      }
    }
    postfix_ = in_.take(2);
    direct_ = in_.take(4) << postfix_;
    RELOCO_ASSIGN_OR_RETURN(modes_, take_room(parts_[0].types));
    for (std::size_t i = 0; i < parts_[0].types; ++i) {
      room_[modes_ + i] = static_cast<std::uint16_t>(in_.take(2));
    }
    const std::uint32_t literal_codes = read_count();
    RELOCO_RETURN_IF_ERROR(read_map(0, std::size_t{64} * parts_[0].types, literal_codes));
    const std::uint32_t distance_codes = read_count();
    RELOCO_RETURN_IF_ERROR(read_map(2, std::size_t{4} * parts_[2].types, distance_codes));
    RELOCO_RETURN_IF_ERROR(read_codes(0, literal_codes, 256));
    RELOCO_RETURN_IF_ERROR(read_codes(1, parts_[1].types, 704));
    return read_codes(2, distance_codes, 16 + direct_ + (std::size_t{48} << postfix_));
  }
  [[nodiscard]] result<void> read_codes(std::size_t part, std::size_t count, std::size_t alphabet) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t codes, take_room(2 * count));
    parts_[part].codes = codes;
    for (std::size_t i = 0; i < count; ++i) {
      const auto at = read_code(alphabet);
      if (!at) {
        return reloco::unexpected(at.error());
      }
      room_[codes + 2 * i] = static_cast<std::uint16_t>(*at & 0xFFFFU);
      room_[codes + 2 * i + 1] = static_cast<std::uint16_t>(*at >> 16U);
    }
    return {};
  }
  [[nodiscard]] std::size_t code_of(std::size_t part, std::size_t i) const noexcept {
    const std::size_t at = parts_[part].codes + 2 * i;
    return room_[at] | std::size_t{room_[at + 1]} << 16U;
  }
  [[nodiscard]] result<void> read_map(std::size_t part, std::size_t size, std::uint32_t codes) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t map, take_room(size));
    parts_[part].map = map;
    if (codes == 1) {
      room_.subspan(map, size).fill(0);
      return {};
    }
    const std::uint32_t runs = in_.take(1) != 0 ? in_.take(4) + 1 : 0;
    const std::size_t before = used_;
    const auto code = read_code(std::size_t{codes} + runs);
    if (!code) {
      return reloco::unexpected(code.error());
    }
    for (std::size_t i = 0; i < size;) {
      const std::uint32_t v = read_symbol(*code);
      if (v != 0 && v <= runs) {
        const std::uint64_t zeros = saturating_sum(std::uint64_t{1} << v, in_.take(v));
        if (zeros > size - i) {
          return bad();
        }
        room_.subspan(map).subspan(i, static_cast<std::size_t>(zeros)).fill(0);
        i += static_cast<std::size_t>(zeros);
        continue;
      }
      room_[map + i] = static_cast<std::uint16_t>(v == 0 ? 0 : v - runs);
      ++i;
    }
    used_ = before; // the code was for this only
    if (in_.take(1) != 0) {
      move_to_front(map, size);
    }
    return in_.overrun() ? result<void>(bad()) : result<void>();
  }
  RELOCO_NOINLINE void move_to_front(std::size_t map, std::size_t size) noexcept {
    const auto halves = room_.split_at(longest_alphabet);
    const span<std::uint16_t> order = halves.first.first(256);
    for (std::size_t i = 0; i < order.size(); ++i) {
      order[i] = static_cast<std::uint16_t>(i);
    }
    for (std::uint16_t &m : halves.second.subspan(map - longest_alphabet, size)) {
      const std::uint16_t v = order[m];
      for (std::size_t i = m; i != 0; --i) {
        order[i] = order[i - 1];
      }
      order[0] = v;
      m = v;
    }
  }

  // Codes: `code_head` numbers, and then the symbols, the shortest first.

  /** @brief Reads a code for numbers below @p alphabet, and gives where it is in the room. */
  [[nodiscard]] result<std::uint32_t> read_code(std::size_t alphabet) noexcept {
    lengths().fill(0);
    const unsigned kind = in_.take(2);
    if (kind == 1) {
      return read_simple_code(alphabet);
    }
    RELOCO_RETURN_IF_ERROR(read_lengths(alphabet, kind));
    return make_code(alphabet);
  }
  [[nodiscard]] result<std::uint32_t> read_simple_code(std::size_t alphabet) noexcept {
    unsigned bits = 0;
    while ((alphabet - 1) >> bits != 0) {
      ++bits;
    }
    const std::size_t count = (in_.take(2) & 3U) + 1;
    array<std::uint16_t, 4> symbols{};
    for (std::size_t i = 0; i < count; ++i) {
      symbols[i] = static_cast<std::uint16_t>(in_.take(bits));
      if (symbols[i] >= alphabet || room_[symbols[i]] != 0) {
        return bad();
      }
      room_[symbols[i]] = 1;
    }
    if (count == 1) {
      const auto at = take_room(code_head + 1);
      if (at) {
        room_.subspan(*at, code_head).fill(0);
        room_[*at] = 1;
        room_[*at + code_head] = symbols[0];
      }
      return at;
    }
    const bool deep = count == 4 && in_.take(1) != 0;
    for (std::size_t i = 0; i < count; ++i) {
      room_[symbols[i]] = static_cast<std::uint16_t>(count == 2   ? 1
                                                     : count == 3 ? (i == 0 ? 1 : 2)
                                                     : deep       ? std::min(i + 1, std::size_t{3})
                                                                  : 2);
    }
    return make_code(alphabet);
  }
  /** @brief The lengths of a code, that are in a code themselves. */
  [[nodiscard]] result<void> read_lengths(std::size_t alphabet, unsigned skip) noexcept {
    array<std::uint8_t, 18> of{};
    int space = 32;
    std::size_t used = 0;
    std::size_t only = 0;
    for (std::size_t i = skip; i < of.size() && space > 0; ++i) {
      const auto peeked = static_cast<std::size_t>(in_.peek() & 15U);
      in_.skip(length_bits[peeked]);
      const std::uint8_t v = length_values[peeked];
      of[length_order[i]] = v;
      if (v != 0) {
        space -= 32 >> v;
        ++used;
        only = length_order[i];
      }
    }
    if (used != 1 && space != 0) {
      return bad();
    }
    // All 32 combinations of up to 5 bits, as they come: the lowest bit first.
    array<std::uint8_t, 32> table{};
    array<std::uint8_t, 32> bits{};
    std::size_t next = 0;
    for (unsigned length = 1; length <= 5 && used != 1; ++length) {
      for (std::size_t s = 0; s < of.size(); ++s) {
        if (of[s] != length) {
          continue;
        }
        for (std::size_t end = next + (std::size_t{32} >> length); next < end; ++next) {
          const std::size_t at = (next & 1U) << 4U | (next & 2U) << 2U | (next & 4U) | (next & 8U) >> 2U | next >> 4U;
          table[at] = static_cast<std::uint8_t>(s);
          bits[at] = static_cast<std::uint8_t>(length);
        }
      }
    }
    if (used == 1) {
      table.fill(static_cast<std::uint8_t>(only));
    }
    std::int32_t left = 32768;
    std::uint8_t last = 8;
    std::uint8_t repeated = 0;
    std::size_t repeat = 0;
    std::size_t repeat_kind = 0;
    for (std::size_t s = 0; s < alphabet && left > 0;) {
      const auto peeked = static_cast<std::size_t>(in_.peek() & 31U);
      in_.skip(bits[peeked]);
      const std::uint8_t v = table[peeked];
      if (v < 16) {
        repeat = 0;
        room_[s] = v;
        ++s;
        if (v != 0) {
          last = v;
          left -= 32768 >> v;
        }
        continue;
      }
      const unsigned extra = v - 14U; // 2 or 3 bits
      if (repeat_kind != v) {
        repeat = 0;
        repeat_kind = v;
      }
      repeated = v == 16 ? last : std::uint8_t{0};
      const std::size_t old = repeat;
      repeat = (repeat != 0 ? (repeat - 2) << extra : 0) + 3 + in_.take(extra);
      const std::size_t more = repeat - old;
      if (more > alphabet - s) {
        return bad();
      }
      lengths().subspan(s, more).fill(repeated);
      s += more;
      left -= repeated == 0 ? 0 : static_cast<std::int32_t>(more << (15U - repeated));
    }
    return left == 0 && !in_.overrun() ? result<void>() : result<void>(bad());
  }
  /** @brief From `lengths`, which are a whole code. */
  [[nodiscard]] result<std::uint32_t> make_code(std::size_t alphabet) noexcept {
    std::size_t symbols = 0;
    const auto head = take_room(code_head);
    if (!head) {
      return head;
    }
    const span<std::uint16_t> counts = room_.subspan(*head, code_head);
    counts.fill(0);
    for (const std::uint16_t length : lengths().first(alphabet)) {
      if (length != 0) {
        ++counts[length];
        ++symbols;
      }
    }
    RELOCO_RETURN_IF_ERROR(take_room(symbols));
    array<std::uint16_t, 16> next{};
    for (std::size_t i = 1; i + 1 < next.size(); ++i) {
      next[i + 1] = static_cast<std::uint16_t>(next[i] + room_[*head + i]);
    }
    for (std::size_t s = 0; s < alphabet; ++s) {
      if (const std::uint16_t length = room_[s]; length != 0) {
        room_[*head + code_head + next[length]] = static_cast<std::uint16_t>(s);
        ++next[length];
      }
    }
    return head;
  }
  [[nodiscard]] RELOCO_ALWAYS_INLINE std::uint32_t read_symbol(std::size_t code) noexcept {
    const span<const std::uint16_t> c = room_.subspan(code);
    if (c[0] != 0) {
      return c[code_head];
    }
    std::uint64_t bits = in_.peek();
    std::uint32_t value = 0;
    std::uint32_t first = 0;
    std::uint32_t index = code_head;
    for (unsigned length = 1; length < 16; ++length) {
      value |= static_cast<std::uint32_t>(bits & 1U);
      bits >>= 1U;
      const std::uint32_t count = c[length];
      if (value < first + count) {
        in_.skip(length);
        return c[std::size_t{index} + value - first];
      }
      index += count;
      first = (first + count) << 1U;
      value <<= 1U;
    }
    return 0; // not in a whole code
  }

  [[nodiscard]] std::uint32_t read_length(std::size_t code) noexcept {
    const range r = block_lengths[read_symbol(code)];
    return r.base + in_.take(r.bits);
  }
  /** @brief Before each symbol of @p part. */
  RELOCO_ALWAYS_INLINE void step(std::size_t part) noexcept {
    if (parts_[part].left == 0) {
      change_type(part);
    }
    --parts_[part].left;
  }
  RELOCO_NOINLINE void change_type(std::size_t part) noexcept {
    category c = parts_[part];
    c.left = 0xFFFFFFFFU;
    if (c.types != 1) {
      const std::uint32_t v = read_symbol(c.type_code);
      const std::uint32_t type = v == 0 ? c.previous : v == 1 ? c.type + 1 : v - 2;
      c.previous = c.type;
      c.type = type >= c.types ? type - c.types : type;
      c.left = read_length(c.length_code);
    }
    parts_[part] = c;
  }

  [[nodiscard]] result<void> read_commands(std::size_t end) noexcept {
    constexpr std::size_t literals = 0;
    constexpr std::size_t commands = 1;
    constexpr std::size_t distances = 2;
    while (at_ < end) {
      if (in_.overrun()) {
        return bad();
      }
      step(commands);
      const std::uint32_t command = read_symbol(code_of(commands, parts_[commands].type));
      constexpr array<std::uint8_t, 11> cells{{0, 1, 0, 1, 8, 9, 2, 16, 10, 17, 18}};
      const unsigned cell = cells[command >> 6U];
      const range insert = insert_lengths[(cell & 0x18U) + (command >> 3U & 7U)];
      const range copy = copy_lengths[(cell & 3U) * 8 + (command & 7U)];
      const std::size_t inserted = insert.base + std::size_t{in_.take(insert.bits)};
      const std::size_t copied = copy.base + std::size_t{in_.take(copy.bits)};
      if (inserted > end - at_) {
        return bad();
      }
      for (std::size_t left = inserted; left != 0; --left) {
        step(literals);
        const unsigned last = at_ == 0 ? 0U : std::to_integer<unsigned>(out_[at_ - 1]);
        const unsigned older = at_ < 2 ? 0U : std::to_integer<unsigned>(out_[at_ - 2]);
        const std::size_t context = literal_context(room_[modes_ + parts_[literals].type], last, older);
        const std::size_t code = room_[parts_[literals].map + 64 * std::size_t{parts_[literals].type} + context];
        out_[at_] = static_cast<std::byte>(read_symbol(code_of(literals, code)));
        ++at_;
      }
      if (at_ == end) {
        break;
      }
      std::size_t code = 0;
      if (command >= 128) {
        step(distances);
        const std::size_t context = std::min(copied - 2, std::size_t{3});
        code = read_symbol(
            code_of(distances, room_[parts_[distances].map + 4 * std::size_t{parts_[distances].type} + context]));
      }
      const std::size_t distance = read_distance(code);
      const std::size_t reach = std::min(window_, at_);
      if (distance == 0) {
        return bad();
      }
      if (distance > reach) {
        RELOCO_RETURN_IF_ERROR(put_word(distance - reach - 1, copied, end));
        continue;
      }
      if (code != 0) {
        for (std::size_t i = 3; i != 0; --i) {
          recent_[i] = recent_[i - 1];
        }
        recent_[0] = static_cast<std::uint32_t>(distance);
      }
      if (copied > end - at_) {
        return bad();
      }
      for (std::size_t left = copied; left != 0; --left, ++at_) {
        out_[at_] = out_[at_ - distance];
      }
    }
    return in_.overrun() ? result<void>(bad()) : result<void>();
  }
  /** @brief 0 if it is none. */
  [[nodiscard]] std::size_t read_distance(std::size_t code) noexcept {
    if (code < 4) {
      return recent_[code];
    }
    if (code < 16) {
      const std::size_t from = recent_[code < 10 ? 0 : 1];
      const std::size_t step = code < 10 ? (code - 4) / 2 + 1 : (code - 10) / 2 + 1;
      return code % 2 != 0 ? from + step : from > step ? from - step : 0;
    }
    code -= 16;
    if (code < direct_) {
      return code + 1;
    }
    code -= direct_;
    const std::size_t high = code >> postfix_;
    const auto bits = static_cast<unsigned>(1 + (high >> 1U));
    const std::size_t offset = ((2 + (high & 1U)) << bits) - 4;
    return ((offset + in_.take(bits)) << postfix_) + (code & ((std::size_t{1} << postfix_) - 1)) + direct_ + 1;
  }

  [[nodiscard]] result<void> put(std::byte b, std::size_t end) noexcept {
    if (at_ == end) {
      return bad();
    }
    out_[at_] = b;
    ++at_;
    return {};
  }
  /** @brief A word out of those that every decoder knows. */
  [[nodiscard]] RELOCO_NOINLINE result<void> put_word(std::size_t which, std::size_t length, std::size_t end) noexcept {
    if (length >= word_bits.size() || word_bits[length] == 0) {
      return bad();
    }
    std::size_t from = 0;
    for (std::size_t i = 4; i < length; ++i) {
      from += i << word_bits[i];
    }
    const std::size_t kind = which >> word_bits[length];
    if (kind >= transforms.size()) {
      return bad();
    }
    from += length * (which & ((std::size_t{1} << word_bits[length]) - 1));
    const transform t = transforms[kind];
    for (const char c : affixes[t.before]) {
      RELOCO_RETURN_IF_ERROR(put(static_cast<std::byte>(c), end));
    }
    const std::size_t start = at_;
    const std::size_t first = t.kind >= 12 ? t.kind - 11U : 0U;
    const std::size_t last = length - std::min(length, t.kind < 10 ? std::size_t{t.kind} : std::size_t{0});
    for (std::size_t i = first; i < last; ++i) {
      RELOCO_RETURN_IF_ERROR(
          put(static_cast<std::byte>(words[(from + i) / words_piece][(from + i) % words_piece]), end));
    }
    if (t.kind == 10 || t.kind == 11) {
      raise(out_.subspan(start, at_ - start), t.kind == 11);
    }
    for (const char c : affixes[t.after]) {
      RELOCO_RETURN_IF_ERROR(put(static_cast<std::byte>(c), end));
    }
    return {};
  }
  /** @brief To upper case, in the simple way of the format. */
  static void raise(span<std::byte> word, bool all) noexcept {
    for (std::size_t i = 0; i < word.size();) {
      const auto c = std::to_integer<unsigned>(word[i]);
      const std::size_t size = c < 0xC0 ? 1 : c < 0xE0 ? 2 : 3;
      if (c >= 'a' && c <= 'z') {
        word[i] ^= std::byte{32};
      } else if (size > 1 && i + size <= word.size()) {
        word[i + size - 1] ^= size == 2 ? std::byte{32} : std::byte{5};
      }
      if (!all) {
        return;
      }
      i += size;
    }
  }

  bit_reader in_;
  span<std::byte> out_;
  span<std::uint16_t> room_;
  std::size_t at_{0};
  std::size_t used_{0};
  std::size_t window_{0};
  std::size_t modes_{0};
  std::size_t direct_{0};
  unsigned postfix_{0};
  array<std::uint32_t, 4> recent_{{4, 11, 15, 16}};
  array<category, 3> parts_{};
};

} // namespace detail::brotli

RELOCO_API result<brotli_result> brotli_decompress(span<const std::byte> in, span<std::byte> out,
                                                   span<std::uint16_t> room) noexcept {
  if (room.size() < detail::brotli::longest_alphabet) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  return detail::brotli::decoder(in, out, room).run();
}
