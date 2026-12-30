// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file inflate.ipp
 * @brief Out-of-line bodies for `inflate.hpp`: the DEFLATE decoder and the zlib/gzip containers. Included from
 * `inflate.hpp` inside `namespace reloco`, guarded on `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see
 * `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail {

template <std::size_t Symbols, unsigned FastBits>
int inflate_huffman<Symbols, FastBits>::build(const array<std::uint8_t, 320> &lengths, std::size_t offset,
                                              std::size_t n) noexcept {
  count = {};
  for (std::size_t s = 0; s < n; ++s) {
    ++count[lengths[offset + s]];
  }
  if (count[0] == n) {
    fast = {};
    return 1; // no codes: incomplete, and any decode fails
  }
  int left = 1;
  for (unsigned len = 1; len <= inflate_max_bits; ++len) {
    left <<= 1;
    left -= count[len];
    if (left < 0) {
      return -1;
    }
  }
  array<std::uint16_t, inflate_max_bits + 1> offs{};
  for (unsigned len = 1; len < inflate_max_bits; ++len) {
    offs[len + 1] = static_cast<std::uint16_t>(offs[len] + count[len]);
  }
  for (std::size_t s = 0; s < n; ++s) {
    const std::uint8_t len = lengths[offset + s];
    if (len != 0) {
      symbol[offs[len]++] = static_cast<std::uint16_t>(s);
    }
  }
  // The lookup table, from canonical codes; DEFLATE sends codes most significant bit first, so reversed.
  fast = {};
  array<std::uint16_t, inflate_max_bits + 1> next{};
  unsigned code = 0;
  for (unsigned len = 1; len <= inflate_max_bits; ++len) {
    next[len] = static_cast<std::uint16_t>(code);
    code = (code + count[len]) << 1U;
  }
  for (std::size_t s = 0; s < n; ++s) {
    const unsigned len = lengths[offset + s];
    if (len == 0) {
      continue;
    }
    const unsigned c = next[len]++;
    if (len > FastBits) {
      continue;
    }
    unsigned reversed = 0;
    for (unsigned b = 0; b < len; ++b) {
      reversed |= ((c >> b) & 1U) << (len - 1U - b);
    }
    for (std::size_t r = reversed; r < fast_size; r += std::size_t{1} << len) {
      fast[r] = static_cast<std::uint16_t>(s | (len << 12U));
    }
  }
  return left;
}

inline constexpr array<std::uint16_t, 29> inflate_length_base{
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
inline constexpr array<std::uint8_t, 29> inflate_length_extra{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                                              2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
inline constexpr array<std::uint16_t, 30> inflate_dist_base{
    1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
inline constexpr array<std::uint8_t, 30> inflate_dist_extra{0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                                            6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
inline constexpr array<std::uint8_t, 19> inflate_codelen_order{16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                                               11, 4,  12, 3, 13, 2, 14, 1, 15};

// The input side of an inflater: the bytes and the bit buffer read from them.
struct inflate_bit_reader {
  span<const std::byte> in_;
  std::size_t pos_{0};
  std::uint64_t buffer_{0};
  unsigned count_{0};

  void refill() noexcept {
    while (count_ <= 56 && pos_ < in_.size()) {
      buffer_ |= static_cast<std::uint64_t>(in_[pos_++]) << count_;
      count_ += 8;
    }
  }

  void drop(unsigned n) noexcept {
    buffer_ >>= n;
    count_ -= n;
  }

  /** @brief Goes on to a byte boundary, and hands unread whole bytes back to the input. */
  void to_byte() noexcept {
    pos_ -= count_ / 8U;
    buffer_ = 0;
    count_ = 0;
  }

  result<unsigned> bits(unsigned n) noexcept {
    if (count_ < n) {
      refill();
      if (count_ < n) {
        return reloco::unexpected(error::bad_message);
      }
    }
    const auto v = static_cast<unsigned>(buffer_ & ((std::uint64_t{1} << n) - 1U));
    drop(n);
    return v;
  }

  template <std::size_t Symbols, unsigned FastBits>
  result<unsigned> decode(const inflate_huffman<Symbols, FastBits> &h) noexcept {
    if (count_ < inflate_max_bits) {
      refill();
    }

    const std::uint16_t entry = h.fast[static_cast<std::size_t>(buffer_ & (h.fast_size - 1U))];
    if (entry != 0) {
      const unsigned len = entry >> 12U;
      if (len > count_) {
        return reloco::unexpected(error::bad_message);
      }
      drop(len);
      return entry & 0x0FFFU;
    }
    // Longer than the table: walk the canonical code a bit at a time.
    int code = 0;
    int first = 0;
    int index = 0;
    for (unsigned len = 1; len <= inflate_max_bits; ++len) {
      if (len > count_) {
        return reloco::unexpected(error::bad_message);
      }
      code |= static_cast<int>((buffer_ >> (len - 1U)) & 1U);

      const int count = h.count[len];
      if (code - count < first) {
        drop(len);
        return h.symbol[static_cast<std::size_t>(index + (code - first))];
      }
      index += count;
      first += count;
      first <<= 1;
      code <<= 1;
    }
    return reloco::unexpected(error::bad_message);
    // an incomplete code's unused bit pattern
  }
};

class RELOCO_POINTER inflater {
public:
  inflater(span<const std::byte> in RELOCO_LIFETIMEBOUND, span<std::byte> out RELOCO_LIFETIMEBOUND,
           inflate_workspace &work RELOCO_LIFETIMEBOUND) noexcept
      : rd_{in}, out_(out), work_(work) {}

  /** @brief With @p message, up to the header of a stored block at the end of the input, or a last block there. */
  result<inflate_result> run(bool message = false) noexcept {
    bool last = false;
    while (!last) {
      auto header = rd_.bits(3);
      if (!header) {
        return reloco::unexpected(header.error());
      }
      last = (*header & 1U) != 0;
      result<void> block;
      switch (*header >> 1U) {
      case 0:
        rd_.to_byte();
        if (message && rd_.pos_ == rd_.in_.size()) {
          return inflate_result{rd_.pos_, produced_};
        }
        block = stored();
        break;
      case 1:
        block = fixed();
        break;
      case 2:
        block = dynamic();
        break;
      default:
        return reloco::unexpected(error::bad_message);
      }
      if (!block) {
        return reloco::unexpected(block.error());
      }
      if (message && last) { // more may follow, from the next byte on
        rd_.to_byte();
        last = rd_.pos_ == rd_.in_.size();
      }
    }
    return inflate_result{rd_.pos_ - rd_.count_ / 8U, produced_};
  }

private:
  // The bit reader and the workspace are separate members, so reading bits does not touch the code tables a
  // block is decoded with (disjoint borrows, as reloco-borrow-check requires).
  inflate_bit_reader rd_;
  span<std::byte> out_;
  std::size_t produced_{0};
  inflate_workspace &work_;

  /** @brief The reader is at a byte boundary (`to_byte`). */
  result<void> stored() noexcept {
    if (rd_.in_.size() - rd_.pos_ < 4) {
      return reloco::unexpected(error::bad_message);
    }
    const unsigned len =
        static_cast<unsigned>(rd_.in_[rd_.pos_]) | (static_cast<unsigned>(rd_.in_[rd_.pos_ + 1]) << 8U);
    const unsigned nlen =
        static_cast<unsigned>(rd_.in_[rd_.pos_ + 2]) | (static_cast<unsigned>(rd_.in_[rd_.pos_ + 3]) << 8U);
    rd_.pos_ += 4;
    if (len != (~nlen & 0xFFFFU)) {
      return reloco::unexpected(error::bad_message);
    }
    if (rd_.in_.size() - rd_.pos_ < len) {
      return reloco::unexpected(error::bad_message);
    }
    if (out_.size() - produced_ < len) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    for (unsigned i = 0; i < len; ++i) {
      out_[produced_++] = rd_.in_[rd_.pos_++];
    }
    return {};
  }

  result<void> codes() noexcept {
    for (;;) {
      auto sym = rd_.decode(work_.litlen);
      if (!sym) {
        return reloco::unexpected(sym.error());
      }
      if (*sym < 256) {
        if (produced_ == out_.size()) {
          return reloco::unexpected(error::capacity_exceeded);
        }
        out_[produced_++] = static_cast<std::byte>(*sym);
        continue;
      }
      if (*sym == 256) {
        return {};
      }
      const unsigned lsym = *sym - 257;
      if (lsym >= inflate_length_base.size()) {
        return reloco::unexpected(error::bad_message);
      }
      auto lextra = rd_.bits(inflate_length_extra[lsym]);
      if (!lextra) {
        return reloco::unexpected(lextra.error());
      }
      const std::size_t len = std::size_t{inflate_length_base[lsym]} + *lextra;
      auto dsym = rd_.decode(work_.dist);
      if (!dsym) {
        return reloco::unexpected(dsym.error());
      }
      if (*dsym >= inflate_dist_base.size()) {
        return reloco::unexpected(error::bad_message);
      }
      auto dextra = rd_.bits(inflate_dist_extra[*dsym]);
      if (!dextra) {
        return reloco::unexpected(dextra.error());
      }
      const std::size_t dist = std::size_t{inflate_dist_base[*dsym]} + *dextra;
      if (dist > produced_) {
        return reloco::unexpected(error::bad_message);
      }
      if (out_.size() - produced_ < len) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      // Byte by byte: the source may overlap what is being written (a run).
      for (std::size_t i = 0; i < len; ++i, ++produced_) {
        out_[produced_] = out_[produced_ - dist];
      }
    }
  }

  result<void> fixed() noexcept {
    auto &lengths = work_.lengths;
    for (std::size_t s = 0; s < 288; ++s) {
      lengths[s] = s < 144 ? 8 : s < 256 ? 9 : s < 280 ? 7 : 8;
    }
    for (std::size_t s = 288; s < 318; ++s) {
      lengths[s] = 5;
    }
    static_cast<void>(work_.litlen.build(lengths, 0, 288));
    static_cast<void>(work_.dist.build(lengths, 288, 30));
    return codes();
  }

  result<void> dynamic() noexcept {
    auto counts = rd_.bits(14);
    if (!counts) {
      return reloco::unexpected(counts.error());
    }
    const unsigned nlen = (*counts & 0x1FU) + 257;
    const unsigned ndist = ((*counts >> 5U) & 0x1FU) + 1;
    const unsigned ncode = (*counts >> 10U) + 4;
    if (nlen > 286 || ndist > 30) {
      return reloco::unexpected(error::bad_message);
    }
    auto &lengths = work_.lengths;
    lengths = {};
    for (unsigned i = 0; i < ncode; ++i) {
      auto len = rd_.bits(3);
      if (!len) {
        return reloco::unexpected(len.error());
      }
      lengths[inflate_codelen_order[i]] = static_cast<std::uint8_t>(*len);
    }
    auto &codelen = work_.codelen;
    if (codelen.build(lengths, 0, 19) != 0) {
      return reloco::unexpected(error::bad_message); // the code-length code must be complete
    }
    lengths = {};
    unsigned index = 0;
    while (index < nlen + ndist) {
      auto sym = rd_.decode(codelen);
      if (!sym) {
        return reloco::unexpected(sym.error());
      }
      if (*sym < 16) {
        lengths[index++] = static_cast<std::uint8_t>(*sym);
        continue;
      }
      std::uint8_t value = 0;
      unsigned repeat = 0;
      if (*sym == 16) {
        if (index == 0) {
          return reloco::unexpected(error::bad_message);
        }
        value = lengths[index - 1];
        auto r = rd_.bits(2);
        if (!r) {
          return reloco::unexpected(r.error());
        }
        repeat = 3 + *r;
      } else if (*sym == 17) {
        auto r = rd_.bits(3);
        if (!r) {
          return reloco::unexpected(r.error());
        }
        repeat = 3 + *r;
      } else {
        auto r = rd_.bits(7);
        if (!r) {
          return reloco::unexpected(r.error());
        }
        repeat = 11 + *r;
      }
      if (index + repeat > nlen + ndist) {
        return reloco::unexpected(error::bad_message);
      }
      while (repeat-- != 0) {
        lengths[index++] = value;
      }
    }
    if (lengths[256] == 0) {
      return reloco::unexpected(error::bad_message); // no end-of-block code
    }
    // Incomplete codes are allowed only when they hold a single code of length 1.
    const int lerr = work_.litlen.build(lengths, 0, nlen);
    if (lerr < 0 || (lerr > 0 && nlen != work_.litlen.count[0] + work_.litlen.count[1])) {
      return reloco::unexpected(error::bad_message);
    }
    const int derr = work_.dist.build(lengths, nlen, ndist);
    if (derr < 0 || (derr > 0 && ndist != work_.dist.count[0] + work_.dist.count[1])) {
      return reloco::unexpected(error::bad_message);
    }
    return codes();
  }
};

inline std::uint32_t inflate_load_le32(span<const std::byte> in, std::size_t at) noexcept {
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    v |= static_cast<std::uint32_t>(static_cast<std::uint32_t>(in[at + i]) << (8U * i));
  }
  return v;
}

} // namespace detail

RELOCO_API result<inflate_result> inflate(span<const std::byte> in, span<std::byte> out,
                                          inflate_workspace &work) noexcept {
  return detail::inflater(in, out, work).run();
}

RELOCO_API result<std::size_t> inflate_message(span<const std::byte> in, span<std::byte> out,
                                               inflate_workspace &work) noexcept {
  const result<inflate_result> done = detail::inflater(in, out, work).run(true);
  if (!done) {
    return reloco::unexpected(done.error());
  }
  return done->produced;
}

RELOCO_API result<inflate_result> zlib_decompress(span<const std::byte> in, span<std::byte> out,
                                                  inflate_workspace &work) noexcept {
  if (in.size() < 2) {
    return reloco::unexpected(error::bad_message);
  }
  const auto cmf = static_cast<unsigned>(in[0]);
  const auto flg = static_cast<unsigned>(in[1]);
  if ((cmf & 0x0FU) != 8 || (cmf >> 4U) > 7 || (cmf * 256U + flg) % 31U != 0) {
    return reloco::unexpected(error::bad_message);
  }
  if ((flg & 0x20U) != 0) {
    return reloco::unexpected(error::unsupported_operation); // preset dictionary
  }
  auto body = inflate(in.subspan(2), out, work);
  if (!body) {
    return reloco::unexpected(body.error());
  }
  const std::size_t trailer = std::min(body->consumed, in.size() - 2) + 2;
  if (in.size() - trailer < 4) {
    return reloco::unexpected(error::bad_message);
  }
  std::uint32_t expected_sum = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    expected_sum = (expected_sum << 8U) | static_cast<std::uint32_t>(in[trailer + i]);
  }
  const span<const std::byte> written = out.first(body->produced);
  if (adler32::compute(written) != expected_sum) {
    return reloco::unexpected(error::bad_message);
  }
  return inflate_result{trailer + 4, body->produced};
}

RELOCO_API result<inflate_result> gzip_decompress(span<const std::byte> in, span<std::byte> out,
                                                  inflate_workspace &work) noexcept {
  constexpr unsigned fhcrc = 0x02U;
  constexpr unsigned fextra = 0x04U;
  constexpr unsigned fname = 0x08U;
  constexpr unsigned fcomment = 0x10U;
  if (in.size() < 10 || static_cast<unsigned>(in[0]) != 0x1FU || static_cast<unsigned>(in[1]) != 0x8BU ||
      static_cast<unsigned>(in[2]) != 8U) {
    return reloco::unexpected(error::bad_message);
  }
  const auto flags = static_cast<unsigned>(in[3]);
  if ((flags & 0xE0U) != 0) {
    return reloco::unexpected(error::bad_message); // reserved flags
  }
  std::size_t pos = 10;
  if ((flags & fextra) != 0) {
    if (in.size() - pos < 2) {
      return reloco::unexpected(error::bad_message);
    }
    const std::size_t xlen = static_cast<std::size_t>(in[pos]) | (static_cast<std::size_t>(in[pos + 1]) << 8U);
    pos += 2;
    if (in.size() - pos < xlen) {
      return reloco::unexpected(error::bad_message);
    }
    pos += xlen;
  }
  const array<unsigned, 2> zero_terminated{fname, fcomment};
  for (const unsigned field : zero_terminated) {
    if ((flags & field) == 0) {
      continue;
    }
    while (pos < in.size() && in[pos] != std::byte{0}) {
      ++pos;
    }
    if (pos == in.size()) {
      return reloco::unexpected(error::bad_message);
    }
    ++pos;
  }
  if ((flags & fhcrc) != 0) {
    if (in.size() - pos < 2) {
      return reloco::unexpected(error::bad_message);
    }
    const std::uint32_t header_crc = crc<crc32_params, crc_mode::table>::compute(in.first(pos)) & 0xFFFFU;
    const std::uint32_t stored = static_cast<std::uint32_t>(in[pos]) | (static_cast<std::uint32_t>(in[pos + 1]) << 8U);
    if (header_crc != stored) {
      return reloco::unexpected(error::bad_message);
    }
    pos += 2;
  }
  auto body = inflate(in.subspan(pos), out, work);
  if (!body) {
    return reloco::unexpected(body.error());
  }
  const std::size_t trailer = pos + std::min(body->consumed, in.size() - pos);
  if (in.size() - trailer < 8) {
    return reloco::unexpected(error::bad_message);
  }
  const span<const std::byte> written = out.first(body->produced);
  if (crc<crc32_params, crc_mode::table>::compute(written) != detail::inflate_load_le32(in, trailer) ||
      static_cast<std::uint32_t>(body->produced) != detail::inflate_load_le32(in, trailer + 4)) {
    return reloco::unexpected(error::bad_message);
  }
  return inflate_result{trailer + 8, body->produced};
}

RELOCO_API result<std::uint32_t> gzip_uncompressed_size(span<const std::byte> in) noexcept {
  if (in.size() < 18 || static_cast<unsigned>(in[0]) != 0x1FU || static_cast<unsigned>(in[1]) != 0x8BU) {
    return reloco::unexpected(error::bad_message);
  }
  return detail::inflate_load_le32(in, in.size() - 4);
}
