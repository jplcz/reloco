// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file base64.hpp
 * @brief Base64 (RFC 4648) encoding and decoding into caller-provided buffers, never allocating.
 *
 * | `base64_variant`     | Alphabet's last two | Padding                |
 * |----------------------|---------------------|------------------------|
 * | `standard`           | `+` `/`             | `=` written, required  |
 * | `standard_unpadded`  | `+` `/`             | none written, rejected |
 * | `url`                | `-` `_`             | `=` written, required  |
 * | `url_unpadded`       | `-` `_`             | none written, rejected |
 *
 * Decoding is strict, so every byte string has exactly one accepted encoding: characters outside the alphabet
 * (whitespace and line breaks included), misplaced or missing padding, and nonzero leftover bits in the last
 * character fail with `error::invalid_argument`. An output buffer that is too small fails with
 * `error::capacity_exceeded`, before anything is written. Size the output with `base64_encoded_size` /
 * `base64_decoded_max_size`.
 *
 * @code
 * reloco::array<char, reloco::base64_encoded_size(3)> text{};
 * auto n = reloco::base64_encode(reloco::as_bytes(raw), text.as_span()); // 4 characters
 *
 * reloco::array<std::byte, 64> bytes{};
 * auto m = reloco::base64_decode("aGVsbG8=", bytes.as_span());       // 5 bytes: "hello"
 * @endcode
 */

#include "error.hpp"
#include "expected.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief Alphabet and padding; see the table in the file documentation. */
enum class base64_variant : std::uint8_t { standard, standard_unpadded, url, url_unpadded };

namespace detail {

constexpr bool base64_padded(base64_variant v) noexcept {
  return v == base64_variant::standard || v == base64_variant::url;
}

} // namespace detail

/** @brief Characters `base64_encode` writes for @p bytes input bytes. */
[[nodiscard]] constexpr std::size_t base64_encoded_size(std::size_t bytes,
                                                        base64_variant v = base64_variant::standard) noexcept {
  const std::size_t whole = bytes / 3 * 4;
  const std::size_t tail = bytes % 3;
  if (tail == 0) {
    return whole;
  }
  return whole + (detail::base64_padded(v) ? 4 : tail + 1);
}

/** @brief The most bytes `base64_decode` can produce from @p chars characters. */
[[nodiscard]] constexpr std::size_t base64_decoded_max_size(std::size_t chars) noexcept {
  return chars / 4 * 3 + (chars % 4) * 3 / 4;
}

/** @brief Encodes @p in into @p out; returns the number of characters written. No terminating NUL is written. */
[[nodiscard]] RELOCO_API result<std::size_t> base64_encode(span<const std::byte> in, span<char> out,
                                                           base64_variant v = base64_variant::standard) noexcept;
/**
 * @brief Decodes @p in into @p out; returns the number of bytes written. Strict (see the file documentation);
 * nothing is written unless the whole input is valid and fits.
 */
[[nodiscard]] RELOCO_API result<std::size_t> base64_decode(string_view in, span<std::byte> out,
                                                           base64_variant v = base64_variant::standard) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "base64.ipp"
#endif

} // namespace reloco
