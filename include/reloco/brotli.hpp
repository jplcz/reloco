// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file brotli.hpp
 * @brief Decompresses Brotli (RFC 7932), as in `Content-Encoding: br` and in WOFF2 fonts, in memory the caller
 * provides: no allocation, and little stack.
 *
 * @code
 * static reloco::array<std::uint16_t, 32 * 1024> room;     // for the codes: not on the stack
 * auto r = reloco::brotli_decompress(in, out, room);       // result<brotli_result>: {consumed, produced}
 * @endcode
 *
 * - All of the output has to fit in `out`, as matches refer to it. The format does not say how large it is.
 * - How much room the codes take is up to the compressor. For a page or a file of some MiB 32 KiB to 64 KiB of memory
 *   are mostly enough; `brotli_max_room` is enough for anything. `capacity_exceeded` means that this room or `out` is
 *   too small.
 * - The program grows by the 120 KiB of words that every decoder has to know, if this is used.
 * - Damaged input gives `bad_message`, never anything outside of the output. There is no checksum. Dictionaries of
 *   one's own and windows of more than 16 MiB are not supported.
 */

#include "array.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

struct brotli_result {
  std::size_t consumed{0};
  std::size_t produced{0};
};

/** @brief How many numbers the room for the codes needs at most: about 830 KiB of memory. */
inline constexpr std::size_t brotli_max_room = 416 * 1024;

/** @brief Decompresses the Brotli stream at the start of @p in into @p out; see the file comment. */
[[nodiscard]] RELOCO_API result<brotli_result> brotli_decompress(span<const std::byte> in, span<std::byte> out,
                                                                 span<std::uint16_t> room) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "brotli.ipp"
#endif

} // namespace reloco
