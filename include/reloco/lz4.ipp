// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file lz4.ipp
 * @brief Out-of-line bodies for `lz4.hpp`: the block codec and the frame format. Included from `lz4.hpp` inside
 * `namespace reloco`, guarded on `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never
 * included directly.
 */

namespace detail {

inline std::uint32_t lz4_load32(span<const std::byte> in, std::size_t at) noexcept {
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    v |= static_cast<std::uint32_t>(static_cast<std::uint32_t>(in[at + i]) << (8U * i));
  }
  return v;
}

inline void lz4_store32(span<std::byte> out, std::size_t at, std::uint32_t v) noexcept {
  for (std::size_t i = 0; i < 4; ++i) {
    out[at + i] = static_cast<std::byte>((v >> (8U * i)) & 0xFFU);
  }
}

/**
 * @brief Decodes a block into `out[start..)`; matches may reach back to `out[0]` (linked frame blocks). Returns the
 * end position in @p out.
 */
inline result<std::size_t> lz4_decode(span<const std::byte> in, span<std::byte> out, std::size_t start) noexcept {
  std::size_t ip = 0;
  std::size_t op = start;
  const std::size_t n = in.size();
  bool matched = false;
  for (;;) {
    if (ip == n) {
      return reloco::unexpected(error::bad_message); // empty, or ended after a match instead of with literals
    }
    const auto token = static_cast<unsigned>(in[ip++]);
    std::size_t literals = token >> 4U;
    if (literals == 15) {
      for (;;) {
        if (ip == n) {
          return reloco::unexpected(error::bad_message);
        }
        const auto more = static_cast<unsigned>(in[ip++]);
        literals += more;
        if (more != 255) {
          break;
        }
      }
    }
    if (n - ip < literals) {
      return reloco::unexpected(error::bad_message);
    }
    if (out.size() - op < literals) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    for (std::size_t i = 0; i < literals; ++i) {
      out[op++] = in[ip++];
    }
    if (ip == n) {
      // The last sequence has literals only, and after a match at least lz4_last_literals of them: the format's
      // end-of-block rule, which the reference decoder enforces too.
      if (matched && literals < lz4_last_literals) {
        return reloco::unexpected(error::bad_message);
      }
      return op;
    }
    if (n - ip < 2) {
      return reloco::unexpected(error::bad_message);
    }
    const std::size_t offset = static_cast<std::size_t>(in[ip]) | (static_cast<std::size_t>(in[ip + 1]) << 8U);
    ip += 2;
    if (offset == 0 || offset > op) {
      return reloco::unexpected(error::bad_message);
    }
    std::size_t length = (token & 0x0FU) + lz4_min_match;
    if ((token & 0x0FU) == 15) {
      for (;;) {
        if (ip == n) {
          return reloco::unexpected(error::bad_message);
        }
        const auto more = static_cast<unsigned>(in[ip++]);
        length += more;
        if (more != 255) {
          break;
        }
      }
    }
    if (out.size() - op < length) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    for (std::size_t i = 0; i < length; ++i, ++op) {
      out[op] = out[op - offset];
    }
    matched = true;
  }
}

inline result<void> lz4_put_length(span<std::byte> out, std::size_t &op, std::size_t value) noexcept {
  while (value >= 255) {
    if (op == out.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    out[op++] = std::byte{255};
    value -= 255;
  }
  if (op == out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  out[op++] = static_cast<std::byte>(value);
  return {};
}

inline result<void> lz4_put_sequence(span<const std::byte> in, span<std::byte> out, std::size_t &op, std::size_t anchor,
                                     std::size_t literals, std::size_t offset, std::size_t match) noexcept {
  if (op == out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const std::size_t token_at = op++;
  const std::size_t lit_code = literals < 15 ? literals : 15;
  const std::size_t match_code = match == 0 ? 0 : (match - lz4_min_match < 15 ? match - lz4_min_match : 15);
  out[token_at] = static_cast<std::byte>((lit_code << 4U) | match_code);
  if (literals >= 15) {
    if (auto r = lz4_put_length(out, op, literals - 15); !r) {
      return r;
    }
  }
  if (out.size() - op < literals) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  for (std::size_t i = 0; i < literals; ++i) {
    out[op++] = in[anchor + i];
  }
  if (match == 0) {
    return {};
  }
  if (out.size() - op < 2) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  out[op++] = static_cast<std::byte>(offset & 0xFFU);
  out[op++] = static_cast<std::byte>(offset >> 8U);
  if (match - lz4_min_match >= 15) {
    return lz4_put_length(out, op, match - lz4_min_match - 15);
  }
  return {};
}

inline std::size_t lz4_hash(std::uint32_t sequence) noexcept { return (sequence * 2654435761U) >> 20U; }

/**
 * @brief The legacy format (`lz4 -l`, what Linux uses for kernels and initramfs): the magic, then blocks of a 32-bit
 * compressed size and an independent block of at most 8 MiB. It has no end mark: decoding stops at the end of the
 * input, at a size that cannot be a block (such as the 32-bit uncompressed size Linux appends), or at a zero size;
 * those bytes are left unconsumed. A repeated magic (concatenated streams) is skipped.
 */
inline result<lz4_frame_result> lz4_decode_legacy(span<const std::byte> in, span<std::byte> out) noexcept {
  constexpr std::size_t legacy_block = std::size_t{8} << 20U;
  std::size_t pos = 4;
  std::size_t produced = 0;
  while (in.size() - pos >= 4) {
    const std::uint32_t size = lz4_load32(in, pos);
    if (size == lz4_legacy_magic) {
      pos += 4;
      continue;
    }
    if (size == 0 || size > in.size() - pos - 4 || size > lz4_compress_bound(legacy_block)) {
      break; // not a block: trailing data
    }
    const span<const std::byte> data = in.subspan(pos + 4, size);
    const std::size_t room = out.size() - produced < legacy_block ? out.size() - produced : legacy_block;
    auto written = lz4_decode(data, out.subspan(produced, room), 0);
    if (!written) {
      if (written.error() == error::capacity_exceeded && room == legacy_block) {
        return reloco::unexpected(error::bad_message); // a block larger than the format allows
      }
      return reloco::unexpected(written.error());
    }
    produced += *written;
    pos += 4 + size;
  }
  return lz4_frame_result{pos, produced};
}

} // namespace detail

RELOCO_API result<std::size_t> lz4_decompress_block(span<const std::byte> in, span<std::byte> out) noexcept {
  return detail::lz4_decode(in, out, 0);
}

RELOCO_API result<std::size_t> lz4_compress_block(span<const std::byte> in, span<std::byte> out,
                                                  lz4_compress_state &state) noexcept {
  using namespace detail;
  const std::size_t n = in.size();
  if (n > lz4_max_input_size) {
    return reloco::unexpected(error::invalid_argument);
  }
  std::size_t op = 0;
  std::size_t anchor = 0;
  if (n >= lz4_mf_limit + 1) {
    RELOCO_UNSAFE("@@REASON@@") { state.table = {}; }
    const std::size_t match_start_limit = n - lz4_mf_limit; // a match must start at least 12 bytes before the end
    const std::size_t match_end_limit = n - lz4_last_literals;
    std::size_t ip = 0;
    unsigned misses = 0;
    while (ip <= match_start_limit) {
      const std::uint32_t seq = lz4_load32(in, ip);
      const std::size_t h = lz4_hash(seq);
      RELOCO_UNSAFE("@@REASON@@") {
        const std::size_t candidate = state.table[h];
        state.table[h] = static_cast<std::uint32_t>(ip);
        if (candidate >= ip || ip - candidate > 0xFFFF || lz4_load32(in, candidate) != seq) {
          ip += 1U + (misses++ >> 6U); // skip faster through incompressible data
          continue;
        }
        misses = 0;
        std::size_t start = ip;
        std::size_t ref = candidate;
        while (start > anchor && ref > 0 && in[start - 1] == in[ref - 1]) {
          --start;
          --ref;
        }
        std::size_t length = lz4_min_match + (ip - start);
        while (start + length < match_end_limit && in[ref + length] == in[start + length]) {
          ++length;
        }
        if (auto r = lz4_put_sequence(in, out, op, anchor, start - anchor, start - ref, length); !r) {
          return reloco::unexpected(r.error());
        }
        ip = start + length;
        anchor = ip;
        if (ip - 2 + 4 <= n) {

          state.table[lz4_hash(lz4_load32(in, ip - 2))] = static_cast<std::uint32_t>(ip - 2);
        }
      }
    }
  }
  if (auto r = lz4_put_sequence(in, out, op, anchor, n - anchor, 0, 0); !r) {
    return reloco::unexpected(r.error());
  }
  return op;
}

RELOCO_API result<std::size_t> lz4_compress_frame(span<const std::byte> in, span<std::byte> out,
                                                  lz4_compress_state &state, lz4_frame_options options) noexcept {
  using namespace detail;
  const std::size_t header = 4 + 2 + (options.content_size ? 8 : 0) + 1;
  if (out.size() < header) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  lz4_store32(out, 0, lz4_frame_magic);
  const unsigned flg = 0x40U | 0x20U | (options.block_checksum ? 0x10U : 0U) | (options.content_size ? 0x08U : 0U) |
                       (options.content_checksum ? 0x04U : 0U);
  out[4] = static_cast<std::byte>(flg);
  out[5] = static_cast<std::byte>(static_cast<unsigned>(options.block_size) << 4U);
  std::size_t op = 6;
  if (options.content_size) {
    const auto size = static_cast<std::uint64_t>(in.size());
    lz4_store32(out, op, static_cast<std::uint32_t>(size & 0xFFFFFFFFU));
    lz4_store32(out, op + 4, static_cast<std::uint32_t>(size >> 32U));
    op += 8;
  }
  const span<const std::byte> descriptor = out.subspan(4, op - 4);
  out[op] = static_cast<std::byte>((xxh32(descriptor) >> 8U) & 0xFFU);
  ++op;

  const std::size_t block = lz4_block_bytes(options.block_size);
  for (std::size_t at = 0; at < in.size(); at += block) {
    const std::size_t raw = in.size() - at < block ? in.size() - at : block;
    const span<const std::byte> chunk = in.subspan(at, raw);
    if (out.size() - op < 4) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const std::size_t data_at = op + 4;
    // Compressed only if it saves space: give the compressor less room than the raw size.
    const std::size_t room = out.size() - data_at < raw - 1 ? out.size() - data_at : raw - 1;
    auto packed = raw > 1 ? lz4_compress_block(chunk, out.subspan(data_at, room), state)
                          : result<std::size_t>(reloco::unexpected(error::capacity_exceeded));
    std::size_t stored = 0;
    if (packed) {
      stored = *packed;
      lz4_store32(out, op, static_cast<std::uint32_t>(stored));
    } else {
      if (out.size() - data_at < raw) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      for (std::size_t i = 0; i < raw; ++i) {
        out[data_at + i] = chunk[i];
      }
      stored = raw;
      lz4_store32(out, op, static_cast<std::uint32_t>(stored) | 0x80000000U);
    }
    op = data_at + stored;
    if (options.block_checksum) {
      if (out.size() - op < 4) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      const span<const std::byte> block_data = out.subspan(data_at, stored);
      lz4_store32(out, op, xxh32(block_data));
      op += 4;
    }
  }
  if (out.size() - op < 4 + (options.content_checksum ? 4U : 0U)) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  lz4_store32(out, op, 0); // end mark
  op += 4;
  if (options.content_checksum) {
    lz4_store32(out, op, xxh32(in));
    op += 4;
  }
  return op;
}

RELOCO_API result<lz4_frame_result> lz4_decompress_frame(span<const std::byte> in, span<std::byte> out) noexcept {
  using namespace detail;
  if (in.size() < 4) {
    return reloco::unexpected(error::bad_message);
  }
  const std::uint32_t magic = lz4_load32(in, 0);
  if ((magic & 0xFFFFFFF0U) == 0x184D2A50U) {
    if (in.size() < 8 || in.size() - 8 < lz4_load32(in, 4)) {
      return reloco::unexpected(error::bad_message);
    }
    return lz4_frame_result{8 + static_cast<std::size_t>(lz4_load32(in, 4)), 0};
  }
  if (magic == lz4_legacy_magic) {
    return lz4_decode_legacy(in, out);
  }
  if (magic != lz4_frame_magic || in.size() < 7) {
    return reloco::unexpected(error::bad_message);
  }
  const auto flg = static_cast<unsigned>(in[4]);
  const auto bd = static_cast<unsigned>(in[5]);
  if ((flg >> 6U) != 1U || (flg & 0x02U) != 0 || (bd & 0x8FU) != 0 || ((bd >> 4U) & 7U) < 4) {
    return reloco::unexpected(error::bad_message);
  }
  if ((flg & 0x01U) != 0) {
    return reloco::unexpected(error::unsupported_operation); // dictionary
  }
  const bool independent = (flg & 0x20U) != 0;
  const bool block_checksum = (flg & 0x10U) != 0;
  const bool has_size = (flg & 0x08U) != 0;
  const bool content_checksum = (flg & 0x04U) != 0;
  const std::size_t max_block = lz4_block_bytes(static_cast<lz4_block_size>((bd >> 4U) & 7U));
  std::size_t pos = 6;
  std::uint64_t declared = 0;
  if (has_size) {
    if (in.size() - pos < 9) {
      return reloco::unexpected(error::bad_message);
    }
    declared = lz4_load32(in, pos) | (static_cast<std::uint64_t>(lz4_load32(in, pos + 4)) << 32U);
    pos += 8;
  }
  const span<const std::byte> descriptor = in.subspan(4, pos - 4);
  if (static_cast<unsigned>(in[pos]) != ((xxh32(descriptor) >> 8U) & 0xFFU)) {
    return reloco::unexpected(error::bad_message);
  }
  ++pos;
  if (has_size && declared > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }

  std::size_t produced = 0;
  for (;;) {
    if (in.size() - pos < 4) {
      return reloco::unexpected(error::bad_message);
    }
    const std::uint32_t word = lz4_load32(in, pos);
    pos += 4;
    if (word == 0) {
      break;
    }
    const std::size_t size = word & 0x7FFFFFFFU;
    if (size > max_block || in.size() - pos < size + (block_checksum ? 4U : 0U)) {
      return reloco::unexpected(error::bad_message);
    }
    const span<const std::byte> data = in.subspan(pos, size);
    if (block_checksum && xxh32(data) != lz4_load32(in, pos + size)) {
      return reloco::unexpected(error::bad_message);
    }
    // A block decodes to at most max_block bytes; linked blocks may refer back into earlier output.
    const std::size_t limit = out.size() - produced < max_block ? out.size() : produced + max_block;
    if ((word & 0x80000000U) != 0) {
      if (out.size() - produced < size) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      for (std::size_t i = 0; i < size; ++i) {
        out[produced + i] = data[i];
      }
      produced += size;
    } else {
      const std::size_t base = independent ? produced : 0;
      auto end = lz4_decode(data, out.subspan(base, limit - base), produced - base);
      if (!end) {
        // Hitting the per-block limit with room left in out means the block is oversized, not out short.
        if (end.error() == error::capacity_exceeded && limit != out.size()) {
          return reloco::unexpected(error::bad_message);
        }
        return reloco::unexpected(end.error());
      }
      produced = base + *end;
    }
    pos += size + (block_checksum ? 4U : 0U);
  }
  if (content_checksum) {
    if (in.size() - pos < 4) {
      return reloco::unexpected(error::bad_message);
    }
    const span<const std::byte> written = out.first(produced);
    if (xxh32(written) != lz4_load32(in, pos)) {
      return reloco::unexpected(error::bad_message);
    }
    pos += 4;
  }
  if (has_size && declared != produced) {
    return reloco::unexpected(error::bad_message);
  }
  return lz4_frame_result{pos, produced};
}
