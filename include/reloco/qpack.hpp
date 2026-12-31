// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file qpack.hpp
 * @brief The headers of HTTP/3 as bytes (QPACK, RFC 9204). Most programs want `http3.hpp`, which uses this.
 *
 * @code
 * auto size = reloco::qpack::encode(first, rest, room);                  // result<size_t>
 * auto headers = reloco::qpack::decode(block, text.as_span(), list.as_span());      // result<http::header_list>
 * @endcode
 *
 * Text has a Huffman code, and what is in the table of the standard is sent as a number. Headers that were sent before
 * are not remembered: this side allows the other one no room for that, as the standard lets it, and uses none. So no
 * request waits for the headers of another, and no secret can be guessed from the size of what is sent.
 */

#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hpack.hpp"
#include "http.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>

namespace reloco {
namespace qpack {

/** @brief How large headers are by HTTP/3's own count (RFC 9114, 4.2.2); `encode` never makes more bytes than that, and
 * 2. */
[[nodiscard]] RELOCO_API std::size_t section_size(span<const http::header> list) noexcept;

/** @brief Writes @p first, then @p rest, names in small letters: how many bytes. `capacity_exceeded` without room. */
[[nodiscard]] RELOCO_API result<std::size_t> encode(span<const http::header> first, span<const http::header> rest,
                                                    span<std::byte> to) noexcept;

/** @brief Reads one block. The text of the headers is in @p text or constant, and good as long as that. `bad_message`,
 * or `capacity_exceeded` if there is no room. */
[[nodiscard]] RELOCO_API result<http::header_list> decode(span<const std::byte> block,
                                                          span<char> text RELOCO_LIFETIME_CAPTURE_BY(list),
                                                          span<http::header> list RELOCO_LIFETIMEBOUND) noexcept;

} // namespace qpack

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "qpack.ipp"
#endif

} // namespace reloco
