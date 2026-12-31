// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file hpack.ipp
 * @brief Out-of-line bodies for `hpack.hpp`. Included from `hpack.hpp` inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace hpack {

namespace detail {

// The code is canonical: shorter ones first, and those of one length in the order of the characters. So the lengths say
// everything (RFC 7541, appendix B).

inline constexpr array<std::uint8_t, 256> code_lengths{
    {13, 23, 28, 28, 28, 28, 28, 28, 28, 24, 30, 28, 28, 30, 28, 28, 28, 28, 28, 28, 28, 28, 30, 28, 28, 28, 28, 28, 28,
     28, 28, 28, 6,  10, 10, 12, 13, 6,  8,  11, 10, 10, 8,  11, 8,  6,  6,  6,  5,  5,  5,  6,  6,  6,  6,  6,  6,  6,
     7,  8,  15, 6,  12, 10, 13, 6,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,
     7,  8,  7,  8,  13, 19, 13, 14, 6,  15, 5,  6,  5,  6,  5,  6,  6,  6,  5,  7,  7,  6,  6,  6,  5,  6,  7,  6,  5,
     5,  6,  7,  7,  7,  7,  7,  15, 11, 14, 13, 28, 20, 22, 20, 20, 22, 22, 22, 23, 22, 23, 23, 23, 23, 23, 24, 23, 24,
     24, 22, 23, 24, 23, 23, 23, 23, 21, 22, 23, 22, 23, 23, 24, 22, 21, 20, 22, 22, 23, 23, 21, 23, 22, 22, 24, 21, 22,
     23, 23, 21, 21, 22, 21, 23, 22, 23, 23, 20, 22, 22, 22, 23, 22, 22, 23, 26, 26, 20, 19, 22, 23, 22, 25, 26, 26, 26,
     27, 27, 26, 24, 25, 19, 21, 26, 27, 27, 26, 27, 24, 21, 21, 26, 26, 28, 27, 27, 27, 20, 24, 20, 21, 22, 21, 21, 23,
     22, 22, 25, 25, 24, 24, 26, 23, 26, 27, 26, 26, 27, 27, 27, 27, 27, 28, 27, 27, 27, 27, 27, 26}};
/** @brief How many characters have a code of that length. */
inline constexpr array<std::uint8_t, 31> of_length{
    {0, 0, 0, 0, 0, 10, 26, 32, 6, 0, 5, 3, 2, 6, 2, 3, 0, 0, 0, 3, 8, 13, 26, 29, 12, 4, 15, 19, 29, 0, 4}};
/** @brief The characters, in the order of their codes; the last one, the end of the text, is left out. */
inline constexpr array<std::uint8_t, 256> by_code{
    {48,  49,  50,  97,  99,  101, 105, 111, 115, 116, 32,  37,  45,  46,  47,  51,  52,  53,  54,  55,  56,  57,
     61,  65,  95,  98,  100, 102, 103, 104, 108, 109, 110, 112, 114, 117, 58,  66,  67,  68,  69,  70,  71,  72,
     73,  74,  75,  76,  77,  78,  79,  80,  81,  82,  83,  84,  85,  86,  87,  89,  106, 107, 113, 118, 119, 120,
     121, 122, 38,  42,  44,  59,  88,  90,  33,  34,  40,  41,  63,  39,  43,  124, 35,  62,  0,   36,  64,  91,
     93,  126, 94,  125, 60,  96,  123, 92,  195, 208, 128, 130, 131, 162, 184, 194, 224, 226, 153, 161, 167, 172,
     176, 177, 179, 209, 216, 217, 227, 229, 230, 129, 132, 133, 134, 136, 146, 154, 156, 160, 163, 164, 169, 170,
     173, 178, 181, 185, 186, 187, 189, 190, 196, 198, 228, 232, 233, 1,   135, 137, 138, 139, 140, 141, 143, 147,
     149, 150, 151, 152, 155, 157, 158, 165, 166, 168, 174, 175, 180, 182, 183, 188, 191, 197, 231, 239, 9,   142,
     144, 145, 148, 159, 171, 206, 215, 225, 236, 237, 199, 207, 234, 235, 192, 193, 200, 201, 202, 205, 210, 213,
     218, 219, 238, 240, 242, 243, 255, 203, 204, 211, 212, 214, 221, 222, 223, 241, 244, 245, 246, 247, 248, 250,
     251, 252, 253, 254, 2,   3,   4,   5,   6,   7,   8,   11,  12,  14,  15,  16,  17,  18,  19,  20,  21,  23,
     24,  25,  26,  27,  28,  29,  30,  31,  127, 220, 249, 10,  13,  22}};
inline constexpr unsigned longest_code = 30;

/** @brief The codes of all characters. */
struct code_table {
  array<std::uint32_t, 256> codes{};
};
constexpr code_table make_codes() noexcept {
  code_table t;
  std::uint32_t code = 0;
  std::size_t next = 0;
  for (std::size_t length = 1; length <= longest_code; ++length) {
    code <<= 1U;
    for (std::size_t i = 0; i < of_length[length] && next < 256; ++i) {
      t.codes[by_code[next]] = code;
      ++code;
      ++next;
    }
  }
  return t;
}
inline constexpr code_table codes = make_codes();

/** @brief What both sides know from the beginning (RFC 7541, appendix A). */
inline constexpr array<http::header, 61> known{{{":authority", ""},
                                                {":method", "GET"},
                                                {":method", "POST"},
                                                {":path", "/"},
                                                {":path", "/index.html"},
                                                {":scheme", "http"},
                                                {":scheme", "https"},
                                                {":status", "200"},
                                                {":status", "204"},
                                                {":status", "206"},
                                                {":status", "304"},
                                                {":status", "400"},
                                                {":status", "404"},
                                                {":status", "500"},
                                                {"accept-charset", ""},
                                                {"accept-encoding", "gzip, deflate"},
                                                {"accept-language", ""},
                                                {"accept-ranges", ""},
                                                {"accept", ""},
                                                {"access-control-allow-origin", ""},
                                                {"age", ""},
                                                {"allow", ""},
                                                {"authorization", ""},
                                                {"cache-control", ""},
                                                {"content-disposition", ""},
                                                {"content-encoding", ""},
                                                {"content-language", ""},
                                                {"content-length", ""},
                                                {"content-location", ""},
                                                {"content-range", ""},
                                                {"content-type", ""},
                                                {"cookie", ""},
                                                {"date", ""},
                                                {"etag", ""},
                                                {"expect", ""},
                                                {"expires", ""},
                                                {"from", ""},
                                                {"host", ""},
                                                {"if-match", ""},
                                                {"if-modified-since", ""},
                                                {"if-none-match", ""},
                                                {"if-range", ""},
                                                {"if-unmodified-since", ""},
                                                {"last-modified", ""},
                                                {"link", ""},
                                                {"location", ""},
                                                {"max-forwards", ""},
                                                {"proxy-authenticate", ""},
                                                {"proxy-authorization", ""},
                                                {"range", ""},
                                                {"referer", ""},
                                                {"refresh", ""},
                                                {"retry-after", ""},
                                                {"server", ""},
                                                {"set-cookie", ""},
                                                {"strict-transport-security", ""},
                                                {"transfer-encoding", ""},
                                                {"user-agent", ""},
                                                {"vary", ""},
                                                {"via", ""},
                                                {"www-authenticate", ""}}};

/** @brief A number of which the first byte has @p bits, below what @p first says. */
[[nodiscard]] inline result<void> write_number(byte_writer &to, std::uint8_t first, unsigned bits,
                                               std::uint64_t v) noexcept {
  const std::uint64_t most = (std::uint64_t{1} << bits) - 1U;
  if (v < most) {
    return to.try_write_u8(static_cast<std::uint8_t>(first | v));
  }
  RELOCO_RETURN_IF_ERROR(to.try_write_u8(static_cast<std::uint8_t>(first | most)));
  v -= most;
  while (v >= 128) {
    RELOCO_RETURN_IF_ERROR(to.try_write_u8(static_cast<std::uint8_t>(0x80U | (v & 0x7FU))));
    v >>= 7U;
  }
  return to.try_write_u8(static_cast<std::uint8_t>(v));
}
[[nodiscard]] inline result<std::uint64_t> read_number(byte_reader &from, std::uint8_t first, unsigned bits) noexcept {
  const std::uint64_t most = (std::uint64_t{1} << bits) - 1U;
  std::uint64_t v = first & most;
  if (v < most) {
    return v;
  }
  for (unsigned shift = 0; shift < 28; shift += 7) { // nothing here is larger
    RELOCO_ASSIGN_OR_RETURN(const std::uint8_t more, from.try_read_u8());
    v += std::uint64_t{more & 0x7FU} << shift;
    if ((more & 0x80U) == 0) {
      return v;
    }
  }
  return reloco::unexpected(error::bad_message);
}

/** @brief Text after a number with @p bits of the first byte, of which the bit before them says that it has a code; the
 * others are those of @p first. */
[[nodiscard]] inline result<void> write_text(byte_writer &to, string_view text, std::uint8_t first = 0,
                                             unsigned bits = 7) noexcept {
  const std::size_t size = huffman_size(text);
  if (size < text.size()) {
    RELOCO_RETURN_IF_ERROR(write_number(to, static_cast<std::uint8_t>(first | 1U << bits), bits, size));
    return huffman_encode(text, to);
  }
  RELOCO_RETURN_IF_ERROR(write_number(to, first, bits, text.size()));
  return to.try_write_bytes(text.as_bytes());
}

/** @brief Room for text, from which one piece after the other is taken. */
class RELOCO_POINTER text_room {
public:
  explicit text_room(span<char> room RELOCO_LIFETIMEBOUND) noexcept : room_(room) {}
  [[nodiscard]] result<string_view> copy(string_view text) noexcept {
    if (text.size() > room_.size() - used_) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    room_.subspan(used_).first(text.size()).copy_from(text.as_span());
    return take(text.size());
  }
  [[nodiscard]] result<string_view> read(byte_reader &from) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::uint8_t first, from.try_read_u8());
    return read(from, first, 7);
  }
  /** @brief Of the first byte the lowest @p bits belong to the size. */
  [[nodiscard]] result<string_view> read(byte_reader &from, std::uint8_t first, unsigned bits) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::uint64_t size, read_number(from, first, bits));
    if (size > from.remaining()) {
      return reloco::unexpected(error::bad_message);
    }
    RELOCO_ASSIGN_OR_RETURN(const auto bytes, from.try_read_bytes(static_cast<std::size_t>(size)));
    if ((static_cast<unsigned>(first) >> bits & 1U) == 0) {
      return copy(string_view::from_bytes(bytes));
    }
    RELOCO_ASSIGN_OR_RETURN(const std::size_t n, huffman_decode(bytes, room_.subspan(used_)));
    return take(n);
  }

private:
  [[nodiscard]] string_view take(std::size_t n) noexcept {
    const span<const char> text = room_.subspan(used_).first(n);
    used_ += n;
    return string_view(text);
  }
  span<char> room_;
  std::size_t used_{0};
};

} // namespace detail

RELOCO_API std::size_t huffman_size(string_view text) noexcept {
  std::uint64_t bits = 7;
  for (const char c : text) {
    bits += detail::code_lengths[static_cast<std::uint8_t>(c)];
  }
  return static_cast<std::size_t>(bits / 8U);
}
RELOCO_API result<void> huffman_encode(string_view text, byte_writer &to) noexcept {
  std::uint64_t pending = 0;
  unsigned bits = 0; // of those
  for (const char c : text) {
    const auto at = static_cast<std::uint8_t>(c);
    pending = pending << detail::code_lengths[at] | detail::codes.codes[at];
    bits += detail::code_lengths[at];
    while (bits >= 8) {
      bits -= 8;
      RELOCO_RETURN_IF_ERROR(to.try_write_u8(static_cast<std::uint8_t>(pending >> bits & 0xFFU)));
    }
  }
  if (bits != 0) { // filled up with ones
    const std::uint64_t last = (pending << (8U - bits)) | (0xFFU >> bits);
    return to.try_write_u8(static_cast<std::uint8_t>(last & 0xFFU));
  }
  return {};
}
RELOCO_API result<std::size_t> huffman_decode(span<const std::byte> code, span<char> out) noexcept {
  std::uint64_t pending = 0; // the bits that were not used yet are its lowest
  unsigned bits = 0;
  std::size_t in = 0;
  std::size_t size = 0;
  for (;;) {
    while (bits <= 56 && in < code.size()) {
      pending = pending << 8U | std::to_integer<std::uint64_t>(code[in]);
      bits += 8;
      ++in;
    }
    std::uint32_t first = 0; // the first code of this length, and what comes before its character
    std::size_t before = 0;
    unsigned length = 0;
    bool found = false;
    while (!found && length < bits && length < detail::longest_code) {
      ++length;
      first = length == 1 ? 0 : (first + detail::of_length[length - 1U]) << 1U;
      before += length == 1 ? 0U : detail::of_length[length - 1U];
      const auto seen = static_cast<std::uint32_t>(pending >> (bits - length) & ((std::uint64_t{1} << length) - 1U));
      if (seen - first < detail::of_length[length] && seen >= first) {
        before += seen - first;
        found = true;
      }
    }
    if (!found) { // the end: less than a byte, all ones
      const bool filled = bits < 8 && (pending & ((1U << bits) - 1U)) == (1U << bits) - 1U;
      return filled ? result<std::size_t>(size) : reloco::unexpected(error::bad_message);
    }
    if (before >= detail::by_code.size()) {
      return reloco::unexpected(error::bad_message); // the end of the text may not be in it
    }
    if (size == out.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    out[size] = static_cast<char>(detail::by_code[before]);
    ++size;
    bits -= length;
  }
}

// Each entry is its name, its value, and the lengths of both in two bytes each: so one gets from the newest to older
// ones. That is less than the 32 bytes that HPACK counts for it, so what may be remembered always has room.

RELOCO_API http::header table::last_before(std::size_t end) const noexcept {
  const auto length = [&](std::size_t at) noexcept {
    return std::to_integer<std::size_t>(room_[at]) << 8U | std::to_integer<std::size_t>(room_[at + 1U]);
  };
  const std::size_t name = length(end - 4U);
  const std::size_t value = length(end - 2U);
  const span<const std::byte> text = span<const std::byte>(room_).subspan(end - tail - name - value);
  return {string_view::from_bytes(text.first(name)), string_view::from_bytes(text.subspan(name).first(value))};
}
RELOCO_API void table::make_room(std::size_t size) noexcept {
  while (count_ != 0 && (size_ > limit_ || size > limit_ - size_)) {
    // The oldest one is found from the newest.
    std::size_t end = end_;
    std::size_t oldest = 0;
    for (std::size_t i = 0; i < count_; ++i) {
      const http::header h = last_before(end);
      oldest = h.name.size() + h.value.size();
      end -= oldest + tail;
    }
    begin_ += oldest + tail;
    size_ -= oldest + 32U;
    --count_;
  }
}
RELOCO_API void table::set_limit(std::size_t limit) noexcept {
  limit_ = std::min(limit, room_.size());
  make_room(0);
}
RELOCO_API optional<http::header> table::find(std::uint64_t number) const noexcept {
  if (number == 0) {
    return nullopt;
  }
  if (number <= detail::known.size()) {
    return detail::known[static_cast<std::size_t>(number - 1U)];
  }
  if (number - detail::known.size() > count_) {
    return nullopt;
  }
  std::size_t end = end_;
  for (std::uint64_t i = number - detail::known.size() - 1U; i != 0; --i) {
    const http::header h = last_before(end);
    end -= h.name.size() + h.value.size() + tail;
  }
  return last_before(end);
}
RELOCO_API void table::add(const http::header &h) noexcept {
  const std::size_t text = h.name.size() + h.value.size();
  if (text + 32U > limit_ || h.name.size() > 0xFFFF || h.value.size() > 0xFFFF) {
    begin_ = 0;
    end_ = 0;
    count_ = 0;
    size_ = 0;
    return;
  }
  make_room(text + 32U);
  if (room_.size() - end_ < text + tail) {
    for (std::size_t i = begin_; i < end_; ++i) {
      room_[i - begin_] = room_[i];
    }
    end_ -= begin_;
    begin_ = 0;
  }
  byte_writer w(room_.subspan(end_));
  const bool ok = w.try_write_bytes(h.name.as_bytes()) && w.try_write_bytes(h.value.as_bytes()) &&
                  w.try_write_be(static_cast<std::uint16_t>(h.name.size())) &&
                  w.try_write_be(static_cast<std::uint16_t>(h.value.size()));
  RELOCO_ASSERT(ok, "hpack: an entry counts 32 bytes more than its text");
  end_ += text + tail;
  size_ += text + 32U;
  ++count_;
}
RELOCO_API table::match table::look_up(const http::header &h) const noexcept {
  match best;
  for (std::uint32_t i = 0; i < detail::known.size(); ++i) {
    const http::header k = detail::known[i];
    if (k.name == h.name) {
      if (k.value == h.value) {
        return {i + 1U, true};
      }
      if (best.number == 0) {
        best.number = i + 1U;
      }
    }
  }
  std::size_t end = end_;
  for (std::uint32_t i = 0; i < count_; ++i) {
    const http::header k = last_before(end);
    if (k.name == h.name) {
      const auto number = static_cast<std::uint32_t>(detail::known.size()) + i + 1U;
      if (k.value == h.value) {
        return {number, true};
      }
      if (best.number == 0) {
        best.number = number;
      }
    }
    end -= k.name.size() + k.value.size() + tail;
  }
  return best;
}

RELOCO_API result<http::header_list> decoder::decode(span<const std::byte> block, span<char> text,
                                                     span<http::header> list) noexcept {
  const auto count = read_all(block, text, list);
  if (!count) {
    return reloco::unexpected(count.error() == error::capacity_exceeded ? count.error() : error::bad_message);
  }
  return http::header_list(list.first(*count));
}
RELOCO_API result<std::size_t> decoder::read_all(span<const std::byte> block, span<char> text,
                                                 span<http::header> list) noexcept {
  detail::text_room room(text);
  byte_reader in(block);
  std::size_t count = 0;
  while (!in.at_end()) {
    RELOCO_ASSIGN_OR_RETURN(const std::uint8_t first, in.try_read_u8());
    if ((first & 0xE0U) == 0x20U) { // another size of the table: only at the beginning
      RELOCO_ASSIGN_OR_RETURN(const std::uint64_t size, detail::read_number(in, first, 5));
      if (count != 0 || size > allowed_) {
        return reloco::unexpected(error::bad_message);
      }
      table_.set_limit(static_cast<std::size_t>(size));
      continue;
    }
    if (count == list.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const bool whole = (first & 0x80U) != 0;
    const bool remember = (first & 0xC0U) == 0x40U;
    RELOCO_ASSIGN_OR_RETURN(const std::uint64_t number, detail::read_number(in, first, whole ? 7 : remember ? 6 : 4));
    http::header h;
    if (number != 0) {
      const auto known = table_.find(number);
      if (!known.has_value()) {
        return reloco::unexpected(error::bad_message);
      }
      RELOCO_ASSIGN_OR_RETURN(h.name, room.copy(known->name)); // the table may move when something is added
      if (whole) {
        RELOCO_ASSIGN_OR_RETURN(h.value, room.copy(known->value));
      }
    } else if (whole) {
      return reloco::unexpected(error::bad_message);
    } else {
      RELOCO_ASSIGN_OR_RETURN(h.name, room.read(in));
    }
    if (!whole) {
      RELOCO_ASSIGN_OR_RETURN(h.value, room.read(in));
      if (remember) {
        table_.add(h);
      }
    }
    list[count] = h;
    ++count;
  }
  return count;
}

RELOCO_API result<void> encoder::begin(byte_writer &to) noexcept {
  if (!changed_) {
    return {};
  }
  if (lowest_ < table_.limit()) { // it was less for a while: the other side has to forget as much
    RELOCO_RETURN_IF_ERROR(detail::write_number(to, 0x20, 5, lowest_));
  }
  RELOCO_RETURN_IF_ERROR(detail::write_number(to, 0x20, 5, table_.limit()));
  told_ = table_.limit();
  lowest_ = told_;
  changed_ = false;
  return {};
}
RELOCO_API result<void> encoder::add(byte_writer &to, const http::header &h) noexcept {
  const table::match m = table_.look_up(h);
  if (m.whole) {
    return detail::write_number(to, 0x80, 7, m.number);
  }
  const bool secret =
      h.name == "authorization" || h.name == "cookie" || h.name == "set-cookie" || h.name == "proxy-authorization";
  // What is different each time would only push out what is not.
  const bool once = h.name == ":path" || h.name == "content-length" || h.name == "etag" || h.name == "content-range";
  const bool remember = !secret && !once && h.name.size() + h.value.size() + 32U <= table_.limit() / 2U;
  RELOCO_RETURN_IF_ERROR(detail::write_number(to, remember ? 0x40 : secret ? 0x10 : 0, remember ? 6 : 4, m.number));
  if (m.number == 0) {
    RELOCO_RETURN_IF_ERROR(detail::write_text(to, h.name));
  }
  RELOCO_RETURN_IF_ERROR(detail::write_text(to, h.value));
  if (remember) {
    table_.add(h);
  }
  return {};
}

} // namespace hpack
