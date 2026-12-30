// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file deflate.hpp
 * @brief DEFLATE compression (RFC 1951) and its zlib (RFC 1950) and gzip (RFC 1952) containers, from one input buffer
 * into one output buffer, never allocating. `inflate.hpp` is the other direction.
 *
 * @code
 * static reloco::deflate_workspace work;      // 164 KiB: static, a member, or from an allocator; not on the stack
 * auto n = reloco::gzip_compress(text, out, work);                   // result<std::size_t>: the bytes written
 *
 * static reloco::basic_deflate_workspace<10> small;                  // 11 KiB, for a small machine
 * auto m = reloco::zlib_compress(log, out, small, reloco::deflate_level::smallest);
 * @endcode
 *
 * An output of `deflate_bound(size)` bytes is always enough; for a smaller one the error is `capacity_exceeded` if the
 * data does not fit. What does not compress is stored as it is, which costs next to nothing.
 *
 * `basic_deflate_workspace<WindowBits>` looks back 2^WindowBits bytes for repetitions, 9 to 15 bits. More compresses
 * better and takes memory; the data can be decompressed by anything either way.
 */

#include "adler32.hpp"
#include "array.hpp"
#include "crc.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief How long to look for repetitions. */
enum class deflate_level : std::uint8_t { fastest, balanced, smallest };

namespace detail {

/** @brief The codes of one block, and scratch space to make them. */
struct deflate_tables {
  static constexpr std::size_t symbols = 286 + 30; // literals and lengths, then distances
  array<std::uint16_t, symbols> frequency{};
  array<std::uint8_t, symbols> length{};
  array<std::uint16_t, symbols> code{};
  array<std::uint32_t, 288> scratch{};
  array<std::uint16_t, 288> order{};
};

/** @brief A workspace of any size. */
struct RELOCO_POINTER deflate_space {
  span<std::uint16_t> head;
  span<std::uint16_t> previous;
  span<std::uint32_t> tokens;
  deflate_tables &tables;
};

} // namespace detail

/** @brief The compressor's memory, provided by the caller. Reusable, one call at a time; contents don't matter. */
template <unsigned WindowBits = 15> class basic_deflate_workspace {
  static_assert(WindowBits >= 9 && WindowBits <= 15, "deflate: a window has 9 to 15 bits");

public:
  /** @brief For the functions below. */
  [[nodiscard]] operator detail::deflate_space() & noexcept RELOCO_LIFETIMEBOUND {
    return {head_.as_span(), previous_.as_span(), tokens_.as_span(), tables_};
  }

private:
  array<std::uint16_t, std::size_t{1} << (WindowBits - 1U)> head_{};
  array<std::uint16_t, std::size_t{1} << WindowBits> previous_{};
  array<std::uint32_t, (WindowBits > 11 ? std::size_t{1} << (WindowBits - 1U) : std::size_t{1024})> tokens_{};
  detail::deflate_tables tables_{};
};
using deflate_workspace = basic_deflate_workspace<>;

/** @brief The most bytes any of the functions below writes for @p size bytes of input. */
[[nodiscard]] constexpr std::size_t deflate_bound(std::size_t size) noexcept { return size + size / 200U + 32U; }

/** @brief Compresses @p in into a raw DEFLATE stream; the bytes written to @p out. */
[[nodiscard]] RELOCO_API result<std::size_t> deflate(span<const std::byte> in, span<std::byte> out,
                                                     detail::deflate_space work,
                                                     deflate_level level = deflate_level::balanced) noexcept;
/** @brief Compresses one message of a protocol that keeps its connection open, such as WebSocket (RFC 7692): a raw
 * stream without an end, up to the byte boundary after the last block. `inflate_message` is the reverse. */
[[nodiscard]] RELOCO_API result<std::size_t> deflate_message(span<const std::byte> in, span<std::byte> out,
                                                             detail::deflate_space work,
                                                             deflate_level level = deflate_level::balanced) noexcept;
/** @brief The same into a zlib stream, with an Adler-32 of the data. */
[[nodiscard]] RELOCO_API result<std::size_t> zlib_compress(span<const std::byte> in, span<std::byte> out,
                                                           detail::deflate_space work,
                                                           deflate_level level = deflate_level::balanced) noexcept;
/** @brief The same into a gzip member, with a CRC-32 of the data, and no name or time. */
[[nodiscard]] RELOCO_API result<std::size_t> gzip_compress(span<const std::byte> in, span<std::byte> out,
                                                           detail::deflate_space work,
                                                           deflate_level level = deflate_level::balanced) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "deflate.ipp"
#endif

} // namespace reloco
