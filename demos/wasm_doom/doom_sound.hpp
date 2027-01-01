// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file doom_sound.hpp
 * @brief The sounds of Doom, from its own data: effects are recordings, and songs are notes for the chip of old sound
 * cards (Yamaha's OPL2), which makes each tone with two sine waves, one of which bends the other. All in integers.
 *
 * It comes as 1/140 of a second at once, as the songs count time. The chip is not copied in all details: tremolo,
 * vibrato and the scaling of levels by keys are left out.
 *
 * All data come from the plugin, so nothing in them is trusted: whatever a number says, it is looked at first.
 */

#include <reloco/array.hpp>
#include <reloco/audio.hpp>
#include <reloco/cordic.hpp>
#include <reloco/expected.hpp>
#include <reloco/fixed_point.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>
#include <reloco/vector.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace demo {

using reloco::span;
using bytes = span<const std::byte>;

inline constexpr std::uint32_t sound_rate = 44100;
inline constexpr std::size_t block_frames = sound_rate / 140;
/** @brief What is played in one block: left, right, left, right. */
using sound_block = reloco::array<std::int16_t, block_frames * 2>;
using mono_block = reloco::array<std::int16_t, block_frames>;

/** @brief The byte at @p i, or 0 behind the end. */
[[nodiscard]] inline std::uint32_t byte_at(bytes b, std::size_t i) noexcept {
  return i < b.size() ? std::to_integer<std::uint32_t>(b[i]) : 0;
}
[[nodiscard]] inline std::uint32_t u16_at(bytes b, std::size_t i) noexcept {
  return byte_at(b, i) | byte_at(b, i + 1U) << 8U;
}
[[nodiscard]] inline std::uint32_t u32_at(bytes b, std::size_t i) noexcept {
  return u16_at(b, i) | u16_at(b, i + 2U) << 16U;
}
/** @brief Appends @p v, the lowest byte first. */
[[nodiscard]] inline bool put_u32(reloco::vector<std::byte> &out, std::uint32_t v) {
  bool good = true;
  for (unsigned shift = 0; good && shift < 32; shift += 8) {
    good = out.try_push_back(static_cast<std::byte>(v >> shift & 255U)).has_value();
  }
  return good;
}
/** @brief @p size bytes from @p at on, if there are so many. */
[[nodiscard]] inline reloco::optional<bytes> part_of(bytes b RELOCO_LIFETIMEBOUND, std::size_t at,
                                                     std::size_t size) noexcept {
  return at <= b.size() && size <= b.size() - at ? reloco::optional<bytes>(b.subspan(at, size)) : reloco::nullopt;
}

/** @brief Finds Doom's data, a "WAD", in @p all; it has a directory with the names and the places of its parts. */
[[nodiscard]] inline reloco::optional<std::size_t> find_wad(bytes all) noexcept {
  for (std::size_t i = 0; i + 12U <= all.size(); ++i) {
    if (byte_at(all, i) != 'I' || u32_at(all, i) != 0x44415749U) { // IWAD
      continue;
    }
    const std::uint32_t count = u32_at(all, i + 4U);
    if (count > 0 && count < 10000U && part_of(all.subspan(i), u32_at(all, i + 8U), count * std::size_t{16})) {
      return i;
    }
  }
  return reloco::nullopt;
}
/** @brief The part of @p wad with the name @p first followed by @p name, whose small letters count as large ones. */
[[nodiscard]] inline reloco::optional<bytes> find_lump(bytes wad RELOCO_LIFETIMEBOUND, reloco::string_view first,
                                                       reloco::string_view name) noexcept {
  const std::size_t length = first.size() + name.size();
  if (length > 8) {
    return reloco::nullopt;
  }
  const auto large = [](char c) { return static_cast<std::uint32_t>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c); };
  const std::uint32_t count = std::min(u32_at(wad, 4), 10000U);
  const std::size_t directory = u32_at(wad, 8);
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t entry = directory + i * 16U;
    bool same = length == 8 || byte_at(wad, entry + 8U + length) == 0;
    for (std::size_t k = 0; same && k < length; ++k) {
      same = byte_at(wad, entry + 8U + k) == large(k < first.size() ? first[k] : name[k - first.size()]);
    }
    if (same) {
      return part_of(wad, u32_at(wad, entry), u32_at(wad, entry + 4U));
    }
  }
  return reloco::nullopt;
}

/** @brief The recordings that are heard at the moment, one in each channel of Doom. */
class effects {
public:
  static constexpr std::size_t channels = 8;

  /** @brief Begins a recording: 8 bytes that say how it is, then a byte for each sample, 16 of them at each end mute.
   */
  void start(std::size_t channel, bytes lump, std::uint32_t volume, std::uint32_t side) {
    const std::uint32_t rate = u16_at(lump, 2);
    const auto samples = part_of(lump, 8, u32_at(lump, 4));
    if (channel >= channels || u16_at(lump, 0) != 3 || rate < 1000 || rate > sound_rate || !samples) {
      return;
    }
    voice &v = voices_[channel];
    v.samples.clear();
    if (!v.samples.try_append(*samples)) {
      return;
    }
    v.at = 0;
    v.step = (std::uint64_t{rate} << 32U) / sound_rate;
    place(channel, volume, side);
  }
  /** @brief How loud it is, up to 127, and where: 0 is left, 254 right. */
  void place(std::size_t channel, std::uint32_t volume, std::uint32_t side) noexcept {
    if (channel < channels) {
      const std::uint32_t v = std::min(volume, 127U) * (reloco::unity_gain / 127U);
      const std::uint32_t s = std::min(side, 254U);
      voices_[channel].left = v * (254U - s) / 254U;
      voices_[channel].right = v * s / 254U;
    }
  }
  void stop(std::size_t channel) noexcept {
    if (channel < channels) {
      voices_[channel].samples.clear();
    }
  }
  [[nodiscard]] bool is_playing(std::size_t channel) const noexcept {
    return channel < channels && !voices_[channel].samples.empty();
  }
  void add_to(span<std::int32_t> sum) noexcept {
    for (voice &v : voices_) {
      if (v.samples.empty()) {
        continue;
      }
      mono_block mono{};
      const bytes all(v.samples);
      for (std::int16_t &out : mono) {
        const auto i = static_cast<std::size_t>(v.at >> 32U);
        if (i + 1U >= all.size()) {
          break;
        }
        // Between two samples it goes straight from one to the other.
        const auto part = static_cast<std::int64_t>(v.at >> 16U & 0xFFFFU);
        const auto a = static_cast<std::int64_t>(byte_at(all, i)) - 128;
        const auto b = static_cast<std::int64_t>(byte_at(all, i + 1U)) - 128;
        out = static_cast<std::int16_t>((a * 65536 + (b - a) * part) / 256);
        v.at += v.step;
      }
      reloco::mix_mono_into(sum, mono.as_span(), v.left, v.right);
      if ((v.at >> 32U) + 1U >= all.size()) {
        v.samples.clear();
      }
    }
  }

private:
  struct voice {
    reloco::vector<std::byte> samples;
    std::uint64_t at{0};   // with 32 bits behind the point
    std::uint64_t step{0}; // for each frame
    std::uint32_t left{0};
    std::uint32_t right{0};
  };
  reloco::array<voice, channels> voices_;
};

/** @brief What the chip looks up. Levels are attenuations: 32 steps are 6 dB, which is half as loud. */
class chip_tables {
public:
  static constexpr std::int32_t silent = 511;

  chip_tables() noexcept {
    for (std::size_t i = 0; i < sine_.size(); ++i) {
      const auto angle = reloco::angle32::from_raw(static_cast<std::uint32_t>((2U * i + 1U) << 21U));
      sine_[i] = static_cast<std::int32_t>(std::int64_t{reloco::sin_cos(angle).sin.raw()} * 4084 / (1 << 30));
    }
    using ratio = reloco::fixed_point<std::uint64_t, 32>;
    ratio r = ratio::from_int(1);
    for (std::uint32_t &g : gain_) { // 2^(-i / 32)
      g = static_cast<std::uint32_t>(r.raw() >> 16U);
      r *= ratio::from_raw(4202935003U);
    }
    r = ratio::from_int(1);
    for (std::uint64_t &p : pitch_) { // 2^(i / 768)
      p = r.raw();
      r *= ratio::from_raw(4298845406U);
    }
  }
  /** @brief A wave: a sine, its upper half, both halves up, or only where it rises. @p phase: 1024 are a period. */
  [[nodiscard]] std::int32_t wave(std::uint32_t form, std::uint32_t phase) const noexcept {
    const std::int32_t s = sine_[phase & 1023U];
    switch (form & 3U) {
    case 0:
      return s;
    case 1:
      return std::max(s, 0);
    case 2:
      return s < 0 ? -s : s;
    default:
      return (phase & 256U) != 0 ? 0 : s < 0 ? -s : s;
    }
  }
  /** @brief 65536 for the full level, 0. */
  [[nodiscard]] std::int32_t gain(std::int32_t level) const noexcept {
    return level >= silent ? 0 : static_cast<std::int32_t>(gain_[static_cast<std::size_t>(std::max(level, 0))]);
  }
  /** @brief How far the phase (2^32 are a period) goes in each frame, for a key with 64 steps in each half tone. */
  [[nodiscard]] std::uint32_t step(std::int32_t key) const noexcept {
    constexpr std::int32_t most = 127 * 64;
    const auto k = static_cast<std::uint32_t>(std::clamp(key, 0, most));
    // An octave above MIDI's: the instruments are written for that.
    return static_cast<std::uint32_t>((std::uint64_t{1592507} * pitch_[k % 768U] >> 32U) << k / 768U);
  }

private:
  reloco::array<std::int32_t, 1024> sine_{};
  reloco::array<std::uint32_t, 512> gain_{};
  reloco::array<std::uint64_t, 768> pitch_{};
};

/** @brief One of the two waves of a voice, with the level that it has at the moment. */
class wave_maker {
public:
  /** @brief Begins a tone. @p r: the chip's registers 20, 60, 80 and E0. @p level: an attenuation. @p octave: of the
   * tone; higher ones are shorter with some instruments. */
  void start(bytes r, std::int32_t level, std::uint32_t octave) noexcept {
    const std::uint32_t how = byte_at(r, 0);
    constexpr reloco::array<std::uint32_t, 16> multiples{{1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30}};
    twice_ = multiples[how & 15U];
    holds_ = (how & 0x20U) != 0;
    faster_ = std::min(octave * 2U, 15U) >> ((how & 0x10U) != 0 ? 0U : 2U);
    attack_ = byte_at(r, 1) >> 4U;
    decay_ = byte_at(r, 1) & 15U;
    const std::uint32_t sustain = byte_at(r, 2) >> 4U;
    sustain_ = static_cast<std::int32_t>(sustain == 15 ? 31 : sustain) * 16 * one;
    release_ = byte_at(r, 2) & 15U;
    form_ = byte_at(r, 3);
    level_ = level;
    is_ = stage::attack;
    now_ = chip_tables::silent * one;
    phase_ = 0;
  }
  void set_level(std::int32_t level) noexcept { level_ = level; }
  void release() noexcept {
    if (is_ != stage::off) {
      is_ = stage::release;
    }
  }
  [[nodiscard]] bool is_off() const noexcept { return is_ == stage::off; }

  /** @brief The next sample, where @p bend moves the phase. */
  [[nodiscard]] std::int32_t next(const chip_tables &t, std::uint32_t step, std::int32_t bend) noexcept {
    move();
    const std::int32_t w = t.wave(form_, (phase_ >> 22U) + static_cast<std::uint32_t>(bend));
    phase_ += static_cast<std::uint32_t>(std::uint64_t{step} * twice_ / 2U);
    return static_cast<std::int32_t>(std::int64_t{w} * t.gain(now_ / one + level_) / 65536);
  }

private:
  enum class stage : std::uint8_t { off, attack, decay, sustain, release };
  static constexpr std::int32_t one = 1 << 16U; // levels have 16 bits behind the point

  /** @brief How fast a rate of the chip is; each 4 are twice as fast. */
  [[nodiscard]] std::uint32_t rate(std::uint32_t r) const noexcept {
    return r == 0 ? 0 : std::min(r * 4U + faster_, 63U);
  }
  /** @brief What is added to the level in each frame: at rate 4 it needs 39.3 seconds for all of it. */
  [[nodiscard]] static std::int32_t fall(std::uint32_t r) noexcept {
    return r < 4U ? 0 : static_cast<std::int32_t>((std::uint64_t{309} * (4U + r % 4U) << (r / 4U - 1U)) / 64U);
  }
  void move() noexcept {
    switch (is_) {
    case stage::attack: {
      // It comes nearer by a part of what is missing: 2.8 seconds at rate 4, and none at 60.
      const std::uint32_t r = rate(attack_);
      if (r >= 60U) {
        now_ = 0;
      } else if (r >= 4U) {
        const std::uint64_t part = std::uint64_t{53760} * (4U + r % 4U) << (r / 4U - 1U);
        now_ -= static_cast<std::int32_t>(static_cast<std::uint64_t>(now_) * part >> 32U) + 1;
      }
      if (now_ <= one / 2) {
        now_ = 0;
        is_ = stage::decay;
      }
      break;
    }
    case stage::decay:
      now_ += fall(rate(decay_));
      if (now_ >= sustain_) {
        now_ = sustain_;
        is_ = stage::sustain;
      }
      break;
    case stage::sustain:
      if (holds_) {
        break;
      }
      [[fallthrough]];
    case stage::release:
      now_ += fall(rate(release_));
      if (now_ >= chip_tables::silent * one) {
        now_ = chip_tables::silent * one;
        is_ = stage::off;
      }
      break;
    default:
      break;
    }
  }

  std::uint32_t phase_{0};
  std::uint32_t twice_{2};
  std::uint32_t faster_{0};
  std::uint32_t attack_{0};
  std::uint32_t decay_{0};
  std::uint32_t release_{0};
  std::uint32_t form_{0};
  std::int32_t sustain_{0};
  std::int32_t level_{0};
  std::int32_t now_{chip_tables::silent * one};
  stage is_{stage::off};
  bool holds_{false};
};

/** @brief Plays a song: events for 16 channels, and how long to wait between them. */
class RELOCO_OWNER music {
public:
  /** @brief The instruments, `GENMIDI`: 128 for melodies, and 47 drums. */
  [[nodiscard]] bool set_instruments(bytes lump) {
    return lump.size() >= 8U + 175U * 36U && instruments_.try_append(lump);
  }

  void start(bytes song, bool again) {
    stop();
    const std::size_t at = u16_at(song, 6);
    const auto score = part_of(song, at, u16_at(song, 4));
    if (u32_at(song, 0) != 0x1A53554DU || !score || !score_.try_append(*score)) { // MUS
      score_.clear();
      return;
    }
    again_ = again;
    channels_ = {};
  }
  void stop() noexcept {
    for (voice &v : voices_) {
      v = {};
    }
    score_.clear();
    at_ = 0;
    wait_ = 0;
    paused_ = false;
  }
  void pause(bool yes) noexcept { paused_ = yes; }
  void set_volume(std::uint32_t v) noexcept { volume_ = std::min(v, 127U); }

  void add_to(span<std::int32_t> sum) noexcept {
    if (score_.empty() || paused_) {
      return;
    }
    if (wait_ == 0) {
      read_events();
    }
    wait_ -= wait_ != 0 ? 1U : 0U;
    reloco::array<std::int32_t, block_frames> all{};
    for (voice &v : voices_) {
      if (v.used) {
        play(v, tables_, channels_[v.channel].bend, all.as_span());
      }
    }
    mono_block mono{};
    for (std::size_t i = 0; i < mono.size(); ++i) {
      mono[i] = static_cast<std::int16_t>(std::clamp(all[i], -32768, 32767));
    }
    const std::uint32_t gain = volume_ * (reloco::unity_gain / 127U);
    reloco::mix_mono_into(sum, mono.as_span(), gain, gain);
  }

private:
  struct channel {
    std::uint32_t instrument{0};
    std::uint32_t volume{100};   // that the song gives
    std::uint32_t loudness{100}; // of the last note
    std::int32_t bend{0};        // 64 are half a tone
  };
  /** @brief A tone: one wave bends the other, or both are heard. */
  struct voice {
    wave_maker first;
    wave_maker second;
    bool used{false};
    bool both{false};
    std::uint32_t channel{0};
    std::uint32_t note{0};
    std::uint32_t loudness{0};
    std::uint32_t feedback{0};
    std::uint32_t age{0};
    std::int32_t key{0};
    std::int32_t last{0};
    std::int32_t before{0};
  };
  static constexpr std::uint32_t drums = 15;

  [[nodiscard]] std::uint32_t next() noexcept { return byte_at(bytes(score_), at_++); }

  /** @brief Reads what happens now, and how long nothing does after that. */
  void read_events() noexcept {
    // A song that waits for nothing cannot hold up the program: so many events, and the rest the next time.
    for (int n = 0; n < 200 && wait_ == 0; ++n) {
      if (at_ >= score_.size()) {
        end();
        return;
      }
      const std::uint32_t event = next();
      const std::uint32_t c = event & 15U;
      switch (event >> 4U & 7U) {
      case 0: {
        const std::uint32_t note = next() & 127U;
        release(c, note);
      } break;
      case 1: {
        const std::uint32_t note = next();
        if ((note & 128U) != 0) {
          channels_[c].loudness = next() & 127U;
        }
        begin(c, note & 127U);
        break;
      }
      case 2:
        channels_[c].bend = static_cast<std::int32_t>(next()) - 128;
        break;
      case 3:
        if (const std::uint32_t what = next(); what == 10 || what == 11) { // all sounds off, all notes off
          release(c, reloco::nullopt);
        }
        break;
      case 4: {
        const std::uint32_t what = next();
        const std::uint32_t value = next() & 127U;
        if (what == 0) {
          channels_[c].instrument = value;
        } else if (what == 3) {
          channels_[c].volume = value;
          for (voice &v : voices_) {
            if (v.used && v.channel == c) {
              v.second.set_level(level_of(v.loudness, value));
            }
          }
        }
        break;
      }
      case 6:
        end();
        return;
      default:
        break;
      }
      if ((event & 128U) != 0) {
        for (int k = 0; k < 4; ++k) {
          const std::uint32_t b = next();
          wait_ = wait_ << 7U | (b & 127U);
          if (b < 128U) {
            break;
          }
        }
      }
    }
  }
  void end() noexcept {
    if (again_) {
      at_ = 0;
      wait_ = 1;
    } else {
      stop();
    }
  }
  void release(std::uint32_t c, reloco::optional<std::uint32_t> note) noexcept {
    for (voice &v : voices_) {
      if (v.used && v.channel == c && (!note || v.note == *note)) {
        v.first.release();
        v.second.release();
        v.note = 128; // it is over, so it is not found again
      }
    }
  }

  /** @brief How loud numbers from 0 to 127 are for the chip, which is not in proportion. */
  [[nodiscard]] static std::uint32_t curve(std::uint32_t v) noexcept { return v + v * (127U - v) / 254U; }
  /** @brief What a note is attenuated by, for how hard it was struck and how loud its channel is. */
  [[nodiscard]] static std::int32_t level_of(std::uint32_t loudness, std::uint32_t volume) noexcept {
    const std::uint32_t full = curve(loudness) * (2U * (curve(volume) + 1U)) >> 9U;
    return static_cast<std::int32_t>(63U - std::min(full, 63U)) * 4; // 0.75 dB each
  }

  /** @brief A voice that is free, or else the one that began first. */
  [[nodiscard]] std::size_t free_voice() const noexcept {
    std::size_t best = 0;
    for (std::size_t i = 0; i < voices_.size(); ++i) {
      if (!voices_[i].used) {
        best = i;
        break;
      }
      best = voices_[i].age < voices_[best].age ? i : best;
    }
    return best;
  }
  void begin(std::uint32_t c, std::uint32_t note) noexcept {
    std::size_t number = channels_[c].instrument;
    if (c == drums) {
      if (note < 35U || note > 81U) {
        return;
      }
      number = 128U + note - 35U;
    }
    reloco::array<std::byte, 36> all{};
    if (const auto part = part_of(bytes(instruments_), 8U + number * 36U, all.size())) {
      std::copy(part->begin(), part->end(), all.begin());
    } else {
      return;
    }
    begin(c, note, all.as_span(), 0);
    if ((u16_at(all.as_span(), 0) & 4U) != 0) { // two tones, one of them a little higher
      begin(c, note, all.as_span(), 1);
    }
  }
  void begin(std::uint32_t c, std::uint32_t note, bytes all, std::size_t which) noexcept {
    const auto part = part_of(all, 4U + which * 16U, 16);
    if (!part) {
      return;
    }
    const std::size_t place = free_voice();
    voice v;
    v.used = true;
    v.channel = c;
    v.note = note;
    v.age = ++age_;
    v.loudness = channels_[c].loudness;
    const bool fixed = (u16_at(all, 0) & 1U) != 0;
    const auto shift = static_cast<std::int32_t>(u16_at(*part, 14));
    std::int32_t key = static_cast<std::int32_t>(fixed ? byte_at(all, 3) : note);
    key += fixed ? 0 : shift >= 0x8000 ? shift - 0x10000 : shift;
    while (key < 0) {
      key += 12;
    }
    while (key > 95) {
      key -= 12;
    }
    v.key = key * 64 + (which == 1 ? static_cast<std::int32_t>(byte_at(all, 2) / 2U) - 64 : 0);
    const std::uint32_t octave = static_cast<std::uint32_t>(key) / 12U;
    const std::uint32_t how = byte_at(*part, 6);
    v.both = (how & 1U) != 0;
    v.feedback = how >> 1U & 7U;
    const std::int32_t level = level_of(v.loudness, channels_[c].volume);
    const auto own = static_cast<std::int32_t>(byte_at(*part, 5) & 63U) * 4;
    v.first.start(part->subspan(0, 4), v.both ? std::max(own, level) : own, octave);
    v.second.start(part->subspan(7, 4), level, octave);
    voices_[place] = v;
  }

  static void play(voice &v, const chip_tables &t, std::int32_t bend, span<std::int32_t> out) noexcept {
    const std::uint32_t step = t.step(v.key + bend);
    for (std::int32_t &o : out) {
      const std::int32_t back = v.feedback == 0 ? 0 : (v.last + v.before) / (1 << (9U - v.feedback));
      const std::int32_t a = v.first.next(t, step, back);
      v.before = v.last;
      v.last = a;
      const std::int32_t b = v.second.next(t, step, v.both ? 0 : a);
      o += b + (v.both ? a : 0); // a voice alone has 1/8 of what there is
    }
    v.used = !v.second.is_off() || (v.both && !v.first.is_off());
  }

  chip_tables tables_;
  reloco::vector<std::byte> instruments_;
  reloco::vector<std::byte> score_;
  reloco::array<channel, 16> channels_{};
  reloco::array<voice, 18> voices_{};
  std::size_t at_{0};
  std::uint32_t wait_{0}; // blocks until the next event
  std::uint32_t volume_{64};
  std::uint32_t age_{0};
  bool again_{false};
  bool paused_{false};
};

/** @brief All that is heard. */
struct sounds {
  demo::effects effects;
  demo::music music;

  /** @brief The next 1/140 of a second. */
  [[nodiscard]] sound_block next() noexcept {
    reloco::array<std::int32_t, block_frames * 2> sum{};
    effects.add_to(sum.as_span());
    music.add_to(sum.as_span());
    sound_block out{};
    reloco::finish_mix(sum.as_span(), out.as_span());
    return out;
  }
};

} // namespace demo
