// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file zstd_compress.ipp
 * @brief Out-of-line bodies for `zstd_compress.hpp`. Included from there inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail::zstd {

[[nodiscard]] constexpr unsigned log2_of(std::uint32_t v) noexcept { return 31U - leading_zeros(v); }
/** @brief The logarithm of @p v, which is not 0, in parts of 256: from the top bits, so 0.09 too low at most. */
[[nodiscard]] constexpr std::uint32_t log2_of_256(std::uint32_t v) noexcept {
  const unsigned n = log2_of(v);
  return n * 256U + static_cast<std::uint32_t>((std::uint64_t{v} << 8U >> n) & 0xFFU);
}

[[nodiscard]] constexpr unsigned literal_code(std::uint32_t length) noexcept {
  if (length < 16) {
    return length;
  }
  if (length >= 64) {
    return log2_of(length) + 19U;
  }
  unsigned c = 24;
  while (length < literal_length_of(static_cast<std::uint8_t>(c)).base) {
    --c;
  }
  return c;
}
[[nodiscard]] constexpr unsigned match_code(std::uint32_t length) noexcept {
  if (length < 35) {
    return length - 3U;
  }
  if (length >= 131) {
    return log2_of(length - 3U) + 36U;
  }
  unsigned c = 42;
  while (length < match_length_of(static_cast<std::uint8_t>(c)).base) {
    --c;
  }
  return c;
}

/** @brief The output, bit by bit, from the lowest on. What does not fit is dropped, and noted. */
struct RELOCO_POINTER bit_writer {
  span<std::byte> out;
  std::size_t size{0};
  std::uint64_t buffer{0};
  unsigned count{0};
  bool full{false};

  /** @brief The low @p n bits of @p v, which has no others; at most 32. */
  void put(std::uint64_t v, unsigned n) noexcept {
    buffer |= v << count;
    count += n;
    if (count >= 32U) {
      if (out.size() - size < 4) {
        full = true;
      } else {
        RELOCO_UNSAFE("there is room for four bytes, as was just compared") {
          for (std::size_t i = 0; i < 4; ++i) {
            out.unchecked_at(size + i) = static_cast<std::byte>(buffer >> (8U * i) & 0xFFU);
          }
        }
        size += 4;
      }
      buffer >>= 32U;
      count -= 32U;
    }
  }
  void byte(unsigned v) noexcept {
    if (size == out.size()) {
      full = true;
      return;
    }
    out[size++] = static_cast<std::byte>(v & 0xFFU);
  }
  void align() noexcept {
    for (; count != 0; count -= count < 8U ? count : 8U) {
      byte(static_cast<unsigned>(buffer & 0xFFU));
      buffer >>= 8U;
    }
  }
  /** @brief For what is read from its end: a 1 above the last bit. */
  void close() noexcept {
    put(1, 1);
    align();
  }
};

/** @brief An FSE code that is written, from the last symbol to the first. */
struct RELOCO_POINTER fse_writer {
  span<const std::uint16_t> next;
  span<const fse_step> steps;
  unsigned log{0};
  std::uint32_t state{0};

  void begin(unsigned symbol) noexcept {
    const fse_step s = steps[symbol];
    const std::uint32_t bits = (s.bits + (1U << 15U)) >> 16U;
    const std::uint32_t value = (bits << 16U) - s.bits;
    state = next[static_cast<std::size_t>(static_cast<std::int32_t>(value >> bits) + s.find)];
  }
  void put(bit_writer &out, unsigned symbol) noexcept {
    const fse_step s = steps[symbol];
    const std::uint32_t bits = (state + s.bits) >> 16U;
    out.put(state & ((1U << bits) - 1U), bits);
    state = next[static_cast<std::size_t>(static_cast<std::int32_t>(state >> bits) + s.find)];
  }
  void end(bit_writer &out) const noexcept { out.put(state & ((1U << log) - 1U), log); }
};

/** @brief Makes the counts add up to 2^log. Those below 1 are -1, which is a whole state as well. Each symbol that is
 * there gets one, so there must not be more than states. */
RELOCO_NOINLINE inline void normalize(span<const std::uint32_t> count, std::uint32_t total, unsigned log,
                                      span<std::int16_t> out) noexcept {
  const std::int32_t size = 1 << log;
  std::int32_t left = size;
  std::size_t largest = 0;
  for (std::size_t s = 0; s < count.size(); ++s) {
    const std::uint64_t scaled = std::uint64_t{count[s]} << log;
    std::int32_t n = 0;
    if (count[s] != 0) {
      n = scaled < total ? -1 : static_cast<std::int32_t>((scaled + total / 2U) / total);
      left -= n < 0 ? 1 : n;
    }
    out[s] = static_cast<std::int16_t>(n);
    largest = out[s] > out[largest] ? s : largest;
  }
  while (left != 0) {
    if (left > 0 || out[largest] + left > out[largest] / 2) {
      out[largest] = static_cast<std::int16_t>(out[largest] + left);
      return;
    }
    // Too many small ones for the largest alone.
    --out[largest];
    ++left;
    for (std::size_t s = 0; s < count.size(); ++s) {
      largest = out[s] > out[largest] ? s : largest;
    }
  }
}

/** @brief Writes how often each symbol is, as decoders want it. */
RELOCO_NOINLINE inline void put_counts(bit_writer &out, span<const std::int16_t> normal, unsigned log) noexcept {
  out.put(log - 5U, 4);
  unsigned bits = log + 1U;
  std::int32_t threshold = 1 << log;
  std::int32_t left = threshold + 1;
  bool after_zero = false;
  for (std::size_t s = 0; s < normal.size() && left > 1;) {
    if (after_zero) {
      std::size_t zeros = 0;
      while (normal[s + zeros] == 0) { // something follows, as not all states are taken
        ++zeros;
      }
      s += zeros;
      for (; zeros >= 3; zeros -= 3) {
        out.put(3, 2);
      }
      out.put(zeros, 2);
    }
    std::int32_t n = normal[s++];
    const std::int32_t most = 2 * threshold - 1 - left;
    left -= n < 0 ? -n : n;
    ++n;
    after_zero = n == 1;
    n += n >= threshold ? most : 0;
    out.put(static_cast<std::uint32_t>(n), bits - (n < most ? 1U : 0U));
    while (left < threshold) {
      --bits;
      threshold >>= 1U;
    }
  }
  out.align();
}

/** @brief Makes the code: the reverse of what decoders make of the same counts. */
RELOCO_NOINLINE inline fse_writer make_writer(span<const std::int16_t> normal, unsigned log, span<std::uint8_t> spread,
                                              span<std::uint16_t> next RELOCO_LIFETIMEBOUND,
                                              span<fse_step> steps RELOCO_LIFETIMEBOUND) noexcept {
  const std::size_t size = std::size_t{1} << log;
  std::size_t high = size - 1U;
  for (std::size_t s = 0; s < normal.size(); ++s) {
    if (normal[s] == -1) {
      spread[high--] = static_cast<std::uint8_t>(s);
    }
  }
  const std::size_t step = (size >> 1U) + (size >> 3U) + 3U;
  std::size_t at = 0;
  std::uint32_t total = 0;
  for (std::size_t s = 0; s < normal.size(); ++s) {
    for (std::int32_t i = 0; i < normal[s]; ++i) {
      spread[at] = static_cast<std::uint8_t>(s);
      do {
        at = (at + step) & (size - 1U);
      } while (at > high);
    }
    const std::uint32_t n = normal[s] < 0 ? 1U : static_cast<std::uint32_t>(normal[s]);
    if (n == 0) {
      steps[s] = fse_step{};
      continue;
    }
    const unsigned bits = n == 1 ? log : log - log2_of(n - 1U);
    steps[s] = {(std::uint32_t{bits} << 16U) - (n << bits),
                static_cast<std::int32_t>(total) - static_cast<std::int32_t>(n)};
    total += n;
  }
  // The states of each symbol in a row. `find` counts from n, the least value that a state has after its bits.
  array<std::uint16_t, 53> place{};
  std::uint32_t sum = 0;
  for (std::size_t s = 0; s < normal.size(); ++s) {
    place[s] = static_cast<std::uint16_t>(sum);
    sum += normal[s] < 0 ? 1U : static_cast<std::uint32_t>(normal[s]);
  }
  for (std::size_t i = 0; i < size; ++i) {
    next[place[spread[i]]++] = static_cast<std::uint16_t>(size + i);
  }
  return {next, steps, log, 0};
}

/** @brief The bits that the symbols take, in parts of 256, with a code that has these counts; nothing if it does not
 * have one of them. */
[[nodiscard]] RELOCO_NOINLINE inline optional<std::uint64_t>
cost_of(span<const std::uint32_t> count, span<const std::int16_t> normal, unsigned log) noexcept {
  std::uint64_t sum = 0;
  for (std::size_t s = 0; s < count.size(); ++s) {
    if (count[s] == 0) {
      continue;
    }
    if (s >= normal.size() || normal[s] == 0) {
      return nullopt;
    }
    sum += std::uint64_t{count[s]} *
           (std::uint64_t{log} * 256U - (normal[s] < 0 ? 0U : log2_of_256(static_cast<std::uint32_t>(normal[s]))));
  }
  return sum;
}

/** @brief The little-endian number of the four bytes at @p at, which are there. */
[[nodiscard]] inline std::uint32_t four_at(span<const std::byte> in, std::size_t at) noexcept {
  std::uint32_t v = 0;
  RELOCO_UNSAFE("callers have compared at + 4 with the size") {
    for (std::size_t i = 0; i < 4; ++i) {
      v |= std::to_integer<std::uint32_t>(in.unchecked_at(at + i)) << (8U * i);
    }
  }
  return v;
}
/** @brief Where chains of places with the bytes @p v begin, in a table of @p size, a power of 2. */
[[nodiscard]] constexpr std::size_t slot_of(std::uint32_t v, std::size_t size) noexcept {
  return (v * 0x9E3779B1U >> 14U) & (size - 1U);
}

/** @brief The codes for the lengths of a Huffman code, 11 at most, the longest first: how long that is. */
RELOCO_NOINLINE inline unsigned assign_codes(const array<std::uint8_t, 256> &length,
                                             array<std::uint16_t, 256> &codes) noexcept {
  array<std::uint16_t, 13> next{};
  for (const std::uint8_t l : length) {
    ++next[l];
  }
  std::uint32_t code = 0;
  unsigned longest = 0;
  for (unsigned l = 11; l != 0; --l) {
    const std::uint32_t n = next[l];
    longest = n != 0 ? std::max(longest, l) : longest;
    next[l] = static_cast<std::uint16_t>(code);
    code = (code + n) >> 1U;
  }
  for (std::size_t s = 0; s < length.size(); ++s) {
    const std::uint8_t l = length[s];
    codes[s] = l != 0 ? next[l]++ : std::uint16_t{0};
  }
  return longest;
}

/** @brief Reads one of the FSE codes of a dictionary, and makes it one to write with: the bytes it took. */
template <std::size_t States, std::size_t Symbols>
[[nodiscard]] result<std::size_t> load_table(span<const std::byte> in, code_reader &reader, span<std::uint8_t> spread,
                                             known_table<States, Symbols> &to) noexcept {
  unsigned log = 0;
  std::size_t symbols = 0;
  const auto n = reader.read_counts(in, log2_of(static_cast<std::uint32_t>(States)),
                                    static_cast<unsigned>(Symbols - 1U), log, symbols);
  if (!n) {
    return n;
  }
  to.normal = {};
  to.normal.as_span().first(symbols).copy_from(reader.counts.as_span().first(symbols));
  to.log = static_cast<std::uint8_t>(log);
  (void)make_writer(to.normal, log, spread, to.table.next, to.table.steps);
  return n;
}
/** @brief Reads all codes of a dictionary: what comes after them is the content. */
[[nodiscard]] RELOCO_NOINLINE inline result<span<const std::byte>>
load_codes(span<const std::byte> in RELOCO_LIFETIMEBOUND, dictionary_codes &codes) noexcept {
  const auto h = codes.reader.read_huffman(in);
  if (!h) {
    return reloco::unexpected(h.error());
  }
  codes.huffman_length = {};
  for (std::size_t s = 0; s < h->count; ++s) {
    const std::uint8_t w = codes.reader.weights[s];
    codes.huffman_length[s] = static_cast<std::uint8_t>(w != 0 ? h->log + 1U - w : 0U);
  }
  (void)assign_codes(codes.huffman_length, codes.huffman_code);
  span<const std::byte> rest = in.subspan(h->used);
  auto n = load_table(rest, codes.reader, codes.spread, codes.offsets);
  if (!n) {
    return reloco::unexpected(n.error());
  }
  rest = rest.subspan(*n);
  n = load_table(rest, codes.reader, codes.spread, codes.match_lengths);
  if (!n) {
    return reloco::unexpected(n.error());
  }
  rest = rest.subspan(*n);
  n = load_table(rest, codes.reader, codes.spread, codes.literal_lengths);
  if (!n) {
    return reloco::unexpected(n.error());
  }
  rest = rest.subspan(*n);
  const auto last = dictionary_offsets(rest, rest.size() < 12 ? 0 : rest.size() - 12U);
  if (!last) {
    return reloco::unexpected(last.error());
  }
  codes.last = *last;
  return rest.subspan(12);
}

RELOCO_API result<dictionary_info> load_dictionary(span<const std::byte> in, dictionary_space to) noexcept {
  const dictionary_parts parts = split_dictionary(in);
  span<const std::byte> content = parts.rest;
  if (parts.id) {
    const auto rest = load_codes(parts.rest, to.codes);
    if (!rest) {
      return reloco::unexpected(rest.error());
    }
    content = *rest;
  }
  content = content.last(std::min(content.size(), to.content.size()));
  to.content.first(content.size()).copy_from(content);
  to.head.fill(0);
  for (std::size_t at = 0; content.size() - at >= 4; ++at) {
    std::uint32_t &first = to.head[slot_of(four_at(content, at), to.head.size())];
    to.previous[at] = first;
    first = static_cast<std::uint32_t>(at);
  }
  return dictionary_info{content.size(), parts.id};
}

/** @brief Compresses one buffer, block by block. */
class RELOCO_POINTER packer {
public:
  packer(span<const std::byte> in RELOCO_LIFETIMEBOUND, span<std::byte> out RELOCO_LIFETIMEBOUND,
         const pack_space &work RELOCO_LIFETIMEBOUND, const dictionary_view &dictionary RELOCO_LIFETIMEBOUND,
         const zstd_options &options) noexcept
      : in_(in), out_(out), head_(work.head), previous_(work.previous), literals_(work.literals),
        sequences_(work.sequences), t_(work.tables), known_(dictionary), checksum_(options.checksum),
        id_(options.id ? dictionary.id : 0U), depth_(options.level == zstd_level::fastest    ? 4U
                                                     : options.level == zstd_level::balanced ? 24U
                                                                                             : 768U),
        ahead_(options.level == zstd_level::fastest    ? 0U
               : options.level == zstd_level::balanced ? 1U
                                                       : 2U),
        hurry_(options.level == zstd_level::smallest ? 31U : 8U) {
    if (known_.codes) {
      t_.old_length = known_.codes->huffman_length;
      t_.old_code = known_.codes->huffman_code;
      repeated_ = known_.codes->last;
      has_old_ = true;
      has_known_ = true;
    }
  }

  [[nodiscard]] result<std::size_t> run() noexcept {
    head_.fill(0);
    if (!put_header()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    std::size_t at = 0;
    do {
      const std::size_t end = find_sequences(at, std::min(in_.size() - at, literals_.size()));
      if (!put_block(at, end)) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      at = end;
    } while (at < in_.size());
    if (!checksum_) {
      return size_;
    }
    if (out_.size() - size_ < 4) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    xxh64_hasher hash;
    hash.write(in_);
    put_le(hash.finish() & 0xFFFF'FFFFU, 4);
    return size_;
  }

private:
  using offsets_type = array<std::uint32_t, 3>;
  struct match {
    std::uint32_t length{0};
    std::uint32_t distance{0};
    std::int32_t gain{0}; // bits, more or less
  };

  void put_le(std::uint64_t v, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
      out_[size_++] = static_cast<std::byte>(v >> (8U * i) & 0xFFU);
    }
  }
  [[nodiscard]] bool put_header() noexcept {
    const std::uint64_t size = in_.size();
    const bool single = size <= previous_.size(); // the window is the content
    const unsigned form = size < 256 ? 0U : size < 65'536U + 256U ? 1U : size <= 0xFFFF'FFFFU ? 2U : 3U;
    const unsigned id_form = id_ == 0 ? 0U : id_ < 0x100U ? 1U : id_ < 0x1'0000U ? 2U : 3U;
    const std::size_t id_size = id_form == 3 ? 4U : id_form;
    if (out_.size() < 5U + id_size + (single ? 0U : 1U) + (std::size_t{1} << form)) {
      return false;
    }
    put_le(0xFD2FB528U, 4);
    put_le(form << 6U | (single ? 0x20U : 0U) | (checksum_ ? 4U : 0U) | id_form, 1);
    if (!single) {
      put_le((log2_of(static_cast<std::uint32_t>(previous_.size())) - 10U) << 3U, 1);
    }
    put_le(id_, id_size);
    put_le(form == 1 ? size - 256U : size, std::size_t{1} << form);
    return true;
  }

  // ---- repetitions: chains of earlier places with the same four bytes ----

  [[nodiscard]] std::uint32_t four(std::size_t at) const noexcept { return four_at(in_, at); }
  [[nodiscard]] std::size_t slot(std::uint32_t v) const noexcept { return slot_of(v, head_.size()); }
  /** @brief Everything before @p to can be found from now on. */
  void note_to(std::size_t to) noexcept {
    const std::size_t last = in_.size() < 4 ? 0 : std::min(to, in_.size() - 3U);
    for (; noted_ < last; ++noted_) {
      RELOCO_UNSAFE("slot() is below the size of head_, and the mask is that of previous_, whose size is 2^n") {
        std::uint32_t &first = head_.unchecked_at(slot(four(noted_)));
        previous_.unchecked_at(noted_ & (previous_.size() - 1U)) = first;
        first = static_cast<std::uint32_t>(noted_ & 0xFFFF'FFFFU);
      }
    }
  }
  /** @brief How many bytes are the same at @p at and @p distance before it, up to @p end. */
  [[nodiscard]] std::size_t same(std::size_t at, std::size_t distance, std::size_t end) const noexcept {
    std::size_t n = 0;
    RELOCO_UNSAFE("at + n is below end, which is in the input, and distance is at most at") {
      while (end - at - n >= 8) {
        std::uint64_t a = 0;
        std::uint64_t b = 0;
        std::memcpy(&a, in_.data() + at + n, 8);
        std::memcpy(&b, in_.data() + at + n - distance, 8);
        if (a != b) {
          break;
        }
        n += 8;
      }
      while (n < end - at && in_.unchecked_at(at + n) == in_.unchecked_at(at + n - distance)) {
        ++n;
      }
    }
    return n;
  }
  /** @brief Whether what is @p distance before @p at can be said: in the window, or in the dictionary, as long as the
   * window has not left the beginning. */
  [[nodiscard]] bool reaches(std::size_t at, std::size_t distance) const noexcept {
    return distance <= at ? distance <= previous_.size()
                          : at <= previous_.size() && distance - at <= known_.content.size();
  }
  /** @brief The byte @p distance before @p at, which `reaches` has said to be there. */
  [[nodiscard]] std::byte before(std::size_t at, std::size_t distance) const noexcept {
    return distance <= at ? in_[at - distance] : known_.content[known_.content.size() - (distance - at)];
  }
  /** @brief As `same`, for any distance that `reaches`: a repetition may begin in the dictionary, and go on with the
   * beginning of the input. */
  [[nodiscard]] std::size_t same_anywhere(std::size_t at, std::size_t distance, std::size_t end) const noexcept {
    if (distance <= at) {
      return same(at, distance, end);
    }
    const span<const std::byte> old = known_.content.last(distance - at);
    const span<const std::byte> now = in_.subspan(at, std::min(old.size(), end - at));
    std::size_t n = 0;
    while (n < now.size() && now[n] == old[n]) {
      ++n;
    }
    return n < old.size() ? n : n + same(at + n, distance, end);
  }
  /** @brief The best repetition at @p at of something in the dictionary, if it is better than @p best. */
  void find_known(std::size_t at, std::size_t end, std::uint32_t here, match &best) const noexcept {
    const std::size_t size = known_.content.size();
    if (size < 4 || at > previous_.size()) {
      return;
    }
    std::size_t place = known_.head[slot_of(here, known_.head.size())];
    std::size_t last = size;
    std::size_t longest = 3;
    for (unsigned left = depth_; left != 0 && place < last; --left) { // to the front, until there is no more
      if (size - place >= 4 && four_at(known_.content, place) == here) {
        const std::size_t distance = at + (size - place);
        const std::size_t n = same_anywhere(at, distance, end);
        if (n > longest) {
          longest = n;
          const std::int32_t gain = gain_of(n, distance);
          if (gain > best.gain) {
            best = {static_cast<std::uint32_t>(n), static_cast<std::uint32_t>(distance), gain};
          }
        }
      }
      last = place;
      place = known_.previous[place];
    }
  }
  /** @brief The bits that are saved by @p n bytes from @p distance before. */
  [[nodiscard]] std::int32_t gain_of(std::size_t n, std::size_t distance) const noexcept {
    return (static_cast<std::int32_t>(n) * literal_cost_ >> 4U) -
           static_cast<std::int32_t>(log2_of(static_cast<std::uint32_t>(distance))) - 7;
  }
  /** @brief The best repetition at @p at, before which there are literals from @p from on. The places are kept modulo
   * 2^32, so an old one may be taken for a newer: harmless, since the bytes are compared, and distances only grow along
   * a chain. */
  [[nodiscard]] match find(std::size_t at, std::size_t from, std::size_t end) noexcept {
    match best;
    if (end - at < 4) {
      return best;
    }
    const std::uint32_t here = four(at);
    // One of the last distances costs nearly nothing.
    for (std::size_t i = at == from ? 1 : 0; i < repeated_.size(); ++i) {
      const std::uint32_t distance = repeated_[i];
      if (!reaches(at, distance) || (distance <= at && ((four(at - distance) ^ here) & 0xFF'FFFFU) != 0)) {
        continue;
      }
      const auto n = static_cast<std::uint32_t>(same_anywhere(at, distance, end));
      if (n < 3) {
        continue;
      }
      const std::int32_t gain = (static_cast<std::int32_t>(n) * literal_cost_ >> 4U) - 2;
      if (gain > best.gain) {
        best = {n, distance, gain};
      }
    }
    note_to(at);
    std::uint32_t candidate = head_[slot(here)];
    std::size_t before = 0;
    std::size_t longest = 3;
    for (unsigned left = depth_; left != 0; --left) {
      const std::size_t distance =
          static_cast<std::uint32_t>(static_cast<std::uint32_t>(at & 0xFFFF'FFFFU) - candidate);
      if (distance <= before || distance > previous_.size() || distance > at) {
        break;
      }
      RELOCO_UNSAFE("distance is at most at, longest is at most end - at, and the mask is that of previous_") {
        if (longest < end - at && in_.unchecked_at(at + longest) == in_.unchecked_at(at + longest - distance) &&
            four(at - distance) == here) {
          const std::size_t n = same(at, distance, end);
          if (n > longest) {
            longest = n;
            const std::int32_t gain = gain_of(n, distance);
            if (gain > best.gain) {
              best = {static_cast<std::uint32_t>(n), static_cast<std::uint32_t>(distance), gain};
            }
            if (at + n == end) {
              break;
            }
          }
        }
        before = distance;
        candidate = previous_.unchecked_at((at - distance) & (previous_.size() - 1U));
      }
    }
    find_known(at, end, here, best);
    return best;
  }

  /** @brief How @p distance is written after literals or none, and the last three after that. */
  [[nodiscard]] std::uint32_t take_distance(std::uint32_t distance, bool literals) noexcept {
    std::uint32_t code = 0; // the place in the list, or 3 for one less than the first
    while (code < 3 && repeated_[code] != distance) {
      ++code;
    }
    std::uint32_t written = distance + 3U;
    if (!literals && code == 0) {
      code = 3; // cannot be said
    } else if (code < 3) {
      written = literals ? code + 1U : code;
    }
    if (code == 1) {
      repeated_ = offsets_type{distance, repeated_[0], repeated_[2]};
    } else if (code != 0) {
      repeated_ = offsets_type{distance, repeated_[0], repeated_[1]};
    }
    return written;
  }

  /** @brief How many bits a byte of @p data takes with a code for all of it: what a repetition has to be better than.
   */
  void weigh_literals(span<const std::byte> data) noexcept {
    t_.count.as_span().fill(0);
    for (const std::byte b : data) {
      ++t_.count[std::to_integer<std::size_t>(b)];
    }
    const optional<std::uint64_t> known = has_known_ ? bits_with(t_.old_length) : nullopt;
    std::uint64_t bits = known ? *known * 256U : 0U;
    for (const std::uint32_t n : t_.count) {
      bits += n != 0 && !known
                  ? std::uint64_t{n} * (log2_of_256(static_cast<std::uint32_t>(data.size())) - log2_of_256(n))
                  : 0U;
    }
    literal_cost_ = data.empty() ? 0 : static_cast<std::int32_t>(bits / data.size() / 16U);
    literal_cost_ = std::max(literal_cost_, 16); // a code has no less than one
  }

  /** @brief Finds the repetitions of a block of at most @p size bytes: where it ends. */
  [[nodiscard]] RELOCO_NOINLINE std::size_t find_sequences(std::size_t begin, std::size_t size) noexcept {
    before_ = repeated_;
    used_ = 0;
    weigh_literals(in_.subspan(begin, size));
    literals_used_ = 0;
    const std::size_t end = saturating_sum(begin, size);
    std::size_t from = begin; // the literals that no sequence has yet
    std::size_t at = begin;
    while (at < end) {
      match held = find(at, from, end);
      if (held.length == 0) {
        at += 1U + ((at - from) >> hurry_); // faster through what does not repeat
        continue;
      }
      for (unsigned i = 1; i <= ahead_ && i < end - at && held.length < 256; ++i) { // is a later one better?
        const match other = find(at + i, from, end);
        if (other.gain > held.gain + 3 + static_cast<std::int32_t>(i)) {
          held = other;
          at += i;
          i = 0;
        }
      }
      while (at > from && reaches(at - 1U, held.distance) && in_[at - 1U] == before(at - 1U, held.distance)) {
        --at;
        ++held.length;
      }
      sequence &s = sequences_[used_++];
      s.literals = static_cast<std::uint32_t>(at - from);
      s.length = held.length;
      s.offset = take_distance(held.distance, at != from);
      take_literals(from, at);
      at += held.length;
      from = at;
      if (used_ == sequences_.size()) {
        return at;
      }
    }
    take_literals(from, end);
    return end;
  }
  void take_literals(std::size_t from, std::size_t to) noexcept {
    literals_.subspan(literals_used_, to - from).copy_from(in_.subspan(from, to - from));
    literals_used_ += to - from;
  }

  // ---- blocks ----

  [[nodiscard]] bool put_block(std::size_t from, std::size_t to) noexcept {
    const std::uint32_t last = to == in_.size() ? 1U : 0U;
    const span<const std::byte> data = in_.subspan(from, to - from);
    if (out_.size() - size_ < 3) {
      return false;
    }
    changed_ = false;
    if (data.size() > 3 && same(from + 1U, 1, to) == data.size() - 1U) {
      if (out_.size() - size_ < 4) {
        return false;
      }
      repeated_ = before_;
      put_le(last | 1U << 1U | static_cast<std::uint32_t>(data.size()) << 3U, 3);
      put_le(std::to_integer<std::uint64_t>(data[0]), 1);
      return true;
    }
    if (data.size() > 8) {
      const span<std::byte> room = out_.subspan(size_ + 3U);
      const std::size_t n = pack(room.first(std::min(room.size(), data.size() - 1U)));
      if (n != 0) {
        put_le(last | 2U << 1U | static_cast<std::uint32_t>(n) << 3U, 3);
        size_ += n;
        return true;
      }
    }
    repeated_ = before_; // the decoder sees no sequences and no code
    has_old_ = has_old_ && !changed_;
    if (out_.size() - size_ - 3U < data.size()) {
      return false;
    }
    put_le(last | static_cast<std::uint32_t>(data.size()) << 3U, 3);
    out_.subspan(size_, data.size()).copy_from(data);
    size_ += data.size();
    return true;
  }
  /** @brief The inside of a compressed block; 0 if there is no room for it. */
  [[nodiscard]] std::size_t pack(span<std::byte> out) noexcept {
    const std::size_t literals = pack_literals(out);
    if (literals == 0) {
      return 0;
    }
    const std::size_t rest = pack_sequences(out.subspan(literals));
    if (rest == 0 || rest > out.size() - literals) {
      return 0;
    }
    has_known_ = has_known_ && used_ == 0; // from now on the last codes are others
    return literals + rest;
  }

  // ---- literals ----

  /** @brief The bits of all literals with a code; nothing if it does not have one of them. */
  [[nodiscard]] optional<std::uint64_t> bits_with(span<const std::uint8_t> length) const noexcept {
    std::uint64_t bits = 0;
    for (std::size_t s = 0; s < t_.count.size(); ++s) {
      if (t_.count[s] != 0 && length[s] == 0) {
        return nullopt;
      }
      bits += std::uint64_t{t_.count[s]} * length[s];
    }
    return bits;
  }
  [[nodiscard]] RELOCO_NOINLINE std::size_t pack_literals(span<std::byte> out) noexcept {
    const span<const std::byte> data = literals_.first(literals_used_);
    t_.count.as_span().fill(0);
    for (const std::byte b : data) {
      ++t_.count[std::to_integer<std::size_t>(b)];
    }
    std::uint32_t most = 0;
    for (const std::uint32_t n : t_.count) {
      most = std::max(most, n);
    }
    if (most == data.size() && data.size() > 3) {
      return put_plain(out, 1, data);
    }
    if (data.size() < (has_known_ ? 6U : 32U) || (!has_known_ && most <= data.size() / 128U)) {
      return put_plain(out, 0, data);
    }
    // A new code, or the last one again.
    make_code(most);
    array<std::byte, 129> tree{};
    const std::size_t tree_size = put_weights(tree);
    const optional<std::uint64_t> fresh = tree_size != 0 ? bits_with(t_.huffman_length) : nullopt;
    const optional<std::uint64_t> old = has_old_ ? bits_with(t_.old_length) : nullopt;
    const bool again = old && (!fresh || *old <= saturating_sum(*fresh, saturating_product(8U, tree_size)));
    if (!again && !fresh) {
      return put_plain(out, 0, data);
    }
    const std::uint64_t expected = again ? *old / 8U : *fresh / 8U + tree_size;
    const std::size_t more = has_known_ ? 3U : data.size() / 64U + 8U; // every byte counts in a small message
    if (saturating_sum(expected, more) >= data.size()) {
      return put_plain(out, 0, data);
    }
    const bool four = data.size() >= (again && has_known_ ? 1024U : 256U);
    const unsigned form = !four ? 0U : data.size() < 1024 ? 1U : data.size() < 16384 ? 2U : 3U;
    const std::size_t head = form < 2 ? 3U : form + 2U;
    std::size_t at = head;
    if (out.size() < head + (again ? 0 : tree_size) + (four ? 6U : 0U)) {
      return 0;
    }
    if (!again) {
      out.subspan(at, tree_size).copy_from(tree.as_span().first(tree_size));
      at += tree_size;
      t_.old_length = t_.huffman_length;
      t_.old_code = t_.huffman_code;
      changed_ = true;
      has_old_ = true;
    }
    if (four) {
      const std::size_t jump = at;
      const std::size_t part = (data.size() + 3U) / 4U;
      at += 6;
      for (std::size_t i = 0; i < 4; ++i) {
        const span<const std::byte> some = data.subspan(i * part, i < 3 ? part : data.size() - 3U * part);
        const std::size_t n = put_stream(out.subspan(at), some);
        if (n == 0 || n > 0xFFFF) {
          return 0;
        }
        if (i < 3) {
          out[jump + 2U * i] = static_cast<std::byte>(n & 0xFFU);
          out[jump + 2U * i + 1U] = static_cast<std::byte>(n >> 8U);
        }
        at += n;
      }
    } else {
      const std::size_t n = put_stream(out.subspan(at), data);
      if (n == 0) {
        return 0;
      }
      at += n;
    }
    const unsigned bits = form < 2 ? 10U : form == 2 ? 14U : 18U;
    if ((at - head) >> bits != 0) {
      return 0;
    }
    const std::uint64_t sizes =
        (again ? 3U : 2U) | form << 2U | std::uint64_t{data.size()} << 4U | std::uint64_t{at - head} << (4U + bits);
    for (std::size_t i = 0; i < head; ++i) {
      out[i] = static_cast<std::byte>(sizes >> (8U * i) & 0xFFU);
    }
    return at;
  }
  /** @brief The literals as they are (@p kind 0), or one of them for all (1). */
  [[nodiscard]] static std::size_t put_plain(span<std::byte> out, unsigned kind, span<const std::byte> data) noexcept {
    const std::size_t head = data.size() < 32 ? 1U : data.size() < 4096 ? 2U : 3U;
    const std::size_t body = kind == 0 ? data.size() : 1U;
    if (out.size() < head + body) {
      return 0;
    }
    const std::size_t sizes = kind | (head == 1 ? data.size() << 3U : (head == 2 ? 4U : 12U) | data.size() << 4U);
    for (std::size_t i = 0; i < head; ++i) {
      out[i] = static_cast<std::byte>(sizes >> (8U * i) & 0xFFU);
    }
    out.subspan(head, body).copy_from(data.first(body));
    return head + body;
  }
  /** @brief A Huffman code of at most 11 bits for what was counted. */
  RELOCO_NOINLINE void make_code(std::uint32_t most) noexcept {
    const unsigned less = most > 0xFFFFU ? log2_of(most) - 15U : 0U;
    for (std::size_t s = 0; s < t_.count.size(); ++s) {
      const std::uint32_t n = t_.count[s];
      t_.frequency[s] = static_cast<std::uint16_t>(n != 0 ? std::max(n >> less, 1U) : 0U);
    }
    deflater::code_lengths(t_.frequency, t_.huffman_length, 11, t_.scratch, t_.order);
    longest_ = assign_codes(t_.huffman_length, t_.huffman_code);
  }
  /** @brief How long the codes are, for the decoder: bytes written, 0 if it cannot be said. */
  [[nodiscard]] RELOCO_NOINLINE std::size_t put_weights(span<std::byte> out) noexcept {
    std::size_t n = 256;
    while (t_.huffman_length[n - 1U] == 0) {
      --n;
    }
    --n; // the last one follows from the others
    array<std::uint32_t, 12> count{};
    for (std::size_t s = 0; s < n; ++s) {
      const std::uint8_t l = t_.huffman_length[s];
      t_.weights[s] = static_cast<std::uint8_t>(l != 0 ? longest_ + 1U - l : 0U);
      ++count[t_.weights[s]];
    }
    const std::size_t plain = n <= 128 ? 1U + (n + 1U) / 2U : 0U;
    const std::size_t packed = pack_weights(out.subspan(1), n, count);
    if (packed != 0 && packed < 128 && (plain == 0 || packed + 1U < plain)) {
      out[0] = static_cast<std::byte>(packed);
      return packed + 1U;
    }
    if (plain != 0) {
      t_.weights[n] = 0;
      out[0] = static_cast<std::byte>(127U + n);
      for (std::size_t i = 0; i < n; i += 2) {
        out[1U + i / 2U] = static_cast<std::byte>(t_.weights[i] << 4U | t_.weights[i + 1U]);
      }
    }
    return plain;
  }
  [[nodiscard]] RELOCO_NOINLINE std::size_t pack_weights(span<std::byte> out, std::size_t n,
                                                         const array<std::uint32_t, 12> &count) noexcept {
    std::uint32_t most = 0;
    std::uint32_t kinds = 0;
    for (const std::uint32_t c : count) {
      most = std::max(most, c);
      kinds += c != 0 ? 1U : 0U;
    }
    if (n < 4 || kinds < 2 || most == 1) {
      return 0;
    }
    const unsigned log = n > 64 ? 6 : 5;
    const span<std::int16_t> normal = t_.normal.as_span().first(count.size());
    normalize(count, static_cast<std::uint32_t>(n), log, normal);
    bit_writer bits{out};
    put_counts(bits, normal, log);
    fse_writer even = make_writer(normal, log, t_.spread, t_.match_lengths.next, t_.match_lengths.steps);
    fse_writer odd = even;
    // Two states take turns, the first with the first symbol. All is written backwards.
    (n % 2 != 0 ? even : odd).begin(t_.weights[n - 1U]);
    (n % 2 != 0 ? odd : even).begin(t_.weights[n - 2U]);
    for (std::size_t i = n - 2U; i-- != 0;) {
      (i % 2 == 0 ? even : odd).put(bits, t_.weights[i]);
    }
    odd.end(bits);
    even.end(bits);
    bits.close();
    return bits.full ? 0 : bits.size;
  }
  [[nodiscard]] RELOCO_NOINLINE std::size_t put_stream(span<std::byte> out, span<const std::byte> data) const noexcept {
    bit_writer bits{out};
    const pack_tables &t = t_;
    RELOCO_UNSAFE("i is below the size of the data, and a byte is below 256") {
      for (std::size_t i = data.size(); i-- != 0;) {
        const auto s = std::to_integer<std::size_t>(data.unchecked_at(i));
        bits.put(t.old_code.as_span().unchecked_at(s), t.old_length.as_span().unchecked_at(s));
      }
    }
    bits.close();
    return bits.full ? 0 : bits.size;
  }

  // ---- sequences ----

  /** @brief What it takes to choose a code. */
  struct RELOCO_POINTER choice {
    std::uint32_t total;
    span<const std::uint32_t> counts; // for the symbols there are, and more
    span<std::int16_t> normals;
    span<std::uint8_t> spread;
    span<const std::int8_t> usual;
    unsigned usual_log;
    unsigned max_log;
  };
  /** @brief How the codes of one kind are written: chooses it, writes its table, and gives the mode. */
  template <std::size_t States, std::size_t Symbols>
  [[nodiscard]] RELOCO_NOINLINE static unsigned
  choose(bit_writer &out, const choice &how, fse_writer_table<States, Symbols> &table RELOCO_LIFETIMEBOUND,
         optional<const known_table<States, Symbols> &> known, fse_writer &code) noexcept {
    const span<const std::uint32_t> count = how.counts.first(Symbols);
    const span<std::int16_t> normal = how.normals.first(Symbols);
    unsigned log = 0;
    const unsigned mode =
        choose_counts(out, how, count, normal, known ? known->normal.as_span() : span<const std::int16_t>(),
                      known ? known->log : 0U, log);
    if (mode == 1) { // a code of no bits
      table.steps.as_span().fill(fse_step{});
      table.next.as_span().fill(0);
      code = fse_writer{table.next, table.steps, 0, 0};
    } else if (mode == 3) {
      code = fse_writer{known->table.next, known->table.steps, known->log, 0};
    } else {
      code = make_writer(normal, log, how.spread, table.next, table.steps);
    }
    return mode;
  }
  [[nodiscard]] RELOCO_NOINLINE static unsigned choose_counts(bit_writer &out, const choice &how,
                                                              span<const std::uint32_t> count,
                                                              span<std::int16_t> normal, span<const std::int16_t> known,
                                                              unsigned known_log, unsigned &log) noexcept {
    std::uint32_t kinds = 0;
    unsigned last = 0;
    for (std::size_t s = 0; s < count.size(); ++s) {
      kinds += count[s] != 0 ? 1U : 0U;
      last = count[s] != 0 ? static_cast<unsigned>(s) : last;
    }
    if (kinds == 1 && how.total > 2) {
      out.byte(last);
      return 1;
    }
    // A table of its own, if that is worth its place.
    const std::size_t begin = out.size;
    const bool was_full = out.full;
    unsigned own_log = 5;
    optional<std::uint64_t> own;
    if (kinds > 1) {
      own_log = std::min(how.max_log, std::max(log2_of(how.total), 6U) - 1U);
      while (std::uint32_t{1} << own_log < kinds + kinds / 2U) {
        ++own_log;
      }
      normalize(count, how.total, own_log, normal);
      put_counts(out, normal, own_log); // to see how much it is
      own = cost_of(count, normal, own_log).value_or(0) + 8U * 256U * (out.size - begin);
    }
    normal.fill(0);
    for (std::size_t s = 0; s < how.usual.size(); ++s) {
      normal[s] = how.usual[s];
    }
    const optional<std::uint64_t> shared = cost_of(count, normal, how.usual_log);
    const optional<std::uint64_t> old = known.empty() ? nullopt : cost_of(count, known, known_log);
    if (old && (!shared || *old <= *shared) && (!own || out.full || *old <= *own)) {
      out.size = begin;
      out.full = was_full;
      return 3;
    }
    if (shared && (!own || out.full || *shared <= *own)) {
      out.size = begin;
      out.full = was_full;
      log = how.usual_log;
      return 0;
    }
    if (!own) { // a code that the usual table does not have, once or twice
      out.byte(last);
      return 1;
    }
    log = own_log;
    normalize(count, how.total, log, normal);
    return 2;
  }
  /** @brief One of the codes of the dictionary, as long as the decoder has it. */
  template <typename Table>
  [[nodiscard]] optional<const Table &> known_code(Table dictionary_codes::*which) const noexcept {
    return has_known_ ? optional<const Table &>((*known_.codes).*which) : optional<const Table &>();
  }
  [[nodiscard]] RELOCO_NOINLINE std::size_t pack_sequences(span<std::byte> room) noexcept {
    bit_writer out{room};
    if (used_ < 128) {
      out.byte(static_cast<unsigned>(used_));
    } else if (used_ < 0x7F00) {
      out.byte(static_cast<unsigned>(used_ >> 8U) + 128U);
      out.byte(static_cast<unsigned>(used_ & 0xFFU));
    } else {
      out.byte(255);
      out.byte(static_cast<unsigned>((used_ - 0x7F00U) & 0xFFU));
      out.byte(static_cast<unsigned>((used_ - 0x7F00U) >> 8U));
    }
    if (used_ == 0) {
      return out.full ? 0 : out.size;
    }
    const std::size_t modes = out.size;
    out.byte(0);
    const span<const sequence> all = sequences_.first(used_);
    const auto total = static_cast<std::uint32_t>(used_);
    fse_writer literals{};
    fse_writer offsets{};
    fse_writer matches{};
    t_.count.as_span().fill(0);
    for (const sequence &s : all) {
      ++t_.count[literal_code(s.literals)];
    }
    unsigned mode = choose(out, {total, t_.count, t_.normal, t_.spread, usual_literal_lengths, 6, 9},
                           t_.literal_lengths, known_code(&dictionary_codes::literal_lengths), literals)
                    << 6U;
    t_.count.as_span().fill(0);
    for (const sequence &s : all) {
      ++t_.count[log2_of(s.offset)];
    }
    mode |= choose(out, {total, t_.count, t_.normal, t_.spread, usual_offsets, 5, 8}, t_.offsets,
                   known_code(&dictionary_codes::offsets), offsets)
            << 4U;
    t_.count.as_span().fill(0);
    for (const sequence &s : all) {
      ++t_.count[match_code(s.length)];
    }
    mode |= choose(out, {total, t_.count, t_.normal, t_.spread, usual_match_lengths, 6, 9}, t_.match_lengths,
                   known_code(&dictionary_codes::match_lengths), matches)
            << 2U;
    if (out.full) {
      return 0;
    }
    room[modes] = static_cast<std::byte>(mode);
    return put_sequences(out, all, literals, offsets, matches);
  }
  [[nodiscard]] RELOCO_NOINLINE static std::size_t put_sequences(bit_writer &out, span<const sequence> all,
                                                                 fse_writer &literals, fse_writer &offsets,
                                                                 fse_writer &matches) noexcept {
    for (std::size_t i = all.size(); i-- != 0;) {
      const sequence s = all[i];
      const unsigned l = literal_code(s.literals);
      const unsigned m = match_code(s.length);
      const unsigned o = log2_of(s.offset);
      if (i + 1U == all.size()) {
        matches.begin(m);
        offsets.begin(o);
        literals.begin(l);
      } else {
        offsets.put(out, o);
        matches.put(out, m);
        literals.put(out, l);
      }
      const length_code more_literals = literal_length_of(static_cast<std::uint8_t>(l));
      const length_code more_length = match_length_of(static_cast<std::uint8_t>(m));
      out.put(s.literals - more_literals.base, more_literals.bits);
      out.put(s.length - more_length.base, more_length.bits);
      out.put(s.offset - (1U << o), o);
    }
    matches.end(out);
    offsets.end(out);
    literals.end(out);
    out.close();
    return out.full ? 0 : out.size;
  }

  span<const std::byte> in_;
  span<std::byte> out_;
  std::size_t size_{0};
  span<std::uint32_t> head_;
  span<std::uint32_t> previous_;
  span<std::byte> literals_;
  span<sequence> sequences_;
  pack_tables &t_;
  dictionary_view known_;
  bool checksum_;
  std::uint32_t id_; // 0: not to be told
  unsigned depth_;
  unsigned ahead_;
  unsigned hurry_;
  std::int32_t literal_cost_{80}; // bits, in parts of 16
  std::size_t noted_{0};
  std::size_t used_{0};
  std::size_t literals_used_{0};
  offsets_type repeated_{1, 4, 8};
  offsets_type before_{1, 4, 8}; // what they were at the beginning of the block
  unsigned longest_{0};
  bool has_old_{false};   // the decoder has the code in old_length
  bool changed_{false};   // in this block
  bool has_known_{false}; // the decoder has the FSE codes of the dictionary, as no block has had others
};

} // namespace detail::zstd

RELOCO_API result<std::size_t> zstd_compress(span<const std::byte> in, span<std::byte> out,
                                             detail::zstd::pack_space work, zstd_level level) noexcept {
  return detail::zstd::packer(in, out, work, {}, {level, true, false}).run();
}

RELOCO_API result<std::size_t> zstd_compress(span<const std::byte> in, span<std::byte> out,
                                             detail::zstd::pack_space work, detail::zstd::dictionary_view dictionary,
                                             const zstd_options &options) noexcept {
  return detail::zstd::packer(in, out, work, dictionary, options).run();
}
