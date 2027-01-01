// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file zstd.ipp
 * @brief Out-of-line bodies for `zstd.hpp`. Included from there inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail::zstd {

inline constexpr std::uint32_t magic = 0xFD2FB528U;
inline constexpr std::uint32_t skippable_magic = 0x184D2A50U; // to ...5F
inline constexpr std::uint32_t dictionary_magic = 0xEC30A437U;
inline constexpr std::size_t max_block = std::size_t{128} * 1024;

[[nodiscard]] inline std::uint64_t load_le(span<const std::byte> in, std::size_t at, std::size_t size) noexcept {
  std::uint64_t v = 0;
  for (std::size_t i = 0; i < size; ++i) {
    v |= std::to_integer<std::uint64_t>(in[at + i]) << (8U * i);
  }
  return v;
}
[[nodiscard]] constexpr unsigned highest_bit(std::uint32_t v) noexcept {
  unsigned n = 0;
  while (v > 1) {
    v >>= 1U;
    ++n;
  }
  return n;
}

/** @brief Reads bits from the end of its bytes to the beginning, as zstd writes them. */
class RELOCO_POINTER backward_bits {
public:
  /** @brief The last byte has a 1 above the last bits. */
  [[nodiscard]] static optional<backward_bits> open(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
    if (in.empty() || in[in.size() - 1U] == std::byte{0}) {
      return nullopt;
    }
    return backward_bits(in, 8 * (in.size() - 1U) + highest_bit(std::to_integer<std::uint32_t>(in[in.size() - 1U])));
  }
  /** @brief The next @p n bits, 32 at most, with zeros for those that are missing. */
  [[nodiscard]] std::uint32_t peek(unsigned n) const noexcept {
    if (left_ >= n) {
      return bits_at(left_ - n, n);
    }
    return left_ == 0 ? 0 : bits_at(0, static_cast<unsigned>(left_)) << (n - left_);
  }
  void skip(unsigned n) noexcept {
    missing_ = missing_ || n > left_;
    left_ -= n > left_ ? left_ : n;
  }
  [[nodiscard]] std::uint32_t read(unsigned n) noexcept {
    const std::uint32_t v = peek(n);
    skip(n);
    return v;
  }
  /** @brief All were read, and no more than all. */
  [[nodiscard]] bool finished() const noexcept { return left_ == 0 && !missing_; }
  /** @brief More were read than there are. */
  [[nodiscard]] bool missing() const noexcept { return missing_; }

private:
  backward_bits(span<const std::byte> in RELOCO_LIFETIMEBOUND, std::size_t left) noexcept : in_(in), left_(left) {}
  [[nodiscard]] std::uint32_t bits_at(std::size_t at, unsigned n) const noexcept {
    const std::size_t first = at / 8U;
    const std::size_t have = in_.size() - first;
    const std::uint64_t v = load_le(in_, first, have < 5 ? have : 5); // 32 bits that begin anywhere in a byte
    return static_cast<std::uint32_t>(v >> (at % 8U) & ((std::uint64_t{1} << n) - 1U));
  }

  span<const std::byte> in_;
  std::size_t left_;
  bool missing_{false};
};

/** @brief Bits from the beginning on, as the tables of codes have them. */
class RELOCO_POINTER forward_bits {
public:
  explicit forward_bits(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : in_(in) {}
  /** @brief The next @p n bits, 16 at most; that there are not so many is said by `missing`. */
  [[nodiscard]] std::uint32_t read(unsigned n) noexcept {
    const std::size_t first = at_ / 8U;
    const std::size_t have = first < in_.size() ? in_.size() - first : 0;
    const std::uint64_t v = load_le(in_, have != 0 ? first : 0, have < 4 ? have : 4);
    const auto shift = static_cast<unsigned>(at_ % 8U);
    at_ += n;
    return static_cast<std::uint32_t>(v >> shift & ((1U << n) - 1U));
  }
  /** @brief The last bit was not needed. */
  void give_back() noexcept { --at_; }
  [[nodiscard]] bool missing() const noexcept { return at_ > 8U * in_.size(); }
  /** @brief How many bytes were begun. */
  [[nodiscard]] std::size_t used() const noexcept { return (at_ + 7U) / 8U; }

private:
  span<const std::byte> in_;
  std::size_t at_{0};
};

/** @brief How the codes for lengths become numbers: a base, and so many bits more. */
struct length_code {
  std::uint32_t base;
  std::uint8_t bits;
};
inline constexpr array<length_code, 20> larger_literal_lengths{
    length_code{16, 1},    length_code{18, 1},     length_code{20, 1},     length_code{22, 1},
    length_code{24, 2},    length_code{28, 2},     length_code{32, 3},     length_code{40, 3},
    length_code{48, 4},    length_code{64, 6},     length_code{128, 7},    length_code{256, 8},
    length_code{512, 9},   length_code{1024, 10},  length_code{2048, 11},  length_code{4096, 12},
    length_code{8192, 13}, length_code{16384, 14}, length_code{32768, 15}, length_code{65536, 16}};
[[nodiscard]] constexpr length_code literal_length_of(std::uint8_t code) noexcept {
  return code < 16 ? length_code{code, 0} : larger_literal_lengths[code - 16U];
}
inline constexpr array<length_code, 21> larger_match_lengths{
    length_code{35, 1},    length_code{37, 1},    length_code{39, 1},    length_code{41, 1},     length_code{43, 2},
    length_code{47, 2},    length_code{51, 3},    length_code{59, 3},    length_code{67, 4},     length_code{83, 4},
    length_code{99, 5},    length_code{131, 7},   length_code{259, 8},   length_code{515, 9},    length_code{1027, 10},
    length_code{2051, 11}, length_code{4099, 12}, length_code{8195, 13}, length_code{16387, 14}, length_code{32771, 15},
    length_code{65539, 16}};
[[nodiscard]] constexpr length_code match_length_of(std::uint8_t code) noexcept {
  return code < 32 ? length_code{code + 3U, 0} : larger_match_lengths[code - 32U];
}
inline constexpr unsigned max_literal_code = 35;
inline constexpr unsigned max_match_code = 52;
inline constexpr unsigned max_offset_code = 31;

inline constexpr array<std::int8_t, 36> usual_literal_lengths{4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1,  1,  2,  2,
                                                              2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1};
inline constexpr array<std::int8_t, 53> usual_match_lengths{1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1,  1,  1,  1,  1,  1,  1, 1,
                                                            1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  1,  1,  1,  1,  1,  1, 1,
                                                            1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1};
inline constexpr array<std::int8_t, 29> usual_offsets{1, 1, 1, 1, 1, 1, 2, 2, 2, 1,  1,  1,  1,  1, 1,
                                                      1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1};

[[nodiscard]] inline result<void> damaged() noexcept { return reloco::unexpected(error::bad_message); }

RELOCO_API result<std::size_t> code_reader::read_counts(span<const std::byte> in, unsigned max_log, unsigned max_symbol,
                                                        unsigned &log, std::size_t &symbols) noexcept {
  forward_bits bits(in);
  log = bits.read(4) + 5U;
  if (log > max_log) {
    return reloco::unexpected(error::bad_message);
  }
  std::uint32_t left = 1U << log;
  symbols = 0;
  while (left != 0) {
    if (symbols > max_symbol || bits.missing()) {
      return reloco::unexpected(error::bad_message);
    }
    // A number up to `left` + 1; the smaller ones take a bit less.
    const unsigned n = highest_bit(left + 1U) + 1U;
    std::uint32_t v = bits.read(n);
    const std::uint32_t mask = (1U << (n - 1U)) - 1U;
    const std::uint32_t short_below = (1U << n) - 2U - left;
    if ((v & mask) < short_below) {
      bits.give_back();
      v &= mask;
    } else if (v > mask) {
      v -= short_below;
    }
    const std::int32_t share = static_cast<std::int32_t>(v) - 1;
    counts[symbols] = static_cast<std::int16_t>(share);
    ++symbols;
    left -= share < 0 ? 1U : static_cast<std::uint32_t>(share);
    if (share == 0) { // and how many more zeros there are
      std::uint32_t more = 0;
      do {
        more = bits.read(2);
        if (saturating_sum(symbols, more) > saturating_sum(max_symbol, 1U) || bits.missing()) {
          return reloco::unexpected(error::bad_message);
        }
        for (std::uint32_t i = 0; i < more; ++i) {
          counts[symbols] = 0;
          ++symbols;
        }
      } while (more == 3);
    }
  }
  if (bits.missing()) {
    return reloco::unexpected(error::bad_message);
  }
  return bits.used();
}

RELOCO_API result<void> code_reader::make_table(counts_type &counts, span<fse_entry> entries, unsigned log,
                                                std::size_t symbols) noexcept {
  const std::size_t size = std::size_t{1} << log;
  std::size_t high = size;
  for (std::size_t s = 0; s < symbols; ++s) {
    if (counts[s] == -1) { // less than one: a place at the end
      if (high == 0) {
        return damaged();
      }
      --high;
      entries[high].symbol = static_cast<std::uint8_t>(s);
      counts[s] = 1;
    } else {
      counts[s] = static_cast<std::int16_t>(-counts[s]); // those still have to be placed
    }
  }
  const std::size_t step = (size >> 1U) + (size >> 3U) + 3U;
  std::size_t at = 0;
  for (std::size_t s = 0; s < symbols; ++s) {
    if (counts[s] >= 0) {
      continue;
    }
    counts[s] = static_cast<std::int16_t>(-counts[s]);
    for (std::int16_t i = 0; i < counts[s]; ++i) {
      entries[at].symbol = static_cast<std::uint8_t>(s);
      do {
        at = (at + step) & (size - 1U);
      } while (at >= high && high != 0);
    }
  }
  if (at != 0) {
    return damaged();
  }
  for (std::size_t i = 0; i < size; ++i) {
    fse_entry &e = entries[i];
    const auto next = static_cast<std::uint32_t>(counts[e.symbol]);
    ++counts[e.symbol];
    e.bits = static_cast<std::uint8_t>(log - highest_bit(next));
    e.base = static_cast<std::uint16_t>((next << e.bits) - size);
  }
  return {};
}

RELOCO_API result<std::size_t> code_reader::read_weights(span<const std::byte> in) noexcept {
  // Compressed with an FSE code; two states take turns.
  unsigned log = 0;
  std::size_t symbols = 0;
  const auto n = read_counts(in, 6, 255, log, symbols);
  if (!n) {
    return n;
  }
  RELOCO_RETURN_IF_ERROR(make_table(counts, weight_codes_.entries.as_span(), log, symbols));
  auto bits = backward_bits::open(in.subspan(*n));
  if (!bits.has_value()) {
    return reloco::unexpected(error::bad_message);
  }
  std::size_t now = bits->read(log);
  std::size_t after = bits->read(log);
  std::size_t count = 0;
  if (bits->missing()) {
    return reloco::unexpected(error::bad_message);
  }
  for (;;) {
    if (count > 253) { // with the last one that is not told, 255 at most
      return reloco::unexpected(error::bad_message);
    }
    const fse_entry e = weight_codes_.entries[now];
    weights[count] = e.symbol;
    ++count;
    now = std::size_t{e.base} + bits->read(e.bits);
    if (bits->missing()) { // the other state has one more
      weights[count] = weight_codes_.entries[after].symbol;
      return count + 1U;
    }
    const std::size_t other = after;
    after = now;
    now = other;
  }
}

RELOCO_API result<code_reader::huffman_info> code_reader::read_huffman(span<const std::byte> in) noexcept {
  if (in.empty()) {
    return reloco::unexpected(error::bad_message);
  }
  const auto head = std::to_integer<std::size_t>(in[0]);
  const std::size_t size = head < 128 ? head : (head - 126U) / 2U;
  if (in.size() - 1 < size) {
    return reloco::unexpected(error::bad_message);
  }
  std::size_t count = 0;
  if (head < 128) {
    const auto n = read_weights(in.subspan(1, size));
    if (!n) {
      return reloco::unexpected(n.error());
    }
    count = *n;
  } else {
    count = head - 127U;
    for (std::size_t i = 0; i < count; ++i) {
      weights[i] = std::to_integer<std::uint8_t>(i % 2U == 0 ? in[1 + i / 2U] >> 4U : in[1 + i / 2U] & std::byte{15});
    }
  }
  std::uint32_t sum = 0;
  for (std::size_t i = 0; i < count; ++i) {
    if (weights[i] > max_huffman_bits) {
      return reloco::unexpected(error::bad_message);
    }
    sum += weights[i] != 0 ? 1U << (weights[i] - 1U) : 0U;
  }
  if (sum == 0) {
    return reloco::unexpected(error::bad_message);
  }
  const unsigned log = (highest_bit(sum) & 31U) + 1U;
  if (log > max_huffman_bits) {
    return reloco::unexpected(error::bad_message);
  }
  const std::uint32_t rest = (1U << log) - sum; // is that of the last symbol, which has to fill it up
  if ((rest & (rest - 1U)) != 0) {
    return reloco::unexpected(error::bad_message);
  }
  weights[count] = static_cast<std::uint8_t>(highest_bit(rest) + 1U);
  ++count;
  return huffman_info{1 + size, count, log};
}

RELOCO_API dictionary_parts split_dictionary(span<const std::byte> in) noexcept {
  if (in.size() < 8 || load_le(in, 0, 4) != dictionary_magic) {
    return {nullopt, in};
  }
  return {static_cast<std::uint32_t>(load_le(in, 4, 4)), in.subspan(8)};
}

RELOCO_API result<array<std::uint32_t, 3>> dictionary_offsets(span<const std::byte> in, std::size_t content) noexcept {
  array<std::uint32_t, 3> offsets{};
  if (in.size() < 12) {
    return reloco::unexpected(error::bad_message);
  }
  for (std::size_t i = 0; i < offsets.size(); ++i) {
    offsets[i] = static_cast<std::uint32_t>(load_le(in, 4 * i, 4));
    if (offsets[i] == 0 || offsets[i] > content) {
      return reloco::unexpected(error::bad_message);
    }
  }
  return offsets;
}

} // namespace detail::zstd

RELOCO_API optional<std::uint32_t> zstd_dictionary_id(span<const std::byte> dictionary) noexcept {
  return detail::zstd::split_dictionary(dictionary).id;
}

RELOCO_API result<optional<zstd_frame_info>> zstd_read_header(span<const std::byte> in) noexcept {
  using detail::zstd::load_le;
  if (in.size() < 5) {
    return optional<zstd_frame_info>();
  }
  if (load_le(in, 0, 4) != detail::zstd::magic) {
    return reloco::unexpected(error::bad_message);
  }
  const auto flags = std::to_integer<unsigned>(in[4]);
  const bool single = (flags & 0x20U) != 0;
  if ((flags & 8U) != 0) { // reserved
    return reloco::unexpected(error::bad_message);
  }
  constexpr array<std::uint8_t, 4> id_sizes{0, 1, 2, 4};
  constexpr array<std::uint8_t, 4> content_sizes{0, 2, 4, 8};
  const std::size_t id_size = id_sizes[flags & 3U];
  const std::size_t content_size = flags >> 6U == 0 && single ? 1U : content_sizes[flags >> 6U];
  zstd_frame_info f;
  f.checksum = (flags & 4U) != 0;
  f.header_size = 5U + (single ? 0U : 1U) + id_size + content_size;
  if (in.size() < f.header_size) {
    return optional<zstd_frame_info>();
  }
  std::size_t at = 5;
  if (!single) {
    const auto w = std::to_integer<unsigned>(in[at]);
    const std::uint64_t base = std::uint64_t{1} << (10U + (w >> 3U));
    f.window = base + base / 8U * (w & 7U);
    ++at;
  }
  f.dictionary = static_cast<std::uint32_t>(load_le(in, at, id_size));
  at += id_size;
  if (content_size != 0) {
    f.content_size = load_le(in, at, content_size) + (content_size == 2 ? 256U : 0U);
  }
  if (single) {
    f.window = *f.content_size;
  }
  return optional<zstd_frame_info>(f);
}

RELOCO_API result<zstd_result> zstd_decoder::decompress(span<const std::byte> in, span<std::byte> out,
                                                        span<const std::byte> dictionary) noexcept {
  begin();
  whole_ = true;
  zstd_result all;
  result<void> status{};
  for (;;) {
    const auto step = next(in.subspan(all.consumed), out, dictionary);
    if (!step) {
      status = reloco::unexpected(step.error());
      break;
    }
    if (step->consumed == 0) {
      status = reloco::unexpected(error::bad_message); // cut off
      break;
    }
    all.consumed += step->consumed;
    all.produced += step->output.size();
    if (step->done) {
      break;
    }
  }
  begin();
  if (!status) {
    return reloco::unexpected(status.error());
  }
  return all;
}

RELOCO_API result<zstd_step> zstd_decoder::next(span<const std::byte> in, span<std::byte> window,
                                                span<const std::byte> dictionary) noexcept {
  switch (stage_) {
  case stage::header:
    return next_header(in, dictionary);
  case stage::block:
    return window.size() < at_ || dictionary.size() < dictionary_ ? reloco::unexpected(error::invalid_argument)
                                                                  : next_block(in, window, dictionary);
  default:
    return next_checksum(in);
  }
}

RELOCO_API result<zstd_step> zstd_decoder::next_header(span<const std::byte> in,
                                                       span<const std::byte> dictionary) noexcept {
  zstd_step step;
  if (in.size() < 8) {
    if (in.size() < 5 || (detail::zstd::load_le(in, 0, 4) & 0xFFFF'FFF0U) == detail::zstd::skippable_magic) {
      return step;
    }
  } else if ((detail::zstd::load_le(in, 0, 4) & 0xFFFF'FFF0U) == detail::zstd::skippable_magic) {
    const auto size = static_cast<std::size_t>(detail::zstd::load_le(in, 4, 4));
    if (in.size() - 8 >= size) { // all of it at once, as the next step has to begin somewhere that it knows
      step.consumed = 8 + size;
    }
    return step;
  }
  const auto f = zstd_read_header(in);
  if (!f) {
    return reloco::unexpected(f.error());
  }
  if (!f->has_value()) {
    return step;
  }
  if ((*f)->dictionary != 0 && zstd_dictionary_id(dictionary).value_or(0) != (*f)->dictionary) {
    return reloco::unexpected(error::unsupported_operation);
  }
  at_ = 0;
  reach_ = (*f)->window;
  block_max_ = static_cast<std::size_t>(reach_ < detail::zstd::max_block ? reach_ : detail::zstd::max_block);
  checksum_ = (*f)->checksum;
  expected_ = (*f)->content_size;
  produced_ = 0;
  hash_ = xxh64_hasher();
  repeated_ = {1, 4, 8};
  literal_lengths_.valid = offsets_.valid = match_lengths_.valid = huffman_.valid = false;
  RELOCO_RETURN_IF_ERROR(read_dictionary(dictionary));
  stage_ = stage::block;
  step.consumed = (*f)->header_size;
  return step;
}

RELOCO_API result<void> zstd_decoder::read_dictionary(span<const std::byte> in) noexcept {
  using namespace detail::zstd;
  const dictionary_parts parts = split_dictionary(in);
  dictionary_ = parts.rest.size();
  if (!parts.id) {
    return {};
  }
  span<const std::byte> rest = parts.rest;
  auto n = read_huffman_table(rest);
  if (!n) {
    return reloco::unexpected(n.error());
  }
  rest = rest.subspan(*n);
  n = read_table(codes_, rest, 2, offsets_, usual_offsets.as_span(), 5, max_offset_code);
  if (!n) {
    return reloco::unexpected(n.error());
  }
  rest = rest.subspan(*n);
  n = read_table(codes_, rest, 2, match_lengths_, usual_match_lengths.as_span(), 6, max_match_code);
  if (!n) {
    return reloco::unexpected(n.error());
  }
  rest = rest.subspan(*n);
  n = read_table(codes_, rest, 2, literal_lengths_, usual_literal_lengths.as_span(), 6, max_literal_code);
  if (!n) {
    return reloco::unexpected(n.error());
  }
  rest = rest.subspan(*n);
  dictionary_ = rest.size() < 12 ? 0 : rest.size() - 12U;
  const auto offsets = dictionary_offsets(rest, dictionary_);
  if (!offsets) {
    return reloco::unexpected(offsets.error());
  }
  repeated_ = *offsets;
  return {};
}

RELOCO_API void zstd_decoder::make_room(span<std::byte> window) noexcept {
  if (whole_ || window.size() - at_ >= block_max_ || at_ <= reach_) {
    return; // or there is no more, and what comes has to fit into what is left
  }
  const auto keep = static_cast<std::size_t>(reach_);
  const std::size_t from = at_ - keep;
  for (std::size_t i = 0; i < keep; ++i) {
    window[i] = window[from + i];
  }
  at_ = keep;
}

RELOCO_API result<zstd_step> zstd_decoder::next_block(span<const std::byte> in, span<std::byte> window,
                                                      span<const std::byte> dictionary) noexcept {
  zstd_step step;
  if (in.size() < 3) {
    return step;
  }
  const auto head = static_cast<std::uint32_t>(detail::zstd::load_le(in, 0, 3));
  const bool last = (head & 1U) != 0;
  const unsigned kind = head >> 1U & 3U;
  const std::size_t size = head >> 3U;
  if (kind == 3 || size > block_max_) {
    return reloco::unexpected(error::bad_message);
  }
  const std::size_t inside = kind == 1 ? 1 : size;
  if (in.size() - 3 < inside) {
    return step;
  }
  make_room(window);
  const span<const std::byte> body = in.subspan(3, inside);
  const std::size_t from = at_;
  if (kind == 2) {
    // No more than a block may have, so that a damaged one cannot fill the window.
    detail::zstd::sink out;
    const std::size_t free = window.size() - at_;
    out.room = window.first(at_ + (free < block_max_ ? free : block_max_));
    out.dictionary = dictionary.last(dictionary_);
    out.gone = produced_ - at_;
    out.at = at_;
    out.all = window.size();
    RELOCO_RETURN_IF_ERROR(read_block(body, out));
    at_ = out.at;
  } else {
    if (window.size() - at_ < size) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (kind == 0) {
      window.subspan(at_, size).copy_from(body);
    } else {
      window.subspan(at_, size).fill(body[0]);
    }
    at_ += size;
  }
  step.output = window.subspan(from, at_ - from);
  step.consumed = 3 + inside;
  produced_ += step.output.size();
  if (checksum_) {
    hash_.write(step.output);
  }
  if (last) {
    if (expected_.has_value() && *expected_ != produced_) {
      return reloco::unexpected(error::bad_message);
    }
    step.done = !checksum_;
    stage_ = checksum_ ? stage::checksum : stage::header;
  }
  return step;
}

RELOCO_API result<zstd_step> zstd_decoder::next_checksum(span<const std::byte> in) noexcept {
  zstd_step step;
  if (in.size() < 4) {
    return step;
  }
  if (detail::zstd::load_le(in, 0, 4) != (hash_.finish() & 0xFFFF'FFFFU)) {
    return reloco::unexpected(error::bad_message);
  }
  step.consumed = 4;
  step.done = true;
  stage_ = stage::header;
  return step;
}

RELOCO_API result<void> zstd_decoder::read_block(span<const std::byte> in, detail::zstd::sink &out) noexcept {
  const auto n = read_literals(in, out);
  return n ? read_sequences(in.subspan(*n), out) : reloco::unexpected(n.error());
}

// ---- literals -----------------------------------------------------------------------------------------------------

RELOCO_API result<std::size_t> zstd_decoder::read_literals(span<const std::byte> in, detail::zstd::sink &out) noexcept {
  if (in.empty()) {
    return reloco::unexpected(error::bad_message);
  }
  const auto first = std::to_integer<unsigned>(in[0]);
  const unsigned kind = first & 3U;
  const unsigned form = first >> 2U & 3U;
  // The sizes: of the literals, and of what they are made from.
  std::size_t head = kind < 2 ? ((form & 1U) == 0 ? 1U : form == 1 ? 2U : 3U) : (form < 2 ? 3U : form + 2U);
  if (in.size() < head) {
    return reloco::unexpected(error::bad_message);
  }
  const std::uint64_t sizes = detail::zstd::load_le(in, 0, head);
  std::size_t size = 0;
  std::size_t packed = 0;
  if (kind < 2) {
    size = static_cast<std::size_t>((form & 1U) == 0 ? sizes >> 3U : sizes >> 4U);
    packed = kind == 0 ? size : 1;
  } else {
    const unsigned bits = form < 2 ? 10 : form == 2 ? 14 : 18;
    const std::uint64_t mask = (std::uint64_t{1} << bits) - 1U;
    size = static_cast<std::size_t>(sizes >> 4U & mask);
    packed = static_cast<std::size_t>(sizes >> (4U + bits) & mask);
  }
  if (size > block_max_ || in.size() - head < packed) {
    return reloco::unexpected(error::bad_message);
  }
  if (size > out.room.size() - out.at) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  literals_ = size;
  span<const std::byte> body = in.subspan(head, packed);
  const span<std::byte> to = out.room.subspan(out.room.size() - size);
  if (kind == 0) {
    to.copy_from(body);
  } else if (kind == 1) {
    to.fill(body[0]);
  } else {
    if (kind == 2) {
      const auto n = read_huffman_table(body);
      if (!n) {
        return n;
      }
      body = body.subspan(*n);
    } else if (!huffman_.valid) {
      return reloco::unexpected(error::bad_message);
    }
    if (const auto r = read_streams(body, to, form != 0); !r) {
      return reloco::unexpected(r.error());
    }
  }
  return head + packed;
}

RELOCO_API result<std::size_t> zstd_decoder::read_huffman_table(span<const std::byte> in) noexcept {
  huffman_.valid = false;
  const auto h = codes_.read_huffman(in);
  if (!h) {
    return reloco::unexpected(h.error());
  }
  std::size_t at = 0;
  for (unsigned w = 1; w <= h->log; ++w) { // the longest codes come first
    for (std::size_t s = 0; s < h->count; ++s) {
      if (codes_.weights[s] == w) {
        const std::size_t places = std::size_t{1} << (w - 1U);
        huffman_.entries.as_span()
            .subspan(at, places)
            .fill({static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(h->log + 1U - w)});
        at += places;
      }
    }
  }
  huffman_.log = static_cast<std::uint8_t>(h->log);
  huffman_.valid = true;
  return h->used;
}

RELOCO_API result<void> zstd_decoder::read_streams(span<const std::byte> in, span<std::byte> out, bool four) noexcept {
  std::size_t at = four ? 6 : 0;
  if (in.size() < at) {
    return detail::zstd::damaged();
  }
  const std::size_t each = four ? (out.size() + 3U) / 4U : out.size();
  const std::size_t count = four ? 4 : 1;
  if (four && out.size() < 6) { // the last stream would have less than nothing
    return detail::zstd::damaged();
  }
  const unsigned log = huffman_.log;
  std::size_t from = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const bool last = i + 1U == count;
    const std::size_t size = last ? in.size() - at : static_cast<std::size_t>(detail::zstd::load_le(in, 2 * i, 2));
    if (in.size() - at < size) {
      return detail::zstd::damaged();
    }
    auto bits = detail::zstd::backward_bits::open(in.subspan(at, size));
    if (!bits.has_value()) {
      return detail::zstd::damaged();
    }
    const std::size_t end = last ? out.size() : from + each;
    for (; from < end; ++from) {
      const detail::zstd::huffman_entry e = huffman_.entries[bits->peek(log)];
      out[from] = static_cast<std::byte>(e.symbol);
      bits->skip(e.bits);
    }
    if (!bits->finished()) {
      return detail::zstd::damaged();
    }
    at += size;
  }
  return {};
}

// ---- FSE codes ----------------------------------------------------------------------------------------------------

template <unsigned MaxLog>
result<std::size_t> zstd_decoder::read_table(detail::zstd::code_reader &codes, span<const std::byte> in, unsigned mode,
                                             detail::zstd::fse_table<MaxLog> &table, span<const std::int8_t> usual,
                                             unsigned usual_log, unsigned max_symbol) noexcept {
  if (mode == 3) { // the one of the last block
    return table.valid ? result<std::size_t>(std::size_t{0}) : reloco::unexpected(error::bad_message);
  }
  table.valid = false;
  std::size_t used = 0;
  if (mode == 1) { // always the same one
    if (in.empty() || std::to_integer<unsigned>(in[0]) > max_symbol) {
      return reloco::unexpected(error::bad_message);
    }
    table.entries[0] = {0, std::to_integer<std::uint8_t>(in[0]), 0};
    table.log = 0;
    used = 1;
  } else {
    unsigned log = usual_log;
    std::size_t symbols = usual.size();
    if (mode == 0) {
      for (std::size_t s = 0; s < symbols; ++s) {
        codes.counts[s] = usual[s];
      }
    } else {
      const auto n = codes.read_counts(in, MaxLog, max_symbol, log, symbols);
      if (!n) {
        return n;
      }
      used = *n;
    }
    RELOCO_RETURN_IF_ERROR(detail::zstd::code_reader::make_table(codes.counts, table.entries.as_span(), log, symbols));
    table.log = static_cast<std::uint8_t>(log);
  }
  table.valid = true;
  return used;
}

// ---- sequences ----------------------------------------------------------------------------------------------------

RELOCO_API result<std::size_t> zstd_decoder::read_tables(span<const std::byte> in) noexcept {
  using namespace detail::zstd;
  if (in.empty() || (in[0] & std::byte{3}) != std::byte{0}) {
    return reloco::unexpected(error::bad_message);
  }
  const auto modes = std::to_integer<unsigned>(in[0]);
  span<const std::byte> rest = in.subspan(1);
  auto n =
      read_table(codes_, rest, modes >> 6U, literal_lengths_, usual_literal_lengths.as_span(), 6, max_literal_code);
  if (!n) {
    return reloco::unexpected(n.error());
  }
  rest = rest.subspan(*n);
  n = read_table(codes_, rest, modes >> 4U & 3U, offsets_, usual_offsets.as_span(), 5, max_offset_code);
  if (!n) {
    return reloco::unexpected(n.error());
  }
  rest = rest.subspan(*n);
  n = read_table(codes_, rest, modes >> 2U & 3U, match_lengths_, usual_match_lengths.as_span(), 6, max_match_code);
  if (!n) {
    return reloco::unexpected(n.error());
  }
  return in.size() - rest.size() + *n;
}

RELOCO_API result<void> zstd_decoder::run_sequences(span<const std::byte> in, std::size_t count,
                                                    detail::zstd::sink &out) noexcept {
  using namespace detail::zstd;
  auto bits = backward_bits::open(in);
  if (!bits.has_value()) {
    return damaged();
  }
  std::size_t literal_state = bits->read(literal_lengths_.log);
  std::size_t offset_state = bits->read(offsets_.log);
  std::size_t match_state = bits->read(match_lengths_.log);
  for (std::size_t i = 0; i < count; ++i) {
    const fse_entry of = offsets_.entries[offset_state];
    const fse_entry ml = match_lengths_.entries[match_state];
    const fse_entry ll = literal_lengths_.entries[literal_state];
    const std::uint64_t distance = saturating_sum(std::uint64_t{1} << of.symbol, bits->read(of.symbol));
    const length_code m = match_length_of(ml.symbol);
    const std::size_t match = std::size_t{m.base} + bits->read(m.bits);
    const length_code l = literal_length_of(ll.symbol);
    const std::size_t literals = std::size_t{l.base} + bits->read(l.bits);
    if (i + 1U != count) {
      literal_state = std::size_t{ll.base} + bits->read(ll.bits);
      match_state = std::size_t{ml.base} + bits->read(ml.bits);
      offset_state = std::size_t{of.base} + bits->read(of.bits);
    }
    if (bits->missing()) {
      return damaged();
    }

    std::uint64_t offset = distance - 3U;
    if (distance <= 3) { // one of the last three; without literals between, the first makes no sense
      const auto which = static_cast<std::size_t>(distance - 1U) + (literals == 0 ? 1U : 0U);
      offset = which < 3 ? repeated_[which] : repeated_[0] - 1U;
      if (which >= 2) {
        repeated_[2] = repeated_[1];
      }
      if (which >= 1) {
        repeated_[1] = repeated_[0];
      }
    } else {
      repeated_[2] = repeated_[1];
      repeated_[1] = repeated_[0];
    }
    repeated_[0] = static_cast<std::uint32_t>(offset);

    // The literals that are left are at the end of the room, so what is written may not reach them.
    if (literals > literals_) {
      return damaged();
    }
    const std::size_t source = out.room.size() - literals_;
    if (match > source - out.at) {
      return reloco::unexpected(out.room.size() == out.all ? error::capacity_exceeded : error::bad_message);
    }
    for (std::size_t k = 0; k < literals; ++k) { // forwards, as the two may overlap
      out.room[out.at + k] = out.room[source + k];
    }
    out.at += literals;
    literals_ -= literals;
    if (offset == 0) {
      return damaged();
    }
    std::size_t copied = 0;
    if (offset > out.at) { // it begins in the dictionary, which can be used as long as the window would reach it
      const std::uint64_t before = offset - out.at;
      if (out.gone != 0 || out.at > reach_ || before > out.dictionary.size()) {
        return damaged();
      }
      const auto from = static_cast<std::size_t>(before);
      copied = match < from ? match : from;
      out.room.subspan(out.at, copied).copy_from(out.dictionary.subspan(out.dictionary.size() - from, copied));
      out.at += copied;
    } else if (offset > reach_) {
      return damaged();
    }
    if (copied != match) {
      const std::size_t back = out.at - static_cast<std::size_t>(offset);
      for (std::size_t k = 0; k < match - copied; ++k) { // forwards, as a match may repeat itself
        out.room[out.at + k] = out.room[back + k];
      }
      out.at += match - copied;
    }
  }
  if (!bits->finished()) {
    return damaged();
  }
  return {};
}

RELOCO_API result<void> zstd_decoder::read_sequences(span<const std::byte> in, detail::zstd::sink &out) noexcept {
  using namespace detail::zstd;
  if (in.empty()) {
    return damaged();
  }
  const auto first = std::to_integer<std::size_t>(in[0]);
  const std::size_t head = first < 128 ? 1 : first < 255 ? 2 : 3;
  if (in.size() < head) {
    return damaged();
  }
  const std::size_t count = first < 128   ? first
                            : first < 255 ? ((first - 128U) << 8U) + std::to_integer<std::size_t>(in[1])
                                          : static_cast<std::size_t>(load_le(in, 1, 2)) + 0x7F00U;
  span<const std::byte> rest = in.subspan(head);
  if (count != 0) {
    const auto n = read_tables(rest);
    if (!n) {
      return reloco::unexpected(n.error());
    }
    RELOCO_RETURN_IF_ERROR(run_sequences(rest.subspan(*n), count, out));
  } else if (!rest.empty()) {
    return damaged();
  }
  const std::size_t source = out.room.size() - literals_;
  for (std::size_t k = 0; k < literals_; ++k) {
    out.room[out.at + k] = out.room[source + k];
  }
  out.at += literals_;
  literals_ = 0;
  return {};
}
