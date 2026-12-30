// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// audio.hpp, wav.hpp and flac.hpp.
//
// Input: [what] then a FLAC file, a WAV file, or [format] or [rates] and samples.
// Checked: a file gives as much sound as it declares, or an error, and nothing outside the memory is touched; a sample
// that was stored is stored the same again after it was loaded; an ADPCM reader comes to what the writer said; it makes
// no difference to a resampler how large the parts are.

#include "fuzz_common.hpp"

#include <reloco/audio.hpp>
#include <reloco/flac.hpp>
#include <reloco/wav.hpp>

#include <algorithm>
#include <cstring>
#include <vector>

namespace {

using reloco::span;
using bytes = std::vector<std::byte>;
using words = std::vector<std::int16_t>;
using numbers = std::vector<std::int32_t>;

words words_of(span<const std::byte> in) {
  words out(in.size() / 2);
  (void)reloco::load_samples(reloco::sample_format::s16, in, span<std::int16_t>(out));
  return out;
}

void flac(span<const std::byte> file) {
  const auto info = reloco::read_flac_info(file);
  if (!info) {
    return;
  }
  RELOCO_FUZZ_CHECK(info->data_at <= file.size());
  numbers memory(info->room()); // of exactly that size, for the sanitizer
  span<const std::byte> rest = file.subspan(info->data_at);
  for (int i = 0; i < 8 && !rest.empty(); ++i) {
    const auto block = info->read_block(rest, memory);
    if (!block) {
      const auto place = reloco::find_flac_block(*info, rest.subspan(1));
      if (!place) {
        return;
      }
      rest = rest.subspan(1 + place->at);
      continue;
    }
    RELOCO_FUZZ_CHECK(block->size <= rest.size() && block->frames <= info->most_block);
    const std::size_t all = std::size_t{block->frames} * block->channels;
    words small(all);
    numbers wide(all);
    RELOCO_FUZZ_CHECK(block->copy_to(span<std::int16_t>(small)).value_or(0) == all);
    RELOCO_FUZZ_CHECK(block->copy_to(span<std::int32_t>(wide)).value_or(0) == all);
    // Less of it is not enough, wherever it ends.
    const bytes part(rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(block->size - 1));
    const auto less = info->read_block(part, memory);
    RELOCO_FUZZ_CHECK(!less);
    rest = rest.subspan(block->size);
  }
}

void wav(span<const std::byte> file) {
  const auto info = reloco::read_wav_info(file);
  if (!info) {
    return;
  }
  RELOCO_FUZZ_CHECK(info->data_at <= file.size() && info->channels > 0 && info->block > 0 && info->block_frames > 0);
  const span<const std::byte> data = file.subspan(info->data_at);
  const std::size_t want = std::min<std::size_t>(info->bytes_for(1000), data.size());
  words out(std::size_t{info->channels} * std::max<std::size_t>(info->block_frames, 1000));
  const auto n = info->load(data.first(want), out);
  RELOCO_FUZZ_CHECK(!n || (*n <= out.size() && *n % info->channels == 0));
}

void formats(reloco::sample_format f, span<const std::byte> in) {
  const std::size_t n = in.size() / bytes_per_sample(f);
  numbers a(n);
  RELOCO_FUZZ_CHECK(load_samples(f, in, span<std::int32_t>(a)) == n);
  bytes b(n * bytes_per_sample(f));
  RELOCO_FUZZ_CHECK(store_samples(f, span<const std::int32_t>(a), b) == n);
  numbers c(n);
  RELOCO_FUZZ_CHECK(load_samples(f, b, span<std::int32_t>(c)) == n);
  RELOCO_FUZZ_CHECK(a == c);
}

void adpcm(span<const std::byte> in, std::size_t channels) {
  const words all = words_of(in);
  const std::size_t frames = all.size() / channels;
  if (frames == 0) {
    return;
  }
  const span<const std::int16_t> some = span<const std::int16_t>(all).first(((frames - 1) / 8 * 8 + 1) * channels);
  std::vector<reloco::ima_adpcm_state> states(channels);
  bytes block(reloco::ima_adpcm_block_size(some.size() / channels, channels));
  RELOCO_FUZZ_CHECK(write_ima_adpcm_block(some, states, block).value_or(0) == block.size());
  words out(some.size());
  RELOCO_FUZZ_CHECK(reloco::read_ima_adpcm_block(block, channels, out).value_or(0) == some.size());
  for (std::size_t c = 0; c < channels; ++c) {
    RELOCO_FUZZ_CHECK(out.at(out.size() - channels + c) == states.at(c).sample);
  }
  (void)reloco::read_ima_adpcm_block(in, channels, out);
}

void resample(reloco_fuzz::input &in) {
  const std::uint32_t from = in.take_byte() + 1U;
  const std::uint32_t to = in.take_byte() + 1U;
  const std::size_t step = in.take_byte() + 1U;
  if (std::uint64_t{to} * 32 < std::uint64_t{from} * 13) {
    return; // needs more taps
  }
  const auto filter = reloco::make_resample_filter<32, 8>(from, to);
  const words all = words_of(in.bytes().first(std::min<std::size_t>(in.bytes().size(), 2000)));
  const span<const std::int16_t> samples = span<const std::int16_t>(all).first(all.size() / 2 * 2);
  words one((samples.size() / 2 + 1) * to / filter.from * 2 + 64);
  reloco::resampler<2, 32, 8> a(filter);
  const auto whole = a.run(samples, one);
  RELOCO_FUZZ_CHECK(whole.used == samples.size() / 2);
  reloco::resampler<2, 32, 8> b(filter);
  words two;
  words part(step * 2);
  for (std::size_t at = 0;;) {
    const auto p = b.run(samples.subspan(at * 2, std::min(step * 2, samples.size() - at * 2)), part);
    at += p.used;
    two.insert(two.end(), part.begin(), part.begin() + static_cast<std::ptrdiff_t>(p.made * 2));
    if (p.used == 0 && p.made == 0) {
      break;
    }
  }
  RELOCO_FUZZ_CHECK(two.size() == whole.made * 2 && std::equal(two.begin(), two.end(), one.begin()));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::uint8_t what = in.take_byte();
  switch (what % 8) {
  case 0:
  case 1:
  case 2:
    flac(in.bytes());
    break;
  case 3:
    wav(in.bytes());
    break;
  case 4:
    adpcm(in.bytes(), what / 8U % 4U + 1U);
    break;
  case 5:
    formats(static_cast<reloco::sample_format>(what / 8U % 7U), in.bytes());
    break;
  default:
    resample(in);
    break;
  }
  return 0;
}
