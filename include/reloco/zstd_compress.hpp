// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file zstd_compress.hpp
 * @brief Zstandard compression (RFC 8878), from one input buffer into one output buffer, never allocating. `zstd.hpp`
 * is the other direction, as are `zstd -d` and everything else that knows the format.
 *
 * @code
 * static reloco::zstd_workspace work;            // 0.5 MiB: static, a member, or from an allocator; not on the stack
 * auto n = reloco::zstd_compress(image, out, work);                      // result<std::size_t>: the bytes written
 *
 * static reloco::basic_zstd_workspace<12> small;                         // 40 KiB, for a small machine
 * auto m = reloco::zstd_compress(log, out, small, reloco::zstd_level::smallest);
 * @endcode
 *
 * - An output of `zstd_bound(size)` bytes is always enough; for a smaller one the error is `capacity_exceeded` if the
 *   data does not fit. What does not compress is stored as it is, which costs next to nothing.
 * - `basic_zstd_workspace<WindowBits>` looks back 2^WindowBits bytes for repetitions, 10 to 22 bits. More compresses
 *   better and takes memory, here about eight times as much, and there as much as the window: a decoder that works
 *   piece by piece needs `zstd_window_size`.
 * - Data that comes in pieces may be compressed one by one: several frames in a row are one file for `zstd`, and for
 *   `zstd_decoder`, which goes on with the next. Pieces of some 100 KB or more lose little.
 * - The frame says how large its content is, and has a checksum of it.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "deflate.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "xxhash.hpp"
#include "zstd.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace reloco {

/** @brief How long to look for repetitions. */
enum class zstd_level : std::uint8_t { fastest, balanced, smallest };

namespace detail::zstd {

/** @brief Literals, and then a repetition of something before. */
struct sequence {
  std::uint32_t literals{0};
  std::uint32_t length{0};
  std::uint32_t offset{0}; // as it is written: 1 to 3 for one of the last three, else the distance and 3
};
/** @brief What a symbol does to the state of an FSE code. */
struct fse_step {
  std::uint32_t bits{0};
  std::int32_t find{0};
};
/** @brief An FSE code to write with. */
template <std::size_t States, std::size_t Symbols> struct fse_writer_table {
  array<std::uint16_t, States> next{};
  array<fse_step, Symbols> steps{};
};
struct pack_tables {
  array<std::uint32_t, 256> count{};
  array<std::int16_t, 53> normal{};
  array<std::uint8_t, 512> spread{};
  fse_writer_table<512, 36> literal_lengths{};
  fse_writer_table<256, 32> offsets{};
  fse_writer_table<512, 53> match_lengths{}; // also for the weights
  array<std::uint8_t, 256> huffman_length{};
  array<std::uint16_t, 256> huffman_code{};
  array<std::uint8_t, 256> old_length{}; // of the last block that had a code
  array<std::uint16_t, 256> old_code{};
  array<std::uint8_t, 256> weights{};
  array<std::uint16_t, 256> frequency{};
  array<std::uint32_t, 288> scratch{};
  array<std::uint16_t, 288> order{};
};
/** @brief A workspace of any size. */
struct RELOCO_POINTER pack_space {
  span<std::uint32_t> head;
  span<std::uint32_t> previous;
  span<std::byte> literals;
  span<sequence> sequences;
  pack_tables &tables;
};

} // namespace detail::zstd

/** @brief The compressor's memory, provided by the caller. Reusable, one call at a time; contents don't matter. */
template <unsigned WindowBits = 16> class basic_zstd_workspace {
  static_assert(WindowBits >= 10 && WindowBits <= 22, "zstd: a window has 10 to 22 bits here");
  static constexpr std::size_t block = std::size_t{1} << (WindowBits < 17 ? WindowBits : 17U);

public:
  /** @brief For `zstd_compress`. */
  [[nodiscard]] operator detail::zstd::pack_space() & noexcept RELOCO_LIFETIMEBOUND {
    return {head_.as_span(), previous_.as_span(), literals_.as_span(), sequences_.as_span(), tables_};
  }

private:
  array<std::uint32_t, std::size_t{1} << (WindowBits < 18 ? WindowBits - 1U : 17U)> head_{};
  array<std::uint32_t, std::size_t{1} << WindowBits> previous_{};
  array<std::byte, block> literals_{};
  array<detail::zstd::sequence, (block / 16 > 256 ? block / 16 : 256)> sequences_{};
  detail::zstd::pack_tables tables_{};
};
using zstd_workspace = basic_zstd_workspace<>;

/** @brief The most bytes that `zstd_compress` writes for @p size bytes of input. */
[[nodiscard]] constexpr std::size_t zstd_bound(std::size_t size) noexcept { return size + size / 256U + 32U; }

/** @brief Compresses @p in into a frame; the bytes written to @p out. */
[[nodiscard]] RELOCO_API result<std::size_t> zstd_compress(span<const std::byte> in, span<std::byte> out,
                                                           detail::zstd::pack_space work,
                                                           zstd_level level = zstd_level::balanced) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "zstd_compress.ipp"
#endif

} // namespace reloco
