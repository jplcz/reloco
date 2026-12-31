// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file audio.ipp
 * @brief Out-of-line bodies for `audio.hpp`. Included from there inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail::audio {

[[nodiscard]] constexpr std::int32_t top_bits(std::uint32_t v) noexcept { return static_cast<std::int32_t>(v); }
[[nodiscard]] constexpr std::int32_t clipped(std::int64_t v) noexcept {
  return static_cast<std::int32_t>(
      std::clamp<std::int64_t>(v, std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max()));
}
[[nodiscard]] constexpr std::int16_t clipped16(std::int32_t v) noexcept {
  return static_cast<std::int16_t>(std::clamp<std::int32_t>(v, -32768, 32767));
}

/** @brief A telephone's sample as 16 bits. */
[[nodiscard]] constexpr std::int32_t from_alaw(unsigned v) noexcept {
  v ^= 0x55U;
  const unsigned segment = v >> 4U & 7U;
  const unsigned part = (v & 15U) << 4U;
  const auto size = static_cast<std::int32_t>(segment == 0 ? part + 8U : (part + 0x108U) << (segment - 1U));
  return (v & 0x80U) != 0 ? size : -size;
}
[[nodiscard]] constexpr std::int32_t from_mulaw(unsigned v) noexcept {
  v = ~v;
  const auto size = static_cast<std::int32_t>((((v & 15U) << 3U) + 0x84U) << (v >> 4U & 7U)) - 0x84;
  return (v & 0x80U) != 0 ? -size : size;
}
/** @brief The segment of a number of @p Low + 7 bits: how many bits it has above the first @p Low. */
template <unsigned Low> [[nodiscard]] constexpr unsigned segment_of(unsigned v) noexcept {
  return v >> Low == 0 ? 0 : 32U - leading_zeros(static_cast<std::uint32_t>(v >> Low));
}
[[nodiscard]] constexpr unsigned to_alaw(std::int32_t v) noexcept {
  const unsigned mask = v < 0 ? 0x55U : 0xD5U;
  const auto size = static_cast<unsigned>(v < 0 ? -v - 1 : v) >> 3U; // 12 bits
  const unsigned segment = segment_of<5>(size);
  return (segment << 4U | (size >> (segment < 2 ? 1U : segment) & 15U)) ^ mask;
}
[[nodiscard]] constexpr unsigned to_mulaw(std::int32_t v) noexcept {
  const unsigned mask = v < 0 ? 0x7FU : 0xFFU;
  const unsigned size = std::min(static_cast<unsigned>(v < 0 ? -v : v) >> 2U, 8158U) + 33U; // 13 bits
  const unsigned segment = segment_of<6>(size);
  return (segment << 4U | (size >> (segment + 1U) & 15U)) ^ mask;
}

/** @brief The bits of a `float` as a sample: no kernel wants to use its registers for that. */
[[nodiscard]] constexpr std::int32_t from_float(std::uint32_t bits) noexcept {
  const std::uint32_t exponent = bits >> 23U & 0xFFU;
  const std::uint32_t digits = (bits & 0x7FFFFFU) | 0x800000U;
  const bool minus = bits >> 31U != 0;
  if (exponent >= 127) { // 1 or more
    return exponent == 255 && digits != 0x800000U ? 0
           : minus                                ? std::numeric_limits<std::int32_t>::min()
                                                  : std::numeric_limits<std::int32_t>::max();
  }
  std::uint32_t size = 0;
  if (exponent >= 119) {
    size = digits << (exponent - 119U);
  } else if (exponent >= 94) { // to the nearest, or the even one of two
    const std::uint32_t n = 119U - exponent;
    size = (digits + (1U << (n - 1U)) - 1U + (digits >> n & 1U)) >> n;
  }
  const auto v = static_cast<std::int32_t>(size); // below 2^31
  return minus ? -v : v;
}
[[nodiscard]] constexpr std::uint32_t to_float(std::int32_t v) noexcept {
  if (v == 0) {
    return 0;
  }
  const std::uint32_t sign = v < 0 ? 0x80000000U : 0U;
  const std::uint32_t size = v < 0 ? 0U - static_cast<std::uint32_t>(v) : static_cast<std::uint32_t>(v);
  const unsigned before = leading_zeros(size);
  const std::uint32_t digits = size << before; // the first of 32 is 1
  // 24 digits, to the nearest, or the even one of two. If that is one digit more, the exponent takes it.
  const std::uint32_t rest = digits & 0xFFU;
  const std::uint32_t kept = digits >> 8U;
  const std::uint32_t up = rest > 128U || (rest == 128U && (kept & 1U) != 0) ? 1U : 0U;
  return sign | (((126U + 1U - before) << 23U) + (kept & 0x7FFFFFU) + up);
}

/** @brief @p N bytes, the lowest first. */
template <std::size_t N>
[[nodiscard]] constexpr std::uint32_t little(span<const std::byte> all, std::size_t at) noexcept {
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < N; ++i) {
    RELOCO_UNSAFE("load and store count whole samples that are there") {
      v |= std::to_integer<std::uint32_t>(all.unchecked_at(at * N + i)) << (8U * i);
    }
  }
  return v;
}
template <std::size_t N> constexpr void put_little(span<std::byte> all, std::size_t at, std::uint32_t v) noexcept {
  for (std::size_t i = 0; i < N; ++i) {
    RELOCO_UNSAFE("load and store count whole samples that there is room for") {
      all.unchecked_at(at * N + i) = static_cast<std::byte>(v >> (8U * i) & 0xFFU);
    }
  }
}

/** @brief A sample of any format in 32 bits. */
template <sample_format F>
[[nodiscard]] constexpr std::int32_t load(span<const std::byte> all, std::size_t at) noexcept {
  const std::uint32_t v = little<bytes_per_sample(F)>(all, at);
  if constexpr (F == sample_format::u8) {
    return top_bits((v ^ 0x80U) << 24U);
  } else if constexpr (F == sample_format::s16) {
    return top_bits(v << 16U);
  } else if constexpr (F == sample_format::s24) {
    return top_bits(v << 8U);
  } else if constexpr (F == sample_format::s32) {
    return top_bits(v);
  } else if constexpr (F == sample_format::f32) {
    return from_float(v);
  } else {
    return (F == sample_format::alaw ? from_alaw(v) : from_mulaw(v)) * 65536;
  }
}
/** @brief @p v in the highest @p Bits bits, rounded, as a number of so many bits. */
template <unsigned Bits> [[nodiscard]] constexpr std::int32_t narrowed(std::int32_t v) noexcept {
  constexpr std::int32_t most = std::numeric_limits<std::int32_t>::max() - (1 << (31U - Bits));
  const std::uint32_t up = static_cast<std::uint32_t>(std::min(v, most)) + (1U << (31U - Bits));
  constexpr std::uint32_t sign = 1U << (Bits - 1U);
  return top_bits(((up ^ 0x80000000U) >> (32U - Bits)) - sign);
}
template <sample_format F> constexpr void store(span<std::byte> all, std::size_t at, std::int32_t v) noexcept {
  constexpr std::size_t size = bytes_per_sample(F);
  if constexpr (F == sample_format::u8) {
    put_little<size>(all, at, static_cast<std::uint32_t>(narrowed<8>(v)) ^ 0x80U);
  } else if constexpr (F == sample_format::s16) {
    put_little<size>(all, at, static_cast<std::uint32_t>(narrowed<16>(v)));
  } else if constexpr (F == sample_format::s24) {
    put_little<size>(all, at, static_cast<std::uint32_t>(narrowed<24>(v)));
  } else if constexpr (F == sample_format::s32) {
    put_little<size>(all, at, static_cast<std::uint32_t>(v));
  } else if constexpr (F == sample_format::f32) {
    put_little<size>(all, at, to_float(v));
  } else {
    const std::int32_t half = narrowed<16>(v);
    put_little<size>(all, at, F == sample_format::alaw ? to_alaw(half) : to_mulaw(half));
  }
}

/** @brief Calls @p f with the format as a constant. */
template <typename Fn> constexpr void with_format(sample_format format, Fn &&f) noexcept {
  using s = sample_format;
  switch (format) {
  case s::u8:
    return f(std::integral_constant<s, s::u8>{});
  case s::s16:
    return f(std::integral_constant<s, s::s16>{});
  case s::s24:
    return f(std::integral_constant<s, s::s24>{});
  case s::s32:
    return f(std::integral_constant<s, s::s32>{});
  case s::f32:
    return f(std::integral_constant<s, s::f32>{});
  case s::alaw:
    return f(std::integral_constant<s, s::alaw>{});
  case s::mulaw:
    return f(std::integral_constant<s, s::mulaw>{});
  }
}
template <typename T> std::size_t load_all(sample_format format, span<const std::byte> from, span<T> to) noexcept {
  const std::size_t n = std::min(from.size() / bytes_per_sample(format), to.size());
  with_format(format, [from, to, n](auto constant) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
      const std::int32_t v = load<decltype(constant)::value>(from, i);
      RELOCO_UNSAFE("n is at most to.size()") {
        if constexpr (sizeof(T) == 2) {
          to.unchecked_at(i) = static_cast<std::int16_t>(narrowed<16>(v));
        } else {
          to.unchecked_at(i) = v;
        }
      }
    }
  });
  return n;
}
template <typename T> std::size_t store_all(sample_format format, span<const T> from, span<std::byte> to) noexcept {
  const std::size_t n = std::min(to.size() / bytes_per_sample(format), from.size());
  with_format(format, [from, to, n](auto constant) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
      std::int32_t v = 0;
      RELOCO_UNSAFE("n is at most from.size()") { v = from.unchecked_at(i); }
      store<decltype(constant)::value>(to, i, sizeof(T) == 2 ? v * 65536 : v);
    }
  });
  return n;
}

/** @brief The gain of one frame after another. */
class ramp {
public:
  constexpr ramp(gain_ramp g, std::size_t frames) noexcept
      : at_(static_cast<std::int64_t>(std::uint64_t{g.first} << 30U)),
        step_(frames == 0 ? 0
                          : (static_cast<std::int64_t>(std::uint64_t{g.last} << 30U) - at_) /
                                static_cast<std::int64_t>(frames)) {}
  [[nodiscard]] constexpr std::int64_t next() noexcept {
    const std::int64_t now = at_ / (std::int64_t{1} << 30U);
    at_ += step_;
    return now;
  }

private:
  std::int64_t at_;
  std::int64_t step_;
};
[[nodiscard]] constexpr std::int32_t added(std::int32_t sum, std::int16_t v, std::int64_t gain) noexcept {
  return clipped(sum + ((v * gain + 32768) >> 16U));
}

RELOCO_API resample_progress resample(const resample_rows &filter, resample_place &place, span<std::int16_t> past,
                                      std::size_t channels, span<const std::int16_t> in,
                                      span<std::int16_t> out) noexcept {
  const std::size_t taps = filter.taps;
  const std::size_t inputs = in.size() / channels;
  const std::size_t outputs = out.size() / channels;
  RELOCO_ASSERT(past.size() == 2 * taps * channels && filter.all.size() == taps * (filter.phases + 1) &&
                    place.next < taps && place.at < filter.to,
                "resampler: its memory is not its own");
  // place.at / filter.to in parts of 2^48, a little more than exactly rather than less.
  const std::uint64_t scale = ((std::uint64_t{1} << 48U) - 1) / filter.to + 1;
  // From one new frame to the next, in 2^-32 parts of `to`.
  constexpr std::int64_t billion = 1'000'000'000;
  constexpr std::int64_t one = std::int64_t{1} << 32U;
  const std::int64_t more = std::int64_t{filter.from} * place.drift;
  const std::int64_t change = more / billion * one + more % billion * one / billion;
  const std::uint64_t step = wrapping_add(std::uint64_t{filter.from} << 32U, static_cast<std::uint64_t>(change));
  const std::uint64_t whole = std::uint64_t{filter.to} << 32U;
  resample_progress p;
  for (;;) {
    for (; place.missing > 0 && p.used < inputs; --place.missing, ++p.used) {
      for (std::size_t c = 0; c < channels; ++c) {
        const std::int16_t v = in[p.used * channels + c];
        past[place.next * channels + c] = v;
        past[(place.next + taps) * channels + c] = v;
      }
      place.next = place.next + 1 == taps ? 0 : place.next + 1;
    }
    if (place.missing > 0 || p.made == outputs) {
      return p;
    }
    const std::uint64_t where =
        ((place.at * scale + (place.rest * (scale >> 16U) >> 16U)) >> 16U) * filter.phases; // in 2^-32 of a phase
    const auto row = std::min(static_cast<std::size_t>(where >> 32U), filter.phases - 1);
    const auto part = static_cast<std::int64_t>(where >> 17U & 0x7FFFU);
    const span<const std::int16_t> before = filter.all.nth_chunk(row, taps);
    const span<const std::int16_t> after = filter.all.nth_chunk(row + 1, taps);
    const span<const std::int16_t> window = past.skip_chunks(place.next, channels);
    for (std::size_t c = 0; c < channels; ++c) {
      std::int64_t a = 0;
      std::int64_t b = 0;
      RELOCO_UNSAFE("the spans have taps, taps and taps * channels samples") {
        for (std::size_t t = 0; t < taps; ++t) {
          const std::int32_t v = window.unchecked_at(t * channels + c);
          a += v * std::int32_t{before.unchecked_at(t)};
          b += v * std::int32_t{after.unchecked_at(t)};
        }
      }
      // Both below 2^37 or so.
      const std::int64_t v = (a * 32768 + (b - a) * part + (std::int64_t{1} << 29U)) >> 30U;
      out[p.made * channels + c] = clipped16(clipped(v));
    }
    ++p.made;
    const std::uint64_t at = (std::uint64_t{place.at} << 32U | place.rest) + step;
    place.missing = at / whole;
    place.at = static_cast<std::uint32_t>(at % whole >> 32U);
    place.rest = static_cast<std::uint32_t>(at % whole);
  }
}

} // namespace detail::audio

RELOCO_API std::size_t load_samples(sample_format f, span<const std::byte> from, span<std::int16_t> to) noexcept {
  return detail::audio::load_all(f, from, to);
}
RELOCO_API std::size_t load_samples(sample_format f, span<const std::byte> from, span<std::int32_t> to) noexcept {
  return detail::audio::load_all(f, from, to);
}
RELOCO_API std::size_t store_samples(sample_format f, span<const std::int16_t> from, span<std::byte> to) noexcept {
  return detail::audio::store_all(f, from, to);
}
RELOCO_API std::size_t store_samples(sample_format f, span<const std::int32_t> from, span<std::byte> to) noexcept {
  return detail::audio::store_all(f, from, to);
}

RELOCO_API void mix_into(span<std::int32_t> sum, span<const std::int16_t> in, std::size_t channels,
                         gain_ramp gain) noexcept {
  RELOCO_ASSERT(channels > 0 && in.size() % channels == 0 && in.size() <= sum.size(), "mix_into: the sizes don't fit");
  detail::audio::ramp gains(gain, in.size() / channels);
  for (std::size_t i = 0; i < in.size(); i += channels) {
    const std::int64_t now = gains.next();
    for (std::size_t n = 0; n < channels; ++n) {
      const std::size_t c = i + n;
      RELOCO_UNSAFE("in has whole frames, and sum is as long") {
        std::int32_t &s = sum.unchecked_at(c);
        s = detail::audio::added(s, in.unchecked_at(c), now);
      }
    }
  }
}
RELOCO_API void mix_mono_into(span<std::int32_t> sum, span<const std::int16_t> in, gain_ramp left,
                              gain_ramp right) noexcept {
  RELOCO_ASSERT(sum.size() / 2 >= in.size(), "mix_mono_into: the sum has two samples for each of the voice");
  detail::audio::ramp lefts(left, in.size());
  detail::audio::ramp rights(right, in.size());
  for (std::size_t i = 0; i < in.size(); ++i) {
    RELOCO_UNSAFE("sum has two samples for each of in") {
      const std::int16_t v = in.unchecked_at(i);
      std::int32_t &a = sum.unchecked_at(2 * i);
      a = detail::audio::added(a, v, lefts.next());
      std::int32_t &b = sum.unchecked_at(2 * i + 1);
      b = detail::audio::added(b, v, rights.next());
    }
  }
}
RELOCO_API void finish_mix(span<const std::int32_t> sum, span<std::int16_t> out) noexcept {
  RELOCO_ASSERT(out.size() == sum.size(), "finish_mix: the sizes differ");
  for (std::size_t i = 0; i < sum.size(); ++i) {
    RELOCO_UNSAFE("both have the same size") { out.unchecked_at(i) = detail::audio::clipped16(sum.unchecked_at(i)); }
  }
}
