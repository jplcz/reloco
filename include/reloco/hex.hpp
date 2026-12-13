// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file hex.hpp
 * @brief Hexadecimal (base16) encoding and decoding of byte strings into caller-provided buffers, never allocating.
 *
 * `hex_encode` writes two digits per byte, lowercase by default. `hex_decode` accepts either case but nothing else:
 * an odd length, a `0x` prefix, separators or whitespace fail with `error::invalid_argument`. An output buffer that
 * is too small fails with `error::capacity_exceeded`, before anything is written.
 *
 * @code
 * reloco::array<char, 8> text{};
 * auto n = reloco::hex_encode(reloco::as_bytes(word), text.as_span()); // "deadbeef"
 * reloco::array<std::byte, 4> back{};
 * auto m = reloco::hex_decode("DEADbeef", back.as_span());              // 4 bytes
 * @endcode
 */

#include "error.hpp"
#include "expected.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief Digit case for `hex_encode`. */
enum class hex_case : std::uint8_t { lower, upper };

namespace detail {
constexpr int hex_value(char c) noexcept {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}
} // namespace detail

/** @brief Characters `hex_encode` writes for @p bytes input bytes. */
[[nodiscard]] constexpr std::size_t hex_encoded_size(std::size_t bytes) noexcept { return bytes * 2; }

/** @brief Bytes `hex_decode` writes for @p chars characters (when @p chars is even). */
[[nodiscard]] constexpr std::size_t hex_decoded_size(std::size_t chars) noexcept { return chars / 2; }

/** @brief Encodes @p in into @p out; returns the number of characters written. No terminating NUL is written. */
[[nodiscard]] inline result<std::size_t> hex_encode(span<const std::byte> in, span<char> out,
                                                    hex_case letters = hex_case::lower) noexcept {
  if (in.size() > out.size() / 2) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const unsigned alpha = letters == hex_case::upper ? 'A' : 'a';
  std::size_t o = 0;
  for (const std::byte b : in) {
    const auto v = static_cast<unsigned>(b);
    const unsigned hi = v >> 4U;
    const unsigned lo = v & 0x0FU;
    out[o++] = static_cast<char>(hi < 10 ? unsigned{'0'} + hi : alpha + (hi - 10));
    out[o++] = static_cast<char>(lo < 10 ? unsigned{'0'} + lo : alpha + (lo - 10));
  }
  return o;
}

/** @brief Decodes @p in into @p out; returns the number of bytes written. Nothing is written on failure. */
[[nodiscard]] inline result<std::size_t> hex_decode(string_view in, span<std::byte> out) noexcept {
  if (in.size() % 2 != 0) {
    return reloco::unexpected(error::invalid_argument);
  }
  for (const char c : in) {
    if (detail::hex_value(c) < 0) {
      return reloco::unexpected(error::invalid_argument);
    }
  }
  const std::size_t produced = in.size() / 2;
  if (out.size() < produced) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  for (std::size_t i = 0; i < produced; ++i) {
    out[i] = static_cast<std::byte>((detail::hex_value(in[2 * i]) << 4) | detail::hex_value(in[2 * i + 1]));
  }
  return produced;
}

} // namespace reloco
