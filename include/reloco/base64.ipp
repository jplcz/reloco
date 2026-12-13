// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file base64.ipp
 * @brief Out-of-line bodies for `base64.hpp`. Included from `base64.hpp` inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail {

constexpr bool base64_url(base64_variant v) noexcept {
  return v == base64_variant::url || v == base64_variant::url_unpadded;
}

constexpr char base64_digit(unsigned value, base64_variant v) noexcept {
  if (value < 26) {
    return static_cast<char>('A' + value);
  }
  if (value < 52) {
    return static_cast<char>('a' + (value - 26));
  }
  if (value < 62) {
    return static_cast<char>('0' + (value - 52));
  }
  if (value == 62) {
    return base64_url(v) ? '-' : '+';
  }
  return base64_url(v) ? '_' : '/';
}

/** @brief The 6-bit value of @p c, or -1 if it is not in the variant's alphabet. */
constexpr int base64_value(char c, base64_variant v) noexcept {
  if (c >= 'A' && c <= 'Z') {
    return c - 'A';
  }
  if (c >= 'a' && c <= 'z') {
    return c - 'a' + 26;
  }
  if (c >= '0' && c <= '9') {
    return c - '0' + 52;
  }
  if (c == (base64_url(v) ? '-' : '+')) {
    return 62;
  }
  if (c == (base64_url(v) ? '_' : '/')) {
    return 63;
  }
  return -1;
}

} // namespace detail

RELOCO_API result<std::size_t> base64_encode(span<const std::byte> in, span<char> out, base64_variant v) noexcept {
  const std::size_t needed = base64_encoded_size(in.size(), v);
  if (out.size() < needed) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  std::size_t o = 0;
  std::size_t i = 0;
  for (; i + 3 <= in.size(); i += 3) {
    const auto group =
        static_cast<unsigned>((static_cast<unsigned>(in[i]) << 16U) | (static_cast<unsigned>(in[i + 1]) << 8U) |
                              static_cast<unsigned>(in[i + 2]));
    out[o++] = detail::base64_digit((group >> 18U) & 63U, v);
    out[o++] = detail::base64_digit((group >> 12U) & 63U, v);
    out[o++] = detail::base64_digit((group >> 6U) & 63U, v);
    out[o++] = detail::base64_digit(group & 63U, v);
  }
  const std::size_t tail = in.size() - i;
  if (tail != 0) {
    unsigned group = static_cast<unsigned>(in[i]) << 16U;
    if (tail == 2) {
      group |= static_cast<unsigned>(in[i + 1]) << 8U;
    }
    out[o++] = detail::base64_digit((group >> 18U) & 63U, v);
    out[o++] = detail::base64_digit((group >> 12U) & 63U, v);
    if (tail == 2) {
      out[o++] = detail::base64_digit((group >> 6U) & 63U, v);
    }
    if (detail::base64_padded(v)) {
      out[o++] = '=';
      if (tail == 1) {
        out[o++] = '=';
      }
    }
  }
  return o;
}

RELOCO_API result<std::size_t> base64_decode(string_view in, span<std::byte> out, base64_variant v) noexcept {
  std::size_t chars = in.size();
  if (detail::base64_padded(v)) {
    if (chars % 4 != 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (chars != 0 && in[chars - 1] == '=') {
      --chars;
      if (in[chars - 1] == '=') {
        --chars;
      }
    }
  } else if (chars % 4 == 1) {
    return reloco::unexpected(error::invalid_argument);
  }
  // Validate everything first, so a failure writes nothing.
  for (std::size_t i = 0; i < chars; ++i) {
    if (detail::base64_value(in[i], v) < 0) {
      return reloco::unexpected(error::invalid_argument);
    }
  }
  const std::size_t tail = chars % 4;
  if (tail == 1) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (tail != 0) {
    // The bits of the last character that do not reach a whole byte must be zero (canonical encoding).
    const auto last = static_cast<unsigned>(detail::base64_value(in[chars - 1], v));
    if ((tail == 2 && (last & 0x0FU) != 0) || (tail == 3 && (last & 0x03U) != 0)) {
      return reloco::unexpected(error::invalid_argument);
    }
  }
  const std::size_t produced = chars / 4 * 3 + (tail == 0 ? 0 : tail - 1);
  if (out.size() < produced) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  std::size_t o = 0;
  std::size_t i = 0;
  unsigned group = 0;
  unsigned filled = 0;
  for (; i < chars; ++i) {
    group = (group << 6U) | static_cast<unsigned>(detail::base64_value(in[i], v));
    if (++filled == 4) {
      out[o++] = static_cast<std::byte>((group >> 16U) & 0xFFU);
      out[o++] = static_cast<std::byte>((group >> 8U) & 0xFFU);
      out[o++] = static_cast<std::byte>(group & 0xFFU);
      group = 0;
      filled = 0;
    }
  }
  if (filled == 2) {
    out[o++] = static_cast<std::byte>((group >> 4U) & 0xFFU);
  } else if (filled == 3) {
    out[o++] = static_cast<std::byte>((group >> 10U) & 0xFFU);
    out[o++] = static_cast<std::byte>((group >> 2U) & 0xFFU);
  }
  return o;
}
