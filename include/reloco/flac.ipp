// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file flac.ipp
 * @brief Out-of-line bodies for `flac.hpp`. Included from there inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail::flac {

using crc8 = reloco::crc<crc8_params, crc_mode::table>;
using crc16 = reloco::crc<crc_params<std::uint16_t, 16, 0x8005, 0, false, false, 0, 0xFEE8>, crc_mode::table>;

/** @brief Bits, the highest of each byte first. After the end there are zeros, and `over()` says so. */
class RELOCO_POINTER bits {
public:
  explicit constexpr bits(span<const std::byte> all RELOCO_LIFETIMEBOUND) noexcept : all_(all) {}

  /** @brief A number of @p n bits, up to 32. */
  [[nodiscard]] constexpr std::uint32_t take(unsigned n) noexcept {
    if (have_ < n) {
      fill();
    }
    const auto v = static_cast<std::uint32_t>(next_ >> 32U >> (32U - n));
    drop(n);
    return v;
  }
  /** @brief The same with a sign, up to 33 bits. */
  [[nodiscard]] constexpr std::int64_t take_signed(unsigned n) noexcept {
    if (n > 32) {
      const std::uint64_t high = take(n - 32U);
      const std::uint64_t all = high << 32U | take(32);
      const std::uint64_t sign = std::uint64_t{1} << (n - 1U);
      return static_cast<std::int64_t>((all ^ sign) - sign);
    }
    const std::uint64_t sign = n == 0 ? 0 : std::uint64_t{1} << (n - 1U);
    return static_cast<std::int64_t>((take(n) ^ sign) - sign);
  }
  /** @brief The zeros before the next one, which is taken, too. */
  [[nodiscard]] constexpr std::uint32_t zeros() noexcept {
    std::uint32_t n = 0;
    while (next_ == 0) {
      n += have_;
      have_ = 0;
      if (at_ == all_.size()) {
        over_ = true;
        return n;
      }
      fill();
    }
    const unsigned here = leading_zeros(next_);
    drop(here + 1U);
    return n + here;
  }
  /** @brief A number as Rice wrote it: how often 2^@p low is in it as zeros, and then the rest in @p low bits. */
  [[nodiscard]] constexpr std::uint32_t rice(unsigned low) noexcept {
    if (have_ < 48) {
      fill();
    }
    const unsigned here = next_ == 0 ? 64U : leading_zeros(next_);
    if (saturating_sum(here, 1U, low) <= have_) { // most of them
      const std::uint64_t after = next_ << here << 1U;
      const auto rest = static_cast<std::uint32_t>(after >> 32U >> (32U - low));
      next_ = after << low;
      have_ -= here + 1U + low;
      return static_cast<std::uint32_t>(here) << low | rest;
    }
    const std::uint32_t high = zeros();
    return high << low | take(low);
  }
  /** @brief Leaves out the rest of a byte. */
  constexpr void align() noexcept { drop(have_ % 8U); }
  /** @brief The bytes taken so far; the last one may have some bits left. */
  [[nodiscard]] constexpr std::size_t position() const noexcept { return at_ - have_ / 8U; }
  /** @brief Whether more was taken than there is. */
  [[nodiscard]] constexpr bool over() const noexcept { return over_; }

private:
  constexpr void fill() noexcept {
    if (all_.size() - at_ >= 8) {
      std::uint64_t v = 0;
      RELOCO_UNSAFE("eight bytes are left") {
        v = unsafe_load<std::uint64_t, byte_order::big>(all_.unchecked_subspan(at_, 8));
      }
      const unsigned more = (64U - have_) / 8U;
      if (more > 0) {
        next_ |= v >> have_;
        have_ += more * 8U;
        at_ += more;
        next_ = have_ == 64 ? next_ : next_ >> (64U - have_) << (64U - have_);
      }
      return;
    }
    for (; have_ <= 56 && at_ < all_.size(); have_ += 8, ++at_) {
      next_ |= std::to_integer<std::uint64_t>(all_[at_]) << (56U - have_);
    }
  }
  constexpr void drop(unsigned n) noexcept { // up to 64
    if (n > have_) {
      over_ = true;
      next_ = 0;
      have_ = 0;
      return;
    }
    next_ = n == 64 ? 0 : next_ << n;
    have_ -= n;
  }

  span<const std::byte> all_;
  std::size_t at_{0};
  std::uint64_t next_{0}; // the next bits are the highest ones, and those after them are 0
  unsigned have_{0};
  bool over_{false};
};

/** @brief Why it cannot be read: there is not all of it, or it is wrong. */
[[nodiscard]] constexpr unexpected<error> failed(const bits &in) noexcept {
  return unexpected<error>(in.over() ? error::out_of_bounds : error::bad_message);
}

/** @brief What a block begins with. */
struct block_header {
  std::uint64_t first{0};
  std::uint32_t frames{0};
  std::uint8_t bits{0};
  std::uint8_t channels{0};
  std::uint8_t stereo{0}; // 0: each by itself; 1: left and side, 2: side and right, 3: mid and side
};

/** @brief A number of up to 36 bits in one to seven bytes. */
[[nodiscard]] inline result<std::uint64_t> read_number(bits &in) noexcept {
  const std::uint32_t head = in.take(8);
  if (head < 0x80) {
    return head;
  }
  const unsigned bytes = leading_zeros(~(head << 24U));
  if (bytes < 2 || bytes > 7) {
    return reloco::unexpected(error::bad_message);
  }
  std::uint64_t v = head & (0x7FU >> bytes);
  for (unsigned i = 1; i < bytes; ++i) {
    const std::uint32_t next = in.take(8);
    if (next >> 6U != 2 && !in.over()) {
      return reloco::unexpected(error::bad_message);
    }
    v = v << 6U | (next & 0x3FU);
  }
  return v;
}

[[nodiscard]] RELOCO_NOINLINE inline result<block_header> read_header(const flac_info &info, span<const std::byte> data,
                                                                      bits &in) noexcept {
  const std::uint32_t sync = in.take(16);
  if (in.over()) {
    return reloco::unexpected(error::out_of_bounds);
  }
  if (sync >> 1U != 0x7FFC) {
    return failed(in);
  }
  block_header out;
  const std::uint32_t frames = in.take(4);
  const std::uint32_t rate = in.take(4);
  const std::uint32_t channels = in.take(4);
  const std::uint32_t size = in.take(3);
  if (frames == 0 || rate == 15 || channels > 10 || size == 3 || in.take(1) != 0) {
    return failed(in);
  }
  const auto number = read_number(in);
  if (!number) {
    return failed(in);
  }
  if (frames == 1) {
    out.frames = 192;
  } else if (frames < 6) {
    out.frames = 576U << (frames - 2U);
  } else if (frames < 8) {
    out.frames = in.take(frames == 6 ? 8 : 16) + 1U;
  } else {
    out.frames = 256U << (frames - 8U);
  }
  if (rate >= 12) { // the same as in `info`, as long as it makes sense
    (void)in.take(rate == 12 ? 8 : 16);
  }
  constexpr array<std::uint8_t, 8> sizes{{0, 8, 12, 0, 16, 20, 24, 32}};
  out.bits = size == 0 ? info.bits : sizes[size % 8];
  out.channels = static_cast<std::uint8_t>(channels < 8 ? channels + 1U : 2U);
  out.stereo = static_cast<std::uint8_t>(channels < 8 ? 0 : channels - 7U);
  const std::size_t end = in.position();
  const std::uint32_t sum = in.take(8);
  if (in.over()) {
    return reloco::unexpected(error::out_of_bounds);
  }
  if (crc8::compute(data.first(end)) != sum || out.frames > info.most_block || out.bits != info.bits ||
      out.channels != info.channels) {
    return failed(in);
  }
  // The number is that of the block, if all have the same size.
  out.first = (sync & 1U) != 0 ? *number : *number * info.most_block;
  return out;
}

/** @brief The samples of a channel. */
struct RELOCO_POINTER plain_samples {
  using number = std::int32_t;
  span<std::int32_t> all;
  [[nodiscard]] std::size_t size() const noexcept { return all.size(); }
  [[nodiscard]] std::int64_t get(std::size_t i) const noexcept {
    RELOCO_UNSAFE("the callers stay below size()") { return all.unchecked_at(i); }
  }
  void set(std::size_t i, std::int64_t v) const noexcept {
    RELOCO_UNSAFE("the callers stay below size()") {
      all.unchecked_at(i) = static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<std::uint64_t>(v)));
    }
  }
};
/** @brief Samples of 33 bits, which the difference of two channels with 32 bits can have. */
struct RELOCO_POINTER wide_samples {
  using number = std::int64_t;
  plain_samples low;
  plain_samples high;
  [[nodiscard]] std::size_t size() const noexcept { return low.size(); }
  [[nodiscard]] std::int64_t get(std::size_t i) const noexcept {
    return high.get(i) * (std::int64_t{1} << 32U) + static_cast<std::uint32_t>(low.get(i));
  }
  void set(std::size_t i, std::int64_t v) const noexcept {
    low.set(i, v);
    high.set(i, (static_cast<std::uint64_t>(v) >> 32U & 1U) != 0 ? -1 : 0);
  }
};

/** @brief a + b, where nonsense in a file may lead to an overflow. */
[[nodiscard]] constexpr std::int64_t plus(std::int64_t a, std::int64_t b) noexcept {
  return static_cast<std::int64_t>(static_cast<std::uint64_t>(a) + static_cast<std::uint64_t>(b));
}

/** @brief Adds what was predicted from the samples before to the differences that are in @p s, from @p Order on. */
template <std::size_t Order, typename Samples> void add_fixed(const Samples &s) noexcept {
  for (std::size_t i = Order; i < s.size(); ++i) {
    std::int64_t v = s.get(i);
    if constexpr (Order == 1) {
      v += s.get(i - 1);
    } else if constexpr (Order == 2) {
      v += 2 * s.get(i - 1) - s.get(i - 2);
    } else if constexpr (Order == 3) {
      v += 3 * (s.get(i - 1) - s.get(i - 2)) + s.get(i - 3);
    } else if constexpr (Order == 4) {
      v += 4 * (s.get(i - 1) + s.get(i - 3)) - 6 * s.get(i - 2) - s.get(i - 4);
    }
    s.set(i, v);
  }
}
/** @brief The same with @p Order factors; the sum of the products is less than 2^53 with samples that make sense. */
template <std::size_t Order, typename Samples>
void add_linear(const Samples &s, span<const std::int32_t> factors, std::size_t order, unsigned shift) noexcept {
  const std::size_t n = Order == 0 ? order : Order;
  RELOCO_ASSERT(n >= 1 && n <= 32 && factors.size() == 32, "flac: no such order");
  for (std::size_t i = n; i < s.size(); ++i) {
    std::int64_t sum = 0;
    RELOCO_UNSAFE("n is at most 32") {
      for (std::size_t k = 0; k < n; ++k) {
        sum += s.get(i - 1 - k) * factors.unchecked_at(k); // 33 + 15 + 5 bits
      }
    }
    s.set(i, plus(sum >> shift, s.get(i)));
  }
}

/** @brief The differences between prediction and sample. */
template <typename Samples>
[[nodiscard]] result<void> read_differences(bits &in, const Samples &out, std::size_t order) noexcept {
  const std::uint32_t method = in.take(2);
  const std::uint32_t parts = in.take(4);
  if (method > 1 || out.size() % (std::size_t{1} << parts) != 0 || (out.size() >> parts) < order) {
    return failed(in);
  }
  const unsigned width = method == 0 ? 4 : 5;
  const std::size_t each = out.size() >> parts;
  std::size_t at = order;
  for (std::size_t end = each; end <= out.size() && !in.over(); end += each) {
    const unsigned low = in.take(width);
    if (low == (1U << width) - 1U) { // no use: all with the same number of bits
      const unsigned n = in.take(5);
      for (; at < end; ++at) {
        out.set(at, in.take_signed(n));
      }
      continue;
    }
    bits fast = in; // in registers
    for (; at < end; ++at) {
      const std::uint32_t v = fast.rice(low);
      out.set(at, static_cast<std::int32_t>(v >> 1U ^ (0U - (v & 1U))));
      if (fast.over()) {
        break;
      }
    }
    in = fast;
  }
  return in.over() ? result<void>(reloco::unexpected(error::out_of_bounds)) : result<void>();
}

/** @brief One channel of a block. */
template <typename Samples>
[[nodiscard]] RELOCO_NOINLINE result<void> read_channel(bits &in, const Samples &out, unsigned width,
                                                        span<std::int32_t> factors) noexcept {
  const auto bad = []() noexcept { return reloco::unexpected(error::bad_message); };
  const std::uint32_t zero = in.take(1);
  const std::uint32_t kind = in.take(6);
  unsigned wasted = 0; // lowest bits that are 0 in all samples
  if (in.take(1) != 0) {
    wasted = in.zeros() + 1U;
  }
  if (in.over()) {
    return reloco::unexpected(error::out_of_bounds);
  }
  if (zero != 0 || wasted >= width) {
    return bad();
  }
  width -= wasted;
  if (kind == 0) {
    const std::int64_t v = in.take_signed(width);
    for (std::size_t i = 0; i < out.size(); ++i) {
      out.set(i, v);
    }
  } else if (kind == 1) {
    for (std::size_t i = 0; i < out.size() && !in.over(); ++i) {
      out.set(i, in.take_signed(width));
    }
  } else if ((kind >= 8 && kind <= 12) || kind >= 32) {
    const std::size_t order = kind >= 32 ? kind - 31U : kind - 8U;
    if (order > out.size()) {
      return bad();
    }
    for (std::size_t i = 0; i < order; ++i) {
      out.set(i, in.take_signed(width));
    }
    unsigned shift = 0;
    if (kind >= 32) {
      const unsigned precision = in.take(4) + 1U;
      const std::int64_t s = in.take_signed(5);
      if (precision == 16 || s < 0) {
        return failed(in);
      }
      shift = static_cast<unsigned>(s);
      for (std::size_t i = 0; i < order; ++i) {
        factors[i] = static_cast<std::int32_t>(in.take_signed(precision));
      }
    }
    if (const auto r = read_differences(in, out, order); !r) {
      return r;
    }
    if (kind >= 32) {
      if (order == 8) {
        add_linear<8>(out, factors, order, shift);
      } else if (order == 12) {
        add_linear<12>(out, factors, order, shift);
      } else {
        add_linear<0>(out, factors, order, shift);
      }
    } else if (order == 1) {
      add_fixed<1>(out);
    } else if (order == 2) {
      add_fixed<2>(out);
    } else if (order == 3) {
      add_fixed<3>(out);
    } else if (order == 4) {
      add_fixed<4>(out);
    }
  } else {
    return bad();
  }
  if (wasted > 0) {
    for (std::size_t i = 0; i < out.size(); ++i) {
      out.set(i, static_cast<std::int64_t>(static_cast<std::uint64_t>(out.get(i)) << wasted));
    }
  }
  return in.over() ? result<void>(reloco::unexpected(error::out_of_bounds)) : result<void>();
}

/** @brief Left and right from what is in @p a and @p b. */
template <typename Samples>
RELOCO_NOINLINE void separate(unsigned stereo, span<std::int32_t> a, const Samples &b) noexcept {
  const plain_samples left{a};
  for (std::size_t i = 0; i < left.size(); ++i) {
    const std::int64_t x = left.get(i);
    const std::int64_t y = b.get(i);
    if (stereo == 1) { // left, left - right
      b.set(i, x - y);
    } else { // half of left + right, left - right
      const std::int64_t sum = 2 * x + (y & 1);
      left.set(i, (sum + y) >> 1U);
      b.set(i, (sum - y) >> 1U);
    }
  }
}

/** @brief The same for a whole block of @p n frames with so many @p bits in each sample. */
RELOCO_NOINLINE inline void separate_block(unsigned stereo, unsigned bits, span<std::int32_t> memory,
                                           std::size_t n) noexcept {
  if (stereo == 2) { // left - right, right; without what is above 32 bits, the sum is the same
    const plain_samples left{memory.first(n)};
    const plain_samples right{memory.subspan(n, n)};
    for (std::size_t i = 0; i < n; ++i) {
      left.set(i, left.get(i) + right.get(i));
    }
  } else if (stereo != 0) {
    const plain_samples second{memory.subspan(n, n)};
    if (bits == 32) {
      separate(stereo, memory.first(n), wide_samples{second, {memory.nth_chunk(2, n)}});
    } else {
      separate(stereo, memory.first(n), second);
    }
  }
}

template <typename T, typename Fn> result<std::size_t> interleave(const flac_block &b, span<T> out, Fn &&f) noexcept {
  const std::size_t channels = b.channels;
  const std::size_t all = std::size_t{b.frames} * channels;
  if (b.bits < 4 || b.bits > 32 || b.samples.size() < all) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (out.size() < all) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  for (std::size_t c = 0; c < channels; ++c) {
    RELOCO_UNSAFE("both have frames * channels samples") {
      for (std::size_t i = 0; i < b.frames; ++i) {
        out.unchecked_at(i * channels + c) = f(b.samples.unchecked_at(c * b.frames + i));
      }
    }
  }
  return all;
}

} // namespace detail::flac

RELOCO_API result<std::size_t> flac_block::copy_to(span<std::int16_t> out) const noexcept {
  if (bits == 16) {
    return detail::flac::interleave(*this, out, [](std::int32_t v) noexcept { return detail::audio::clipped16(v); });
  }
  const unsigned up = (32U - bits) % 32U;
  return detail::flac::interleave(*this, out, [up](std::int32_t v) noexcept {
    return static_cast<std::int16_t>(
        detail::audio::narrowed<16>(detail::audio::top_bits(static_cast<std::uint32_t>(v) << up)));
  });
}
RELOCO_API result<std::size_t> flac_block::copy_to(span<std::int32_t> out) const noexcept {
  const unsigned up = (32U - bits) % 32U;
  return detail::flac::interleave(*this, out, [up](std::int32_t v) noexcept {
    return detail::audio::top_bits(static_cast<std::uint32_t>(v) << up);
  });
}

RELOCO_API result<flac_block> flac_info::read_block(span<const std::byte> data,
                                                    span<std::int32_t> memory) const noexcept {
  using namespace detail::flac;
  if (channels == 0 || channels > 8 || bits < 4 || bits > 32) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (memory.size() < room()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  detail::flac::bits in(data);
  const auto head = read_header(*this, data, in);
  if (!head) {
    return reloco::unexpected(head.error());
  }
  const std::size_t n = head->frames;
  const span<std::int32_t> factors = memory.subspan(room() - 32, 32); // after all samples
  for (std::size_t c = 0; c < channels; ++c) {
    const bool side = (head->stereo == 1 && c == 1) || (head->stereo == 2 && c == 0) || (head->stereo == 3 && c == 1);
    const plain_samples own{memory.subspan(c * n, n)};
    const auto r = side && bits == 32 ? read_channel(in, wide_samples{own, {memory.subspan(2 * n, n)}}, 33U, factors)
                                      : read_channel(in, own, bits + (side ? 1U : 0U), factors);
    if (!r) {
      return reloco::unexpected(r.error());
    }
  }
  in.align();
  const std::size_t end = in.position();
  const std::uint32_t sum = in.take(16);
  if (in.over()) {
    return reloco::unexpected(error::out_of_bounds);
  }
  if (crc16::compute(data.first(end)) != sum) {
    return reloco::unexpected(error::bad_message);
  }
  separate_block(head->stereo, bits, memory, n);
  flac_block out;
  out.size = end + 2;
  out.first = head->first;
  out.frames = head->frames;
  out.channels = channels;
  out.bits = bits;
  out.samples = memory.first(n * channels);
  return out;
}

RELOCO_API result<flac_info> read_flac_info(span<const std::byte> begin) noexcept {
  const auto fail = [](error e) noexcept { return reloco::unexpected(e); };
  std::size_t at = 0;
  if (begin.size() >= 10 && begin[0] == std::byte{'I'} && begin[1] == std::byte{'D'} && begin[2] == std::byte{'3'}) {
    // Some programs put a description for MP3 files before it.
    std::size_t size = 0;
    for (std::size_t i = 6; i < 10; ++i) {
      size = size << 7U | (std::to_integer<std::size_t>(begin[i]) & 0x7FU);
    }
    at = 10 + size;
  }
  if (at > begin.size() || begin.size() - at < 4) {
    return fail(error::out_of_bounds);
  }
  if (try_load<std::uint32_t, byte_order::big>(begin.subspan(at)).value_or(0) != 0x664C6143) { // "fLaC"
    return fail(error::bad_message);
  }
  at += 4;
  flac_info out;
  for (bool last = false; !last;) {
    const auto head = try_load<std::uint32_t, byte_order::big>(begin.subspan(at));
    if (!head) {
      return fail(error::out_of_bounds);
    }
    at += 4;
    last = *head >> 31U != 0;
    const std::uint32_t kind = *head >> 24U & 0x7FU;
    const std::size_t size = *head & 0xFFFFFFU;
    if (begin.size() - at < size) {
      return fail(error::out_of_bounds);
    }
    if ((out.channels == 0) != (kind == 0) || (kind == 0 && size < 34)) {
      return fail(error::bad_message); // what is said about all comes first, and once
    }
    if (kind == 0) {
      const span<const std::byte> s = begin.subspan(at, size);
      detail::flac::bits in(s);
      out.least_block = static_cast<std::uint16_t>(in.take(16));
      out.most_block = static_cast<std::uint16_t>(in.take(16));
      (void)in.take(24);
      out.most_size = in.take(24);
      out.rate = in.take(20);
      out.channels = static_cast<std::uint8_t>(in.take(3) + 1U);
      out.bits = static_cast<std::uint8_t>(in.take(5) + 1U);
      const std::uint64_t high = in.take(4);
      out.frames = high << 32U | in.take(32);
      for (std::size_t i = 0; i < 16; ++i) {
        out.md5[i] = s[18 + i];
      }
      if (out.most_block < 16 || out.least_block < 16 || out.least_block > out.most_block || out.bits < 4 ||
          out.rate == 0) {
        return fail(error::bad_message);
      }
    }
    at += size;
  }
  out.data_at = at;
  return out;
}

RELOCO_API optional<flac_place> find_flac_block(const flac_info &info, span<const std::byte> data) noexcept {
  for (std::size_t at = 0; at + 1 < data.size(); ++at) {
    if (data[at] != std::byte{0xFF} || (data[at + 1] & std::byte{0xFE}) != std::byte{0xF8}) {
      continue;
    }
    const span<const std::byte> rest = data.subspan(at);
    detail::flac::bits in(rest);
    if (const auto head = detail::flac::read_header(info, rest, in)) {
      return flac_place{at, head->first};
    }
  }
  return nullopt;
}
