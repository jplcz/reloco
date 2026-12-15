// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lz4.hpp
 * @brief LZ4 compression and decompression: the block format, the frame format (what the `lz4` tool and U-Boot use)
 * and the legacy format (what Linux uses for compressed kernels and initramfs), between caller-provided buffers,
 * never allocating.
 *
 * Blocks:
 * - `lz4_decompress_block(in, out)`: decodes one block; returns the bytes written. Strict bounds checking, so
 *   untrusted input is safe. As in the reference decoder, a match offset of 0 and a block whose last match is
 *   followed by fewer than 5 literals are `error::bad_message`.
 * - `lz4_compress_block(in, out, state)`: greedy compression, equivalent to `LZ4_compress_default` (output differs
 *   byte for byte, but any LZ4 decoder reads it). `state` is a 16 KiB hash table the caller provides, so nothing
 *   large lands on the stack. Size `out` with `lz4_compress_bound(in.size())` to never fail.
 *
 * Frames:
 * - `lz4_decompress_frame(in, out)`: one frame, with or without block/content checksums, content size, and linked
 *   or independent blocks; returns `consumed` and `produced` like `inflate.hpp`. A skippable frame is consumed with
 *   nothing produced. A legacy stream (`lz4 -l`, Linux) is decoded too: it has no end mark, so decoding stops at
 *   the end of the input or at the first word that cannot be a block size (such as the uncompressed size Linux
 *   appends), leaving it unconsumed. Dictionaries are `error::unsupported_operation`.
 * - `lz4_compress_frame(in, out, state, options)`: independent blocks, an XXH32 content checksum and the content
 *   size by default. Size `out` with `lz4_compress_frame_bound(in.size(), options)`.
 *
 * Errors: corrupt or truncated data and checksum mismatches are `error::bad_message`; a too-small output is
 * `error::capacity_exceeded`.
 *
 * @code
 * reloco::lz4_compress_state state; // 16 KiB: static, or from an allocator
 * auto packed = reloco::lz4_compress_frame(data, out, state);
 * auto back = reloco::lz4_decompress_frame(out.first(*packed), restored);
 * @endcode
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "span.hpp"
#include "xxhash.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief The compressor's hash table (4096 positions, 16 KiB). Reusable across calls; contents don't matter. */
struct lz4_compress_state {
  array<std::uint32_t, 4096> table{};
};

/** @brief What a frame decompression call took and wrote. */
struct lz4_frame_result {
  std::size_t consumed{0};
  std::size_t produced{0};
};

/** @brief Maximum uncompressed size of each block in a frame. */
enum class lz4_block_size : std::uint8_t { kib64 = 4, kib256 = 5, mib1 = 6, mib4 = 7 };

/** @brief Frame compression options. */
struct lz4_frame_options {
  lz4_block_size block_size{lz4_block_size::kib64};
  bool content_checksum{true};
  bool block_checksum{false};
  bool content_size{true};
};

/** @brief The largest input `lz4_compress_block` accepts (as in the reference implementation). */
inline constexpr std::size_t lz4_max_input_size = 0x7E000000;

/** @brief The largest block `lz4_compress_block` can produce from @p size input bytes. */
[[nodiscard]] constexpr std::size_t lz4_compress_bound(std::size_t size) noexcept { return size + size / 255 + 16; }

namespace detail {

inline constexpr std::size_t lz4_min_match = 4;
inline constexpr std::size_t lz4_last_literals = 5;
inline constexpr std::size_t lz4_mf_limit = 12;
inline constexpr std::uint32_t lz4_frame_magic = 0x184D2204U;
inline constexpr std::uint32_t lz4_legacy_magic = 0x184C2102U;

constexpr std::size_t lz4_block_bytes(lz4_block_size s) noexcept {
  return std::size_t{1} << (8U + 2U * static_cast<unsigned>(s));
}

} // namespace detail

/** @brief The largest frame `lz4_compress_frame` can produce from @p size input bytes with @p options. */
[[nodiscard]] constexpr std::size_t lz4_compress_frame_bound(std::size_t size,
                                                             lz4_frame_options options = {}) noexcept {
  const std::size_t block = detail::lz4_block_bytes(options.block_size);
  const std::size_t blocks = (size + block - 1) / block;
  return 4 + 2 + (options.content_size ? 8 : 0) + 1 + size + blocks * (4 + (options.block_checksum ? 4 : 0)) + 4 +
         (options.content_checksum ? 4 : 0);
}

/** @brief Decompresses one LZ4 block from @p in into @p out; returns the number of bytes written. */
[[nodiscard]] RELOCO_API result<std::size_t> lz4_decompress_block(span<const std::byte> in,
                                                                  span<std::byte> out) noexcept;
/**
 * @brief Compresses @p in into one LZ4 block in @p out; returns the number of bytes written. Inputs above
 * `lz4_max_input_size` are `error::invalid_argument`.
 */
[[nodiscard]] RELOCO_API result<std::size_t> lz4_compress_block(span<const std::byte> in, span<std::byte> out,
                                                                lz4_compress_state &state) noexcept;
/** @brief Compresses @p in into one LZ4 frame in @p out; returns the number of bytes written. */
[[nodiscard]] RELOCO_API result<std::size_t> lz4_compress_frame(span<const std::byte> in, span<std::byte> out,
                                                                lz4_compress_state &state,
                                                                lz4_frame_options options = {}) noexcept;
/**
 * @brief Decompresses the LZ4 frame or legacy stream (or skips the skippable frame) at the start of @p in into @p out.
 */
[[nodiscard]] RELOCO_API result<lz4_frame_result> lz4_decompress_frame(span<const std::byte> in,
                                                                       span<std::byte> out) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "lz4.ipp"
#endif

} // namespace reloco
