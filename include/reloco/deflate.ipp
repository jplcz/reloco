// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file deflate.ipp
 * @brief Out-of-line bodies for `deflate.hpp`. Included from `deflate.hpp` inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail {

inline constexpr std::size_t deflate_end = 256; // the symbol that ends a block
inline constexpr std::size_t deflate_distances = 286;
inline constexpr std::size_t deflate_min_match = 3;
inline constexpr std::size_t deflate_max_match = 258;
inline constexpr array<std::uint8_t, 19> deflate_codelen_order{16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                                               11, 4,  12, 3, 13, 2, 14, 1, 15};

/** @brief A length or distance as its symbol and the bits that follow it. */
struct deflate_symbol {
  std::size_t symbol;
  unsigned extra;
  unsigned value;
};
[[nodiscard]] constexpr unsigned deflate_log2(unsigned v) noexcept {
  unsigned n = 0;
  while (v > 1U) {
    v >>= 1U;
    ++n;
  }
  return n;
}
[[nodiscard]] constexpr deflate_symbol deflate_length(std::size_t length) noexcept {
  if (length == deflate_max_match) {
    return {285, 0, 0};
  }
  const auto v = static_cast<unsigned>(length - deflate_min_match);
  if (v < 8U) {
    return {257U + v, 0, 0};
  }
  const unsigned extra = deflate_log2(v) - 2U; // four symbols for each power of two
  return {257U + std::size_t{4} * extra + (v >> extra), extra, v & ((1U << extra) - 1U)};
}
[[nodiscard]] constexpr deflate_symbol deflate_distance(std::size_t distance) noexcept {
  const auto v = static_cast<unsigned>(distance - 1U);
  if (v < 4U) {
    return {deflate_distances + v, 0, 0};
  }
  const unsigned extra = deflate_log2(v) - 1U; // two for each
  return {deflate_distances + std::size_t{2} * extra + (v >> extra), extra, v & ((1U << extra) - 1U)};
}

/** @brief The output, bit by bit. What does not fit is dropped, and noted. */
struct RELOCO_POINTER deflate_bits {
  span<std::byte> out;
  std::size_t size{0};
  std::uint64_t buffer{0};
  unsigned count{0};
  bool full{false};

  void byte(std::uint64_t v) noexcept {
    if (size < out.size()) {
      out[size++] = static_cast<std::byte>(v & 0xFFU);
    } else {
      full = true;
    }
  }
  /** @brief The low @p n bits of @p v, which has no others; at most 32. */
  void put(std::uint64_t v, unsigned n) noexcept {
    buffer |= v << count;
    count += n;
    while (count >= 8U) {
      byte(buffer);
      buffer >>= 8U;
      count -= 8U;
    }
  }
  void align() noexcept {
    if (count != 0) {
      byte(buffer);
    }
    buffer = 0;
    count = 0;
  }
};

/** @brief Compresses one buffer, block by block. */
class RELOCO_POINTER deflater {
public:
  deflater(span<const std::byte> in RELOCO_LIFETIMEBOUND, span<std::byte> out RELOCO_LIFETIMEBOUND,
           const deflate_space &work RELOCO_LIFETIMEBOUND, deflate_level level) noexcept
      : in_(in), bits_{out}, head_(work.head), previous_(work.previous), tokens_(work.tokens), t_(work.tables),
        depth_(level == deflate_level::fastest    ? 8U
               : level == deflate_level::balanced ? 64U
                                                  : 1024U),
        lazy_(level != deflate_level::fastest) {}

  /** @brief With @p message, no block says it is the last, and the header of an empty stored one follows. */
  [[nodiscard]] result<std::size_t> run(bool message = false) noexcept {
    message_ = message;
    head_.fill(std::uint16_t{0});
    begin_block(0);
    std::size_t at = 0;
    match held = find(at);
    while (at < in_.size() && !bits_.full) {
      if (held.length < deflate_min_match) {
        token(std::to_integer<std::uint32_t>(in_[at]));
        note(at);
        ++at;
        held = find(at);
      } else {
        note(at);
        const match next = lazy_ && held.length < 64U ? find(at + 1) : match{};
        if (next.length > held.length) { // one literal, and the longer match after it
          token(std::to_integer<std::uint32_t>(in_[at]));
          ++at;
          held = next;
        } else {
          token(match_bit | static_cast<std::uint32_t>(held.length - deflate_min_match) << 16U |
                static_cast<std::uint32_t>(held.distance - 1U));
          for (std::size_t i = 1; i < held.length; ++i) {
            note(at + i);
          }
          at += held.length;
          held = find(at);
        }
      }
      if (used_ == tokens_.size()) {
        end_block(at, at == in_.size());
      }
    }
    if (!last_written_) {
      end_block(at, true);
    }
    if (message) {
      bits_.put(0, 3);
    }
    bits_.align();
    if (bits_.full) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return bits_.size;
  }

private:
  struct match {
    std::size_t length{0};
    std::size_t distance{0};
  };
  static constexpr std::uint32_t match_bit = 1U << 31U;

  // ---- repetitions: chains of earlier places with the same three bytes ----

  [[nodiscard]] std::size_t slot(std::size_t at) const noexcept {
    const std::uint32_t three = std::to_integer<std::uint32_t>(in_[at]) |
                                std::to_integer<std::uint32_t>(in_[at + 1]) << 8U |
                                std::to_integer<std::uint32_t>(in_[at + 2]) << 16U;
    return (three * 0x9E3779B1U >> 16U) & (head_.size() - 1U);
  }
  void note(std::size_t at) noexcept {
    if (in_.size() - at >= deflate_min_match) {
      std::uint16_t &first = head_[slot(at)];
      previous_[at & (previous_.size() - 1U)] = first;
      first = static_cast<std::uint16_t>(at & 0xFFFFU);
    }
  }
  /** @brief The longest repetition at @p at. The places are kept modulo 2^16, so an old one may be taken for a newer:
   * harmless, since the bytes are compared, and distances only grow along a chain. */
  [[nodiscard]] match find(std::size_t at) const noexcept {
    match best;
    if (at >= in_.size() || in_.size() - at < deflate_min_match) {
      return best;
    }
    const std::size_t longest = std::min(in_.size() - at, deflate_max_match);
    const span<const std::byte> here = in_.subspan(at, longest);
    std::uint16_t candidate = head_[slot(at)];
    std::size_t before = 0;
    for (unsigned left = depth_; left != 0; --left) {
      const std::size_t distance = (at - candidate) & 0xFFFFU;
      if (distance <= before || distance > previous_.size() || distance > at) {
        break;
      }
      const span<const std::byte> there = in_.subspan(at - distance, longest);
      if (there[best.length] == here[best.length]) {
        std::size_t n = 0;
        while (n < longest && there[n] == here[n]) {
          ++n;
        }
        if (n > best.length) {
          best = {n, distance};
          if (n == longest) {
            break;
          }
        }
      }
      before = distance;
      candidate = previous_[(at - distance) & (previous_.size() - 1U)];
    }
    // Three bytes from far away cost more than three literals.
    return best.length == deflate_min_match && best.distance > 4096U ? match{} : best;
  }

  // ---- blocks ----

  void begin_block(std::size_t at) noexcept {
    block_ = at;
    used_ = 0;
    t_.frequency.as_span().fill(std::uint16_t{0});
    t_.frequency[deflate_end] = 1;
  }
  void token(std::uint32_t v) noexcept {
    tokens_[used_++] = v;
    if ((v & match_bit) == 0) {
      ++t_.frequency[v];
    } else {
      ++t_.frequency[deflate_length((v >> 16U & 0xFFU) + deflate_min_match).symbol];
      ++t_.frequency[deflate_distance((v & 0x7FFFU) + 1U).symbol];
    }
  }

  void end_block(std::size_t at, bool last) noexcept {
    last_written_ = last;
    last = last && !message_;
    // The bits for all lengths and distances beyond their codes, which are the same with any codes.
    std::uint64_t extra = 0;
    for (std::size_t s = 265; s < 285; ++s) {
      extra += std::uint64_t{t_.frequency[s]} * ((s - 261U) / 4U);
    }
    for (std::size_t s = deflate_distances + 4U; s < deflate_tables::symbols; ++s) {
      extra += std::uint64_t{t_.frequency[s]} * ((s - deflate_distances - 2U) / 2U);
    }
    std::uint64_t fixed = 3U + extra;
    for (std::size_t s = 0; s < deflate_tables::symbols; ++s) {
      fixed += std::uint64_t{t_.frequency[s]} * fixed_length(s);
    }
    make_lengths(0, deflate_distances, 15);
    make_lengths(deflate_distances, 30, 15);
    const std::size_t lengths = used_symbols(0, deflate_distances, 257);
    const std::size_t distances = used_symbols(deflate_distances, 30, 1);
    array<std::uint16_t, 19> runs{};
    each_run(t_.length.as_span(), lengths, distances, [&runs](std::size_t symbol, unsigned, unsigned) noexcept { ++runs[symbol]; });
    std::uint64_t dynamic = 3U + 14U + extra;
    for (std::size_t s = 0; s < deflate_tables::symbols; ++s) {
      dynamic += std::uint64_t{t_.frequency[s]} * t_.length[s];
    }
    array<std::uint8_t, 19> run_length{};
    code_lengths(runs.as_span(), run_length.as_span(), 7, t_.scratch.as_span(), t_.order.as_span());
    std::size_t shown = 19;
    while (shown > 4 && run_length[deflate_codelen_order[shown - 1]] == 0) {
      --shown;
    }
    dynamic += 3U * shown;
    for (std::size_t s = 0; s < runs.size(); ++s) {
      dynamic += std::uint64_t{runs[s]} * (run_length[s] + (s == 16 ? 2U : s == 17 ? 3U : s == 18 ? 7U : 0U));
    }

    const std::size_t size = at - block_;
    const std::uint64_t stored =
        saturating_product(8U, saturating_sum(std::uint64_t{size}, 5U * (size / 65'535U + 1U)));
    if (stored <= fixed && stored <= dynamic) {
      put_stored(at, last);
    } else {
      bits_.put(last ? 1U : 0U, 1);
      if (fixed <= dynamic) {
        bits_.put(1, 2);
        for (std::size_t s = 0; s < deflate_tables::symbols; ++s) {
          t_.length[s] = fixed_length(s);
        }
        // Two literal codes of the fixed table are never used, but take their place in it.
        make_codes(t_.length.as_span().first(deflate_distances), t_.code.as_span().first(deflate_distances), 2);
      } else {
        bits_.put(2, 2);
        bits_.put(lengths - 257U, 5);
        bits_.put(distances - 1U, 5);
        bits_.put(shown - 4U, 4);
        for (std::size_t i = 0; i < shown; ++i) {
          bits_.put(run_length[deflate_codelen_order[i]], 3);
        }
        array<std::uint16_t, 19> run_code{};
        make_codes(run_length.as_span(), run_code.as_span(), 0);
        each_run(t_.length.as_span(), lengths, distances, [&](std::size_t symbol, unsigned extra_bits, unsigned value) noexcept {
          bits_.put(run_code[symbol], run_length[symbol]);
          bits_.put(value, extra_bits);
        });
        make_codes(t_.length.as_span().first(deflate_distances), t_.code.as_span().first(deflate_distances), 0);
      }
      make_codes(t_.length.as_span().subspan(deflate_distances), t_.code.as_span().subspan(deflate_distances), 0);
      put_tokens();
    }
    begin_block(at);
  }

  void put_stored(std::size_t end, bool last) noexcept {
    do {
      const std::size_t n = std::min<std::size_t>(end - block_, 65'535U);
      bits_.put(last && block_ + n == end ? 1U : 0U, 1);
      bits_.put(0, 2);
      bits_.align();
      bits_.put(n, 16);
      bits_.put(~n & 0xFFFFU, 16);
      if (bits_.out.size() - bits_.size < n) {
        bits_.full = true;
        return;
      }
      bits_.out.subspan(bits_.size, n).copy_from(in_.subspan(block_, n));
      bits_.size += n;
      block_ += n;
    } while (block_ < end);
  }

  void put_symbol(std::size_t symbol) noexcept { bits_.put(t_.code[symbol], t_.length[symbol]); }
  void put_tokens() noexcept {
    for (std::size_t i = 0; i < used_ && !bits_.full; ++i) {
      const std::uint32_t v = tokens_[i];
      if ((v & match_bit) == 0) {
        put_symbol(v);
        continue;
      }
      const deflate_symbol length = deflate_length((v >> 16U & 0xFFU) + deflate_min_match);
      put_symbol(length.symbol);
      bits_.put(length.value, length.extra);
      const deflate_symbol distance = deflate_distance((v & 0x7FFFU) + 1U);
      put_symbol(distance.symbol);
      bits_.put(distance.value, distance.extra);
    }
    put_symbol(deflate_end);
  }

  // ---- Huffman codes ----

  [[nodiscard]] static constexpr std::uint8_t fixed_length(std::size_t symbol) noexcept {
    return symbol >= deflate_distances ? 5 : symbol < 144 ? 8 : symbol < 256 ? 9 : symbol < 280 ? 7 : 8;
  }
  [[nodiscard]] std::size_t used_symbols(std::size_t from, std::size_t count, std::size_t least) const noexcept {
    while (count > least && t_.length[from + count - 1] == 0) {
      --count;
    }
    return count;
  }

  /** @brief Calls @p put(symbol, extra bits, their value) for @p length, the code lengths of the block, repetitions
   * packed. */
  template <typename Put>
  static void each_run(span<const std::uint8_t> length, std::size_t lengths, std::size_t distances, Put put) noexcept {
    const std::size_t all = saturating_sum(lengths, distances);
    const auto at = [&](std::size_t i) noexcept {
      return length[i < lengths ? i : deflate_distances + i - lengths];
    };
    for (std::size_t i = 0; i < all;) {
      const std::uint8_t v = at(i);
      std::size_t n = 1;
      while (i + n < all && at(i + n) == v) {
        ++n;
      }
      i += n;
      if (v != 0) {
        put(v, 0U, 0U); // 16 repeats what came before
        --n;
      }
      while (n >= 3) {
        const std::size_t part = std::min<std::size_t>(n, v != 0 ? 6 : 138);
        const auto value = static_cast<unsigned>(part - (part > 10 ? 11U : 3U));
        if (v != 0) {
          put(16, 2U, value);
        } else if (part > 10) {
          put(18, 7U, value);
        } else {
          put(17, 3U, value);
        }
        n -= part;
      }
      for (; n != 0; --n) {
        put(v, 0U, 0U);
      }
    }
  }

  void make_lengths(std::size_t from, std::size_t count, unsigned longest) noexcept {
    code_lengths(t_.frequency.as_span().subspan(from, count), t_.length.as_span().subspan(from, count), longest,
                 t_.scratch.as_span(), t_.order.as_span());
  }

public:
  /** @brief The lengths of an optimal code, none over @p longest bits (then nearly optimal). At least two symbols get
   * one, since some decoders refuse an incomplete code. */
  static void code_lengths(span<const std::uint16_t> frequency, span<std::uint8_t> length, unsigned longest,
                           span<std::uint32_t> scratch, span<std::uint16_t> order) noexcept {
    length.fill(std::uint8_t{0});
    std::size_t n = 0;
    for (std::size_t s = 0; s < frequency.size(); ++s) {
      if (frequency[s] != 0) {
        scratch[n++] = std::uint32_t{frequency[s]} << 16U | static_cast<std::uint32_t>(s);
      }
    }
    for (std::uint32_t s = 0; n < 2; ++s) {
      if (frequency[s] == 0) {
        scratch[n++] = 1U << 16U | s;
      }
    }
    const span<std::uint32_t> a = scratch.first(n);
    std::sort(a.begin(), a.end());
    for (std::size_t i = 0; i < n; ++i) {
      order[i] = static_cast<std::uint16_t>(a[i] & 0xFFFFU);
      a[i] >>= 16U;
    }
    array<std::uint16_t, 33> of_length{};
    count_lengths(a, of_length);

    // Shorten the codes that are too long, at the cost of others.
    std::uint32_t space = 0;
    for (std::size_t l = std::size_t{longest} + 1U; l < of_length.size(); ++l) {
      of_length[longest] = static_cast<std::uint16_t>(of_length[longest] + of_length[l]);
    }
    for (unsigned l = 1; l <= longest; ++l) {
      space += std::uint32_t{of_length[l]} << (longest - l);
    }
    for (; space > 1U << longest; --space) {
      --of_length[longest];
      std::size_t l = longest - 1U;
      while (of_length[l] == 0) {
        --l;
      }
      --of_length[l];
      of_length[l + 1U] = static_cast<std::uint16_t>(of_length[l + 1U] + 2U);
    }
    std::size_t next = n; // the most frequent symbols get the shortest codes
    for (unsigned l = 1; l <= longest; ++l) {
      for (unsigned k = of_length[l]; k != 0; --k) {
        length[order[--next]] = static_cast<std::uint8_t>(l);
      }
    }
  }

  /** @brief How many codes of each length an optimal code has for the frequencies @p a, at least 2, in rising order;
   * @p a is overwritten (Moffat and Katajainen, In-Place Calculation of Minimum-Redundancy Codes). */
  static void count_lengths(span<std::uint32_t> a, array<std::uint16_t, 33> &of_length) noexcept {
    const std::size_t n = a.size();
    std::size_t root = 0;
    std::size_t leaf = 0;
    auto least = [&](std::size_t next) noexcept {
      if (leaf >= n || (root < next && a[root] < a[leaf])) {
        const std::uint32_t v = a[root];
        a[root++] = static_cast<std::uint32_t>(next); // its parent
        return v;
      }
      return a[leaf++];
    };
    for (std::size_t next = 0; next + 1 < n; ++next) {
      const std::uint32_t one = least(next);
      const std::uint32_t two = least(next);
      a[next] = one + two;
    }
    a[n - 2] = 0; // from here on a[i] is the depth of an inner node
    for (std::size_t i = n - 2; i-- != 0;) {
      a[i] = a[a[i]] + 1U;
    }
    std::size_t places = 1;
    std::size_t inner = n - 1; // not yet seen, from the last, which is the root
    for (std::uint32_t depth = 0; places != 0; ++depth) {
      std::size_t nodes = 0;
      while (inner != 0 && a[inner - 1] == depth) {
        ++nodes;
        --inner;
      }
      const std::size_t slot = std::min<std::size_t>(depth, 32U);
      of_length[slot] = static_cast<std::uint16_t>(of_length[slot] + (places - nodes));
      places = 2U * nodes;
    }
  }

private:
  /** @brief The codes for @p length, their first bit lowest. @p unused more codes of 8 bits follow the last. */
  static void make_codes(span<const std::uint8_t> length, span<std::uint16_t> code, unsigned unused) noexcept {
    array<std::uint16_t, 16> next{};
    array<std::uint16_t, 16> count{};
    for (const std::uint8_t l : length) {
      ++count[l];
    }
    count[0] = 0;
    count[8] = static_cast<std::uint16_t>(count[8] + unused);
    unsigned v = 0;
    for (unsigned l = 1; l < 16; ++l) {
      v = (v + count[l - 1U]) << 1U;
      next[l] = static_cast<std::uint16_t>(v);
    }
    for (std::size_t s = 0; s < length.size(); ++s) {
      unsigned from = length[s] == 0 ? 0U : next[length[s]]++;
      unsigned to = 0;
      for (unsigned b = 0; b < length[s]; ++b, from >>= 1U) {
        to = to << 1U | (from & 1U);
      }
      code[s] = static_cast<std::uint16_t>(to);
    }
  }

  span<const std::byte> in_;
  deflate_bits bits_;
  span<std::uint16_t> head_;
  span<std::uint16_t> previous_;
  span<std::uint32_t> tokens_;
  deflate_tables &t_;
  std::size_t used_{0};
  std::size_t block_{0};
  unsigned depth_;
  bool lazy_;
  bool last_written_{false};
  bool message_{false};
};

/** @brief @p in compressed, between @p head and the @p tail_size low bytes of @p tail. */
[[nodiscard]] inline result<std::size_t> deflate_framed(span<const std::byte> in, span<std::byte> out,
                                                        const deflate_space &work, deflate_level level,
                                                        span<const std::uint8_t> head, std::uint64_t tail,
                                                        std::size_t tail_size, bool big_endian) noexcept {
  if (out.size() < saturating_sum(head.size(), tail_size)) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  for (std::size_t i = 0; i < head.size(); ++i) {
    out[i] = static_cast<std::byte>(head[i]);
  }
  const result<std::size_t> n =
      deflater(in, out.subspan(head.size(), out.size() - head.size() - tail_size), work, level).run();
  if (!n) {
    return n;
  }
  const std::size_t at = head.size() + *n;
  for (std::size_t i = 0; i < tail_size; ++i) {
    out[at + i] = static_cast<std::byte>(tail >> (8U * (big_endian ? tail_size - 1U - i : i)) & 0xFFU);
  }
  return at + tail_size;
}

} // namespace detail

RELOCO_API result<std::size_t> deflate(span<const std::byte> in, span<std::byte> out, detail::deflate_space work,
                                       deflate_level level) noexcept {
  return detail::deflater(in, out, work, level).run();
}

RELOCO_API result<std::size_t> deflate_message(span<const std::byte> in, span<std::byte> out,
                                               detail::deflate_space work, deflate_level level) noexcept {
  return detail::deflater(in, out, work, level).run(true);
}

RELOCO_API result<std::size_t> zlib_compress(span<const std::byte> in, span<std::byte> out, detail::deflate_space work,
                                             deflate_level level) noexcept {
  std::uint8_t window = 0x08; // deflate, with 2^(8 + the high half) bytes of window
  for (std::size_t size = work.previous.size(); size > 256U; size /= 2U) {
    window = static_cast<std::uint8_t>(window + 0x10U);
  }
  const array<std::uint8_t, 2> head{window, static_cast<std::uint8_t>(31U - window * 256U % 31U)};
  return detail::deflate_framed(in, out, work, level, head.as_span(), adler32::compute(in), 4, true);
}

RELOCO_API result<std::size_t> gzip_compress(span<const std::byte> in, span<std::byte> out, detail::deflate_space work,
                                             deflate_level level) noexcept {
  constexpr array<std::uint8_t, 10> head{0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 255};
  const std::uint64_t tail = crc32::compute(in) | (std::uint64_t{in.size()} & 0xFFFFFFFFU) << 32U;
  return detail::deflate_framed(in, out, work, level, head.as_span(), tail, 8, false);
}
