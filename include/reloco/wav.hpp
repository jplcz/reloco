// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file wav.hpp
 * @brief Reads and writes WAV files, and IMA ADPCM: four bits for each sample, with a few instructions.
 *
 * @code
 * auto info = reloco::read_wav_info(file);                     // the beginning of a file is enough
 * array<std::int16_t, 1024> samples;
 * auto part = file.subspan(info->data_at).first(info->bytes_for(512));
 * auto made = info->load(part, samples);                       // result: samples, of all channels
 *
 * array<std::byte, reloco::wav_header_size> header;
 * auto size = reloco::write_wav_header({48000, 2}, frames, header); // then the samples, as store_samples makes them
 * @endcode
 */

#include "array.hpp"
#include "audio.hpp"
#include "endian.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace reloco {

// ---- IMA ADPCM ----------------------------------------------------------------------------------------------------

/** @brief What one channel's reader or writer knows of the past. Both come to the same. */
struct ima_adpcm_state {
  std::int16_t sample{0};
  std::uint8_t step{0}; ///< Below 89.
  /** @brief The next sample, from the lowest four bits of @p code. */
  RELOCO_API std::int16_t decode(unsigned code) noexcept;
  /** @brief Four bits for @p next; `sample` is what a reader makes of them. */
  RELOCO_API unsigned encode(std::int16_t next) noexcept;
};

/** @brief The frames in a block of @p size bytes, as WAV files have them; 0 if there can be no such block. */
[[nodiscard]] constexpr std::size_t ima_adpcm_block_frames(std::size_t size, std::size_t channels) noexcept {
  return channels == 0 || size < saturating_product(4U, channels) ? 0 : (size - 4 * channels) / (4 * channels) * 8 + 1;
}
/** @brief The bytes of a block with at least @p frames frames; there are 8 n + 1 in each. */
[[nodiscard]] constexpr std::size_t ima_adpcm_block_size(std::size_t frames, std::size_t channels) noexcept {
  return 4 * channels * (1 + (frames + 6) / 8);
}
/** @brief Reads one block: the number of samples, of all channels. */
[[nodiscard]] RELOCO_API result<std::size_t> read_ima_adpcm_block(span<const std::byte> block, std::size_t channels,
                                                                  span<std::int16_t> out) noexcept;
/**
 * @brief Writes one block: its size. @p in has `ima_adpcm_block_frames` frames, for some size of a block, and @p states
 * one for each channel, which stay for the next block.
 */
[[nodiscard]] RELOCO_API result<std::size_t>
write_ima_adpcm_block(span<const std::int16_t> in, span<ima_adpcm_state> states, span<std::byte> out) noexcept;

// ---- files --------------------------------------------------------------------------------------------------------

/** @brief What is in a WAV file, and where. */
struct wav_info {
  std::uint32_t rate{0}; ///< Frames in a second.
  std::uint16_t channels{0};
  sample_format format{sample_format::s16}; ///< Of the samples; `s16` with ADPCM, too.
  std::uint16_t bits{16};                   ///< That matter in each sample.
  std::uint16_t block{0};                   ///< The bytes that belong together: a frame, or a block of ADPCM.
  std::uint16_t block_frames{1};            ///< 1, or those in a block of ADPCM.
  std::size_t data_at{0};                   ///< Where the sound begins in the file.
  std::uint64_t data_size{0};               ///< Its bytes: only a claim, as the file may end earlier.
  std::uint64_t frames{0};

  [[nodiscard]] constexpr bool is_adpcm() const noexcept { return block_frames != 1; }
  /** @brief The bytes to read for at most @p most frames: whole blocks. */
  [[nodiscard]] constexpr std::size_t bytes_for(std::size_t most) const noexcept {
    const std::size_t blocks = most / std::max<std::size_t>(block_frames, 1);
    const std::size_t all = std::numeric_limits<std::size_t>::max();
    return static_cast<std::size_t>(
        std::min<std::uint64_t>(block == 0 || blocks <= all / block ? blocks * block : all, data_size));
  }
  /**
   * @brief Samples from bytes that begin with a block, as they are at `data_at`, and `block` bytes later: how many, of
   * all channels. An incomplete frame at the end is left out. `capacity_exceeded` if @p to is too small.
   */
  [[nodiscard]] RELOCO_API result<std::size_t> load(span<const std::byte> bytes, span<std::int16_t> to) const noexcept;
};

/**
 * @brief Looks at the beginning of a file. `bad_message` if that is no WAV file, `unsupported_operation` for sound in a
 * format that is not in `sample_format`, and `out_of_bounds` if the sound does not begin within @p begin: with more of
 * the file, it may.
 */
[[nodiscard]] RELOCO_API result<wav_info> read_wav_info(span<const std::byte> begin) noexcept;

/** @brief What to write. */
struct wav_format {
  std::uint32_t rate{48000};
  std::uint16_t channels{1};
  sample_format format{sample_format::s16};
  std::uint16_t adpcm_block{0}; ///< If this is not 0: IMA ADPCM, in blocks of so many bytes, usually 256 to 2048.
};
inline constexpr std::size_t wav_header_size = 60; ///< The most that `write_wav_header` needs.
/**
 * @brief Writes what comes before the sound: its size, 44 for `s16`. The number of frames is there: who does not know
 * it yet writes the header again at the end; it has the same size then.
 */
[[nodiscard]] RELOCO_API result<std::size_t> write_wav_header(const wav_format &format, std::uint64_t frames,
                                                              span<std::byte> out) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "wav.ipp"
#endif

} // namespace reloco
