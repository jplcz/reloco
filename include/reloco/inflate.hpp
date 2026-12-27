// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file inflate.hpp
 * @brief DEFLATE decompression (RFC 1951) and its zlib (RFC 1950) and gzip (RFC 1952) containers, from one input
 * buffer into one output buffer, never allocating.
 *
 * - `inflate(in, out, work)`: a raw DEFLATE stream (as in ZIP entries, PNG after its zlib header, HTTP `deflate` bodies
 *   sent raw).
 * - `zlib_decompress(in, out, work)`: a zlib stream; verifies the Adler-32 trailer. A preset dictionary is
 *   `error::unsupported_operation`.
 * - `gzip_decompress(in, out, work)`: one gzip member; verifies the header CRC (if present), the CRC-32 and the length
 * in the trailer. Concatenated members (as `cat a.gz b.gz` makes) are decoded by calling it again on the rest of the
 *   input: `consumed` says where that starts. `gzip_uncompressed_size(in)` reads the size a single-member file
 *   declares, to size the output (modulo 4 GiB, as the format stores it).
 *
 * Each returns how many input bytes the stream took (`consumed`; trailing data after it is left alone) and how many
 * bytes it wrote (`produced`). Errors: corrupt or truncated data and checksum mismatches are `error::bad_message`;
 * an output buffer too small for the data is `error::capacity_exceeded` (the output then begins with a prefix of
 * the data, up to the last symbol that fit whole).
 *
 * The whole output must fit in @p out: the decoder copies back-references straight from it, which is what lets it
 * work without a 32 KiB window buffer of its own. Its Huffman tables (about 3.3 KiB) live in an `inflate_workspace`
 * the caller provides, so the decoder itself uses well under 200 bytes of stack. Huffman codes up to 9 bits long
 * (nearly all symbols in practice) are decoded with one table lookup.
 *
 * @code
 * static reloco::inflate_workspace work; // or a member, or from an allocator
 * auto size = reloco::gzip_uncompressed_size(image);
 * // ... get a buffer of *size bytes ...
 * auto r = reloco::gzip_decompress(image, buffer, work);
 * if (!r) return r.error();
 * use(buffer.first(r->produced));
 * @endcode
 */

#include "adler32.hpp"
#include "array.hpp"
#include "crc.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief What a decompression call took and wrote. */
struct inflate_result {
  /** @brief Input bytes that belonged to the stream. */
  std::size_t consumed{0};
  /** @brief Bytes written to the output. */
  std::size_t produced{0};
};

namespace detail {

inline constexpr unsigned inflate_max_bits = 15;

/** @brief A canonical Huffman code: counts and sorted symbols (for long codes), plus a lookup table. */
template <std::size_t Symbols, unsigned FastBits> struct inflate_huffman {
  static constexpr std::size_t fast_size = std::size_t{1} << FastBits;
  array<std::uint16_t, inflate_max_bits + 1> count{};
  array<std::uint16_t, Symbols> symbol{};
  /** @brief Indexed by the next FastBits input bits: `symbol | length << 12`, or 0 for a longer code. */
  array<std::uint16_t, fast_size> fast{};

  /**
   * @brief Builds the code from @p n code lengths starting at @p lengths[offset]. Returns 0 for a complete code,
   * a positive number for an incomplete one, -1 for an over-subscribed one.
   */
  int build(const array<std::uint8_t, 320> &lengths, std::size_t offset, std::size_t n) noexcept;
};

using inflate_litlen_code = inflate_huffman<288, 9>;
using inflate_dist_code = inflate_huffman<30, 9>;
using inflate_codelen_code = inflate_huffman<19, 7>;

} // namespace detail

/**
 * @brief The decoder's tables (about 3.3 KiB), provided by the caller so they stay off the stack: static, a member,
 * or from an allocator. Reusable across calls, one call at a time; contents don't matter.
 */
struct inflate_workspace {
  detail::inflate_litlen_code litlen{};
  detail::inflate_dist_code dist{};
  detail::inflate_codelen_code codelen{};
  array<std::uint8_t, 320> lengths{};
};

/** @brief Decompresses the raw DEFLATE stream at the start of @p in into @p out. */
[[nodiscard]] RELOCO_API result<inflate_result> inflate(span<const std::byte> in, span<std::byte> out,
                                                        inflate_workspace &work) noexcept;

/** @brief Decompresses all of @p in, one message as `deflate_message` or RFC 7692 (WebSocket) makes it, into @p out;
 * the bytes written. */
[[nodiscard]] RELOCO_API result<std::size_t> inflate_message(span<const std::byte> in, span<std::byte> out,
                                                             inflate_workspace &work) noexcept;

/** @brief Decompresses the zlib stream at the start of @p in into @p out and checks its Adler-32. */
[[nodiscard]] RELOCO_API result<inflate_result> zlib_decompress(span<const std::byte> in, span<std::byte> out,
                                                                inflate_workspace &work) noexcept;

/** @brief Decompresses the gzip member at the start of @p in into @p out and checks its CRC-32 and length. */
[[nodiscard]] RELOCO_API result<inflate_result> gzip_decompress(span<const std::byte> in, span<std::byte> out,
                                                                inflate_workspace &work) noexcept;

/**
 * @brief The uncompressed size a gzip file declares in its last four bytes (modulo 2^32). Meaningful for a single
 * member; `error::bad_message` if @p in is too short or not gzip.
 */
[[nodiscard]] RELOCO_API result<std::uint32_t> gzip_uncompressed_size(span<const std::byte> in) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "inflate.ipp"
#endif

} // namespace reloco
