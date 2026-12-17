// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file utf.hpp
 * @brief UTF-8 and UTF-16 on plain views: decoding, encoding, iteration and transcoding between buffers.
 *
 * reloco's strings already validate UTF-8 (`is_valid_utf8`, `utf8_chars`) and transcode when they own the result
 * (`try_append_utf16`, `try_to_utf16_into`). This header offers the same as free functions over views and spans, so
 * code can transcode between caller-provided buffers without an owning string, and it accepts every 16-bit code
 * unit type: `char16_t`, `std::uint16_t` and, where it is 16 bits (Windows), `wchar_t`.
 *
 * Malformed input (an invalid UTF-8 sequence, an unpaired UTF-16 surrogate) is handled by `utf_errors`:
 * - `utf_errors::strict` (default) fails with `error::invalid_argument`;
 * - `utf_errors::replace` substitutes U+FFFD, as Rust's `from_utf8_lossy`/`from_utf16_lossy` do. Windows file names
 *   and on-disk UTF-16 (FAT long names, GPT partition names) may hold unpaired surrogates, so this is the mode for
 *   displaying them.
 *
 * Transcoding into a span returns the number of code units written, or `error::out_of_bounds` when the span is too
 * small (its contents are then unspecified); the `*_length` functions size the buffer first.
 *
 * @code
 * reloco::array<char16_t, 260> wide{};
 * auto n = reloco::utf8_to_utf16(path, wide.as_span());   // for a Windows API
 * reloco::array<char, 64> name{};
 * auto m = reloco::utf16_to_utf8(gpt_name, name.as_span(), reloco::utf_errors::replace);
 * for (char32_t cp : reloco::utf16_chars(units)) { ... }
 * @endcode
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief How transcoding treats malformed input. */
enum class utf_errors {
  strict,  ///< Fail with `error::invalid_argument`.
  replace, ///< Substitute U+FFFD (the replacement character) for each malformed unit.
};

/** @brief Whether @p U is a UTF-16 code unit type: `char16_t`, `std::uint16_t`, or a 16-bit `wchar_t`. */
template <typename U>
inline constexpr bool is_utf16_unit_v =
    std::is_same_v<std::remove_cv_t<U>, char16_t> || std::is_same_v<std::remove_cv_t<U>, std::uint16_t> ||
    (std::is_same_v<std::remove_cv_t<U>, wchar_t> && sizeof(wchar_t) == 2);

/** @brief One decoded code point: U+FFFD with `valid == false` for malformed input. */
struct utf_decoded {
  char32_t code_point = 0;
  std::size_t length = 0; ///< Code units consumed: at least 1.
  bool valid = false;
};

/** @brief Up to four UTF-8 bytes for one code point. */
struct utf8_encoded {
  array<char, 4> units{};
  std::size_t length = 0;
  [[nodiscard]] constexpr string_view view() const & noexcept RELOCO_LIFETIMEBOUND {
    return string_view(units.data(), length);
  }
  string_view view() const && = delete;
};

/** @brief One or two UTF-16 code units for one code point. */
struct utf16_encoded {
  array<char16_t, 2> units{};
  std::size_t length = 0;
};

/** @brief Whether @p cp is a Unicode scalar value: at most U+10FFFF and not a surrogate. */
[[nodiscard]] constexpr bool is_unicode_scalar(char32_t cp) noexcept {
  return cp <= 0x10FFFFu && !(cp >= 0xD800u && cp <= 0xDFFFu);
}

/** @brief Decodes the UTF-8 sequence of @p text starting at @p pos (which must be inside @p text). */
[[nodiscard]] constexpr utf_decoded decode_utf8(string_view text, std::size_t pos) noexcept {
  const detail::utf8_decoded d = detail::decode_utf8(text, pos);
  return utf_decoded{d.code_point, d.length, d.valid};
}

/** @brief Decodes the UTF-16 code point of @p text starting at @p pos (which must be inside @p text). */
template <typename U, std::enable_if_t<is_utf16_unit_v<U>, int> = 0>
[[nodiscard]] constexpr utf_decoded decode_utf16(span<U> text, std::size_t pos) noexcept {

  const auto hi = static_cast<std::uint32_t>(static_cast<std::uint16_t>(text[pos]));
  if (hi < 0xD800u || hi > 0xDFFFu)
    return utf_decoded{static_cast<char32_t>(hi), 1, true};
  if (hi <= 0xDBFFu && pos + 1 < text.size()) {

    const auto lo = static_cast<std::uint32_t>(static_cast<std::uint16_t>(text[pos + 1]));
    if (lo >= 0xDC00u && lo <= 0xDFFFu)
      return utf_decoded{static_cast<char32_t>(0x10000u + ((hi - 0xD800u) << 10) + (lo - 0xDC00u)), 2, true};
  }
  return utf_decoded{char32_t{0xFFFD}, 1, false};
}

/** @brief UTF-8 encoding of @p cp; `length == 0` when @p cp is not a scalar value. */
[[nodiscard]] constexpr utf8_encoded encode_utf8(char32_t cp) noexcept {
  utf8_encoded out{{}, 0};
  if (!is_unicode_scalar(cp))
    return out;
  const auto u = static_cast<std::uint32_t>(cp);
  if (u < 0x80u) {
    RELOCO_UNSAFE("@@REASON@@") { out.units[0] = static_cast<char>(u & 0x7Fu); }
    out.length = 1;
  } else if (u < 0x800u) {
    RELOCO_UNSAFE("@@REASON@@") {
      out.units[0] = static_cast<char>(0xC0u | ((u >> 6) & 0x1Fu));
      out.units[1] = static_cast<char>(0x80u | (u & 0x3Fu));
    }
    out.length = 2;
  } else if (u < 0x10000u) {
    RELOCO_UNSAFE("@@REASON@@") {
      out.units[0] = static_cast<char>(0xE0u | ((u >> 12) & 0x0Fu));
      out.units[1] = static_cast<char>(0x80u | ((u >> 6) & 0x3Fu));
      out.units[2] = static_cast<char>(0x80u | (u & 0x3Fu));
    }
    out.length = 3;
  } else {
    RELOCO_UNSAFE("@@REASON@@") {
      out.units[0] = static_cast<char>(0xF0u | ((u >> 18) & 0x07u));
      out.units[1] = static_cast<char>(0x80u | ((u >> 12) & 0x3Fu));
      out.units[2] = static_cast<char>(0x80u | ((u >> 6) & 0x3Fu));
      out.units[3] = static_cast<char>(0x80u | (u & 0x3Fu));
    }
    out.length = 4;
  }
  return out;
}

/** @brief UTF-16 encoding of @p cp; `length == 0` when @p cp is not a scalar value. */
[[nodiscard]] constexpr utf16_encoded encode_utf16(char32_t cp) noexcept {
  utf16_encoded out{{}, 0};
  if (!is_unicode_scalar(cp))
    return out;
  const auto u = static_cast<std::uint32_t>(cp);
  if (u < 0x10000u) {
    RELOCO_UNSAFE("@@REASON@@") { out.units[0] = static_cast<char16_t>(u & 0xFFFFu); }
    out.length = 1;
  } else {
    const std::uint32_t v = u - 0x10000u;
    RELOCO_UNSAFE("@@REASON@@") {
      out.units[0] = static_cast<char16_t>(0xD800u + ((v >> 10) & 0x3FFu));
      out.units[1] = static_cast<char16_t>(0xDC00u + (v & 0x3FFu));
    }
    out.length = 2;
  }
  return out;
}

namespace detail {

template <typename U> class RELOCO_POINTER utf16_range {
public:
  class RELOCO_POINTER iterator {
  public:
    iterator(span<U> text, std::size_t pos) noexcept : text_(text), pos_(pos) {}
    // decode_utf16 indexes the span, which checks the position.
    [[nodiscard]] char32_t operator*() const noexcept { return decode_utf16(text_, pos_).code_point; }
    iterator &operator++() & noexcept {
      pos_ += decode_utf16(text_, pos_).length;
      return *this;
    }
    [[nodiscard]] friend bool operator==(const iterator &a, const iterator &b) noexcept { return a.pos_ == b.pos_; }
    [[nodiscard]] friend bool operator!=(const iterator &a, const iterator &b) noexcept { return a.pos_ != b.pos_; }

  private:
    span<U> text_;
    std::size_t pos_;
  };

  explicit utf16_range(span<U> text) noexcept : text_(text) {}
  [[nodiscard]] iterator begin() const noexcept { return iterator(text_, 0); }
  [[nodiscard]] iterator end() const noexcept { return iterator(text_, text_.size()); }

private:
  span<U> text_;
};

// The code point to emit for one decode step: the decoded one, U+FFFD, or none (strict mode failure).
[[nodiscard]] constexpr bool utf_accept(const utf_decoded &d, utf_errors mode, char32_t &cp) noexcept {
  if (d.valid) {
    cp = d.code_point;
    return true;
  }
  cp = char32_t{0xFFFD};
  return mode == utf_errors::replace;
}

[[nodiscard]] constexpr std::size_t utf8_units_of(char32_t cp) noexcept {
  return cp < 0x80u ? 1U : cp < 0x800u ? 2U : cp < 0x10000u ? 3U : 4U;
}

} // namespace detail

/** @brief Lazy range of the code points of UTF-16 @p text; each unpaired surrogate yields U+FFFD. */
template <typename U, std::enable_if_t<is_utf16_unit_v<U>, int> = 0>
[[nodiscard]] detail::utf16_range<U> utf16_chars(span<U> text) noexcept {
  return detail::utf16_range<U>(text);
}

/** @brief Whether @p text is well-formed UTF-16 (every surrogate paired). */
template <typename U, std::enable_if_t<is_utf16_unit_v<U>, int> = 0>
[[nodiscard]] constexpr bool is_valid_utf16(span<U> text) noexcept {
  for (std::size_t i = 0; i < text.size();) {
    const utf_decoded d = decode_utf16(text, i);
    if (!d.valid)
      return false;
    i += d.length;
  }
  return true;
}

/** @brief The UTF-16 code units UTF-8 @p text transcodes to. */
[[nodiscard]] inline result<std::size_t> utf8_to_utf16_length(string_view text,
                                                              utf_errors mode = utf_errors::strict) noexcept {
  std::size_t n = 0;
  for (std::size_t i = 0; i < text.size();) {
    const utf_decoded d = decode_utf8(text, i);
    char32_t cp = 0;
    if (!detail::utf_accept(d, mode, cp))
      return reloco::unexpected(error::invalid_argument);
    n += cp >= 0x10000u ? 2U : 1U;
    i += d.length;
  }
  return n;
}

/** @brief Transcodes UTF-8 @p text into @p out; returns the code units written. */
template <typename U, std::enable_if_t<is_utf16_unit_v<U> && !std::is_const_v<U>, int> = 0>
[[nodiscard]] result<std::size_t> utf8_to_utf16(string_view text, span<U> out,
                                                utf_errors mode = utf_errors::strict) noexcept {
  std::size_t w = 0;
  for (std::size_t i = 0; i < text.size();) {
    const utf_decoded d = decode_utf8(text, i);
    char32_t cp = 0;
    if (!detail::utf_accept(d, mode, cp))
      return reloco::unexpected(error::invalid_argument);
    const utf16_encoded e = encode_utf16(cp);
    if (out.size() - w < e.length)
      return reloco::unexpected(error::out_of_bounds);

    for (std::size_t k = 0; k < e.length; ++k)
      out[w++] = static_cast<U>(e.units[k]);

    i += d.length;
  }
  return w;
}

/** @brief The UTF-8 bytes UTF-16 @p text transcodes to. */
template <typename U, std::enable_if_t<is_utf16_unit_v<U>, int> = 0>
[[nodiscard]] result<std::size_t> utf16_to_utf8_length(span<U> text, utf_errors mode = utf_errors::strict) noexcept {
  std::size_t n = 0;
  for (std::size_t i = 0; i < text.size();) {
    const utf_decoded d = decode_utf16(text, i);
    char32_t cp = 0;
    if (!detail::utf_accept(d, mode, cp))
      return reloco::unexpected(error::invalid_argument);
    n += detail::utf8_units_of(cp);
    i += d.length;
  }
  return n;
}

/** @brief Transcodes UTF-16 @p text into @p out; returns the bytes written. */
template <typename U, std::enable_if_t<is_utf16_unit_v<U>, int> = 0>
[[nodiscard]] result<std::size_t> utf16_to_utf8(span<U> text, span<char> out,
                                                utf_errors mode = utf_errors::strict) noexcept {
  std::size_t w = 0;
  for (std::size_t i = 0; i < text.size();) {
    const utf_decoded d = decode_utf16(text, i);
    char32_t cp = 0;
    if (!detail::utf_accept(d, mode, cp))
      return reloco::unexpected(error::invalid_argument);
    const utf8_encoded e = encode_utf8(cp);
    if (out.size() - w < e.length)
      return reloco::unexpected(error::out_of_bounds);
    for (std::size_t k = 0; k < e.length; ++k)
      out[w++] = e.units[k];
    i += d.length;
  }
  return w;
}

} // namespace reloco
