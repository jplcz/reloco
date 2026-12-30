// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file flac.hpp
 * @brief Reads FLAC (RFC 9639): sound in about half of the size, with nothing lost. In the caller's memory: 4 bytes for
 * each sample of a block, which is 32 KiB for the usual stereo files.
 *
 * @code
 * auto info = reloco::read_flac_info(file);                         // the beginning of a file is enough
 * if (!info || info->room() > memory.size()) { ... }                // memory: span<std::int32_t>
 * for (auto rest = file.subspan(info->data_at); !rest.empty();) {
 *   auto block = info->read_block(rest, memory);                    // result<flac_block>
 *   if (!block) { ... }                                             // out_of_bounds: more of the file is needed
 *   auto n = block->copy_to(samples);                               // 16 bits, left, right, left, right
 *   rest = rest.subspan(block->size);
 * }
 * @endcode
 *
 * Each block has two checksums, which are looked at. What a wrong one is in, is `bad_message`; `find_flac_block` finds
 * the next one after that, and also the way in anywhere else in a file.
 */

#include "array.hpp"
#include "audio.hpp"
#include "bit_ops.hpp"
#include "crc.hpp"
#include "detail/assert.hpp"
#include "endian.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace reloco {

/** @brief A block of sound: up to 65535 frames, usually 4096. */
struct RELOCO_POINTER flac_block {
  std::size_t size{0};                ///< Its bytes in the file: the next one begins after them.
  std::uint64_t first{0};             ///< The number of its first frame in the file.
  std::uint32_t frames{0};            ///< A sample of each channel.
  std::uint8_t channels{0};           ///< 1 to 8.
  std::uint8_t bits{0};               ///< Of each sample: 4 to 32.
  span<const std::int32_t> samples{}; ///< All of the first channel, then all of the next.

  /** @brief The samples of channel @p c, as numbers of `bits` bits. */
  [[nodiscard]] constexpr span<const std::int32_t> channel(std::size_t c) const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(c < channels, "flac_block: no such channel");
    return samples.subspan(c * frames, frames);
  }
  /** @brief All samples, frame after frame, from 16 bits or rounded to them: their number. `capacity_exceeded` if
   * there is not enough room. */
  [[nodiscard]] RELOCO_API result<std::size_t> copy_to(span<std::int16_t> out) const noexcept;
  /** @brief The same in 32 bits, where 2^31 is the loudest. */
  [[nodiscard]] RELOCO_API result<std::size_t> copy_to(span<std::int32_t> out) const noexcept;
};

/** @brief What a FLAC file says about all of it. */
struct flac_info {
  std::uint32_t rate{0}; ///< Frames in a second.
  std::uint8_t channels{0};
  std::uint8_t bits{0};
  std::uint16_t least_block{0}; ///< Frames; the last block may be smaller.
  std::uint16_t most_block{0};
  std::uint32_t most_size{0}; ///< The bytes of the largest block, or 0 if whoever wrote it did not know.
  std::uint64_t frames{0};    ///< 0: not known.
  array<std::byte, 16> md5{}; ///< Of all samples, as little-endian numbers of whole bytes. All 0: not known.
  std::size_t data_at{0};     ///< Where the first block begins in the file.

  /** @brief What `read_block` needs, in samples of 4 bytes. */
  [[nodiscard]] constexpr std::size_t room() const noexcept {
    return std::size_t{most_block} * (std::size_t{channels} + (bits == 32 && channels == 2 ? 1U : 0U)) + 32;
  }
  /**
   * @brief Reads the block at the front of @p data into @p memory, of at least `room()` samples. `out_of_bounds` if
   * @p data ends within the block, `bad_message` if something is wrong with it.
   */
  [[nodiscard]] RELOCO_API result<flac_block> read_block(span<const std::byte> data,
                                                         span<std::int32_t> memory RELOCO_LIFETIMEBOUND) const noexcept;
};

/**
 * @brief Looks at the beginning of a file. `bad_message` if that is no FLAC file, and `out_of_bounds` if the sound does
 * not begin within @p begin: with more of the file, it may (pictures come before it).
 */
[[nodiscard]] RELOCO_API result<flac_info> read_flac_info(span<const std::byte> begin) noexcept;

/** @brief Where a block begins, and the number of its first frame. */
struct flac_place {
  std::size_t at{0};
  std::uint64_t first{0};
};
/**
 * @brief The first place in @p data that looks like the beginning of a block; one time in some millions, it is none,
 * and `read_block` says so. To play from the middle: guess where it is in the file, look there, and correct the guess.
 */
[[nodiscard]] RELOCO_API optional<flac_place> find_flac_block(const flac_info &info,
                                                              span<const std::byte> data) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "flac.ipp"
#endif

} // namespace reloco
