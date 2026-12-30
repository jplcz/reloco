// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file wav.ipp
 * @brief Out-of-line bodies for `wav.hpp`. Included from there inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail::wav {

inline constexpr array<std::int16_t, 89> steps{
    {7,    8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,   28,
     31,   34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,  118,
     130,  143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,  494,
     544,  598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878, 2066,
     2272, 2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845, 8630,
     9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767}};
inline constexpr array<std::int8_t, 8> changes{{-1, -1, -1, -1, 2, 4, 6, 8}};

template <typename T> [[nodiscard]] result<T> load_at(span<const std::byte> all, std::size_t at) noexcept {
  if (at > all.size()) {
    return reloco::unexpected(error::out_of_bounds);
  }
  return try_load<T, byte_order::little>(all.subspan(at));
}
[[nodiscard]] inline bool name_at(span<const std::byte> all, std::size_t at, string_view name) noexcept {
  for (std::size_t i = 0; i < name.size(); ++i) {
    if (all[at + i] != static_cast<std::byte>(name[i])) {
      return false;
    }
  }
  return true;
}

/** @brief Writes one thing after another into a span that has room for them. */
struct RELOCO_POINTER header {
  void name(string_view text) noexcept {
    for (const char c : text) {
      out[size++] = static_cast<std::byte>(c);
    }
  }
  template <std::size_t N> void number(std::uint32_t v) noexcept {
    for (std::size_t i = 0; i < N; ++i) {
      out[size++] = static_cast<std::byte>(v >> (8U * i) & 0xFFU);
    }
  }
  span<std::byte> out;
  std::size_t size{0};
};

/** @brief The format in a chunk "fmt ", which @p at is the inside of. */
[[nodiscard]] inline result<void> read_format(span<const std::byte> fmt, wav_info &out) noexcept {
  const auto word = [fmt](std::size_t at) noexcept { return load_at<std::uint16_t>(fmt, at).value_or(0); };
  std::uint16_t kind = word(0);
  out.channels = word(2);
  out.rate = load_at<std::uint32_t>(fmt, 4).value_or(0);
  out.block = word(12);
  out.bits = word(14);
  if (kind == 0xFFFE && fmt.size() >= 26) { // the kind is in a name of 16 bytes, and how many bits matter before it
    kind = word(24);
    out.bits = word(18) == 0 ? out.bits : std::min(out.bits, word(18));
  }
  if (out.channels == 0 || out.rate == 0 || out.block == 0) {
    return reloco::unexpected(error::bad_message);
  }
  if (kind == 0x11) {
    const std::size_t frames = ima_adpcm_block_frames(out.block, out.channels);
    if (out.bits != 4 || frames < 2) {
      return reloco::unexpected(out.bits != 4 ? error::unsupported_operation : error::bad_message);
    }
    out.bits = 16;
    out.block_frames = static_cast<std::uint16_t>(std::min<std::size_t>(frames, 0xFFFF)); // < 2^17 / 8
    return {};
  }
  const std::size_t size = out.block / std::size_t{out.channels};
  const bool whole = out.block % out.channels == 0 && out.bits <= size * 8 && out.bits > 0;
  if (kind == 1 && whole && size >= 1 && size <= 4) {
    constexpr array<sample_format, 4> formats{
        {sample_format::u8, sample_format::s16, sample_format::s24, sample_format::s32}};
    out.format = formats[size - 1];
  } else if (kind == 3 && whole && size == 4) {
    out.format = sample_format::f32;
  } else if ((kind == 6 || kind == 7) && whole && size == 1) {
    out.format = kind == 6 ? sample_format::alaw : sample_format::mulaw;
  } else {
    return reloco::unexpected(whole || (kind != 1 && kind != 3) ? error::unsupported_operation : error::bad_message);
  }
  return {};
}

} // namespace detail::wav

RELOCO_API std::int16_t ima_adpcm_state::decode(unsigned code) noexcept {
  const std::int32_t size = detail::wav::steps[std::min<std::size_t>(step, 88)];
  std::int32_t change = size >> 3U;
  change += (code & 4U) != 0 ? size : 0;
  change += (code & 2U) != 0 ? size >> 1U : 0;
  change += (code & 1U) != 0 ? size >> 2U : 0;
  sample = detail::audio::clipped16((code & 8U) != 0 ? sample - change : sample + change);
  step = static_cast<std::uint8_t>(std::clamp(std::min<int>(step, 88) + detail::wav::changes[code & 7U], 0, 88));
  return sample;
}
RELOCO_API unsigned ima_adpcm_state::encode(std::int16_t next) noexcept {
  std::int32_t size = detail::wav::steps[std::min<std::size_t>(step, 88)];
  std::int32_t left = std::int32_t{next} - sample;
  unsigned code = left < 0 ? 8U : 0U;
  left = left < 0 ? -left : left;
  for (unsigned bit = 4; bit != 0; bit >>= 1U, size >>= 1U) {
    if (left >= size) {
      code |= bit;
      left -= size;
    }
  }
  (void)decode(code);
  return code;
}

RELOCO_API result<std::size_t> read_ima_adpcm_block(span<const std::byte> block, std::size_t channels,
                                                    span<std::int16_t> out) noexcept {
  const std::size_t frames = ima_adpcm_block_frames(block.size(), channels);
  if (frames == 0) {
    return reloco::unexpected(error::bad_message);
  }
  if (out.size() / channels < frames) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  for (std::size_t c = 0; c < channels; ++c) {
    ima_adpcm_state state;
    state.sample = static_cast<std::int16_t>(detail::audio::little<2>(block.subspan(c * 4), 0));
    state.step = std::to_integer<std::uint8_t>(block[c * 4 + 2]);
    if (state.step > 88) {
      return reloco::unexpected(error::bad_message);
    }
    out[c] = state.sample;
    // Four bytes of each channel after another, with the first sample in the lowest bits.
    for (std::size_t i = 1; i < frames; i += 8) {
      const std::uint32_t codes =
          detail::audio::little<4>(block.skip_chunks(1 + i / 8, saturating_product(channels, 4U)).nth_chunk(c, 4), 0);
      for (std::size_t k = 0; k < 8; ++k) {
        out[(i + k) * channels + c] = state.decode(codes >> (4U * k) & 15U);
      }
    }
  }
  return frames * channels;
}
RELOCO_API result<std::size_t> write_ima_adpcm_block(span<const std::int16_t> in, span<ima_adpcm_state> states,
                                                     span<std::byte> out) noexcept {
  const std::size_t channels = states.size();
  if (channels == 0 || in.size() % channels != 0 || in.size() / channels % 8 != 1) {
    return reloco::unexpected(error::invalid_argument);
  }
  const std::size_t frames = in.size() / channels;
  const std::size_t size = ima_adpcm_block_size(frames, channels);
  if (out.size() < size) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  for (std::size_t c = 0; c < channels; ++c) {
    ima_adpcm_state &state = states[c];
    state.sample = in[c];
    state.step = std::min<std::uint8_t>(state.step, 88);
    detail::audio::put_little<4>(out.subspan(c * 4, 4), 0,
                                 (static_cast<std::uint32_t>(state.sample) & 0xFFFFU) | std::uint32_t{state.step}
                                                                                            << 16U);
    for (std::size_t i = 1; i < frames; i += 8) {
      std::uint32_t codes = 0;
      for (std::size_t k = 0; k < 8; ++k) {
        codes |= state.encode(in[(i + k) * channels + c]) << (4U * k);
      }
      detail::audio::put_little<4>(out.subspan(4 * channels * (1 + i / 8) + c * 4, 4), 0, codes);
    }
  }
  return size;
}

RELOCO_API result<std::size_t> wav_info::load(span<const std::byte> bytes, span<std::int16_t> to) const noexcept {
  if (channels == 0 || block == 0) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (!is_adpcm()) {
    const std::size_t samples = bytes.size() / block * channels;
    if (to.size() < samples) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return load_samples(format, bytes, to.first(samples));
  }
  std::size_t made = 0;
  for (std::size_t at = 0; at < bytes.size(); at += block) {
    const span<const std::byte> one = bytes.subspan(at, std::min<std::size_t>(block, bytes.size() - at));
    if (one.size() < block && ima_adpcm_block_frames(one.size(), channels) == 0) {
      break; // less than the beginning of a block
    }
    const auto n = read_ima_adpcm_block(one, channels, to.subspan(made));
    if (!n) {
      return n;
    }
    made += *n;
  }
  return made;
}

RELOCO_API result<wav_info> read_wav_info(span<const std::byte> begin) noexcept {
  using namespace detail::wav;
  const auto fail = [](error e) noexcept { return reloco::unexpected(e); };
  if (begin.size() < 12) {
    return fail(error::out_of_bounds);
  }
  if (!name_at(begin, 0, "RIFF") || !name_at(begin, 8, "WAVE")) {
    return fail(error::bad_message);
  }
  wav_info out;
  std::uint64_t claimed = 0; // the frames, in the chunk "fact"
  for (std::size_t at = 12;;) {
    const auto size = load_at<std::uint32_t>(begin, at + 4);
    if (!size) {
      return fail(size.error());
    }
    const std::size_t inside = at + 8;
    if (name_at(begin, at, "data")) {
      if (out.rate == 0) {
        return fail(error::bad_message); // no "fmt " before it
      }
      out.data_at = inside;
      // Who could not go back to write the size left 0 there, or all bits: the sound goes on to the end.
      out.data_size = *size == 0 || *size == 0xFFFFFFFFU ? std::numeric_limits<std::uint64_t>::max() : *size;
      out.frames = out.data_size / out.block * out.block_frames;
      if (out.is_adpcm()) {
        const auto rest = static_cast<std::size_t>(out.data_size % out.block);
        out.frames += ima_adpcm_block_frames(rest, out.channels);
        out.frames = claimed > 0 && claimed < out.frames ? claimed : out.frames; // the last block may be filled up
      }
      return out;
    }
    if (begin.size() - inside < *size) {
      return fail(error::out_of_bounds);
    }
    if (name_at(begin, at, "fmt ")) {
      if (*size < 16) {
        return fail(error::bad_message);
      }
      if (const auto r = read_format(begin.subspan(inside, *size), out); !r) {
        return fail(r.error());
      }
    } else if (name_at(begin, at, "fact")) {
      claimed = load_at<std::uint32_t>(begin.subspan(inside, *size), 0).value_or(0);
    }
    at = inside + *size;
    if (*size % 2 != 0 && at < begin.size()) {
      ++at;
    }
  }
}

RELOCO_API result<std::size_t> write_wav_header(const wav_format &format, std::uint64_t frames,
                                                span<std::byte> out) noexcept {
  const bool adpcm = format.adpcm_block != 0;
  const std::size_t in_block = adpcm ? ima_adpcm_block_frames(format.adpcm_block, format.channels) : 1;
  const std::size_t block = adpcm ? format.adpcm_block : bytes_per_sample(format.format) * format.channels;
  if (format.channels == 0 || format.rate == 0 || block > 0xFFFF || in_block == 0 ||
      (adpcm && (in_block < 9 || block % (4 * std::size_t{format.channels}) != 0))) {
    return reloco::unexpected(error::invalid_argument);
  }
  const bool pcm = !adpcm && format.format <= sample_format::s32;
  const std::size_t size = adpcm ? 60 : pcm ? 44 : 58;
  const std::uint64_t blocks = saturating_sum(frames / in_block, frames % in_block != 0 ? 1U : 0U);
  if (blocks > (0xFFFFFFFFU - size) / block || frames > 0xFFFFFFFFU) {
    return reloco::unexpected(error::message_too_large);
  }
  if (out.size() < size) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const auto bytes = static_cast<std::uint32_t>(blocks * block);
  const std::uint64_t rate = std::uint64_t{format.rate} * block / in_block;
  constexpr array<std::uint32_t, 7> kinds{{1, 1, 1, 1, 3, 6, 7}};
  detail::wav::header h{out};
  h.name("RIFF");
  h.number<4>(static_cast<std::uint32_t>(size - 8) + bytes + bytes % 2);
  h.name("WAVEfmt ");
  h.number<4>(adpcm ? 20 : pcm ? 16 : 18);
  h.number<2>(adpcm ? 0x11 : kinds[static_cast<std::size_t>(format.format) % 7]);
  h.number<2>(format.channels);
  h.number<4>(format.rate);
  h.number<4>(static_cast<std::uint32_t>(std::min<std::uint64_t>(rate, 0xFFFFFFFFU)));
  h.number<2>(static_cast<std::uint32_t>(block));
  h.number<2>(adpcm ? 4 : static_cast<std::uint32_t>(bytes_per_sample(format.format) * 8));
  if (adpcm) {
    h.number<2>(2);
    h.number<2>(static_cast<std::uint32_t>(in_block));
  } else if (!pcm) {
    h.number<2>(0);
  }
  if (!pcm) {
    h.name("fact");
    h.number<4>(4);
    h.number<4>(static_cast<std::uint32_t>(frames));
  }
  h.name("data");
  h.number<4>(bytes);
  return h.size;
}
