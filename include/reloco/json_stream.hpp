// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file json_stream.hpp
 * @brief Streaming JSON text (RFC 8259): a writer that sends JSON to a `data_sink` and a strict pull reader that
 * returns `data_event`s, neither allocating. For a whole document as a value, see `json.hpp` (`json::parse`,
 * `json::dump`).
 *
 * - `json_writer`: the same calls as `cbor_writer`, so code can write either format. Stream style: calls chain or
 *   use `<<`, and the first error sticks until `finish()`. Commas, colons and (with an indent) line breaks are
 *   added for you; inside an object, a string where a key belongs is the key. Strings are escaped (`"`, `\`,
 *   control characters) and must be valid UTF-8. CBOR-only items follow RFC 8949 section 6.1: byte strings become
 *   base64url strings, undefined becomes null, tags are dropped; another simple value is
 *   `error::unsupported_operation`. Exactly one top-level value.
 * - `json_reader`: strict RFC 8259. No comments, trailing commas, leading zeros, single quotes or bare words;
 *   strings must be valid UTF-8 with valid escapes (a lone surrogate is an error); nothing may follow the value but
 *   whitespace. Integers that fit 64 bits are `integer` (negative) or `unsigned_integer` events; any other number
 *   is a `number_text` event with its text. A string with escapes is `encoded`: copy it out with
 *   `decode_string` (its decoded length is `e.value`).
 *
 * Errors: malformed text is `error::bad_message`; nesting deeper than `data_max_depth` is
 * `error::capacity_exceeded`; misplaced writer calls (a value where a key belongs, ending the wrong container, a
 * second top-level value, finishing early) are `error::invalid_state`; invalid UTF-8 or a malformed number given
 * to the writer is `error::invalid_argument`. A reader error is final.
 *
 * **Floating point** is opt-in: define `RELOCO_ENABLE_FLOAT` (the same in every translation unit) to write floats
 * and to convert `number_text` to `double`. Both use the C library, `snprintf` and `strtod`, so they follow its
 * locale; keep the C locale's `.` decimal point. Floats are written in the fewest digits (15 to 17) that read back
 * to the same `double`, always with a `.` or an exponent; NaN and infinities are written as `null`. Without it,
 * numbers read stay text, and `float_bits` is written in integer arithmetic (shortest digits that read back,
 * plain decimal) for 2^-70 <= |x| <= 2^64, which covers every `fixed_point` value; other magnitudes are
 * `error::unsupported_operation`.
 *
 * @code
 * reloco::json_reader r(R"({"name":"eth0","mtu":1500,"up":true})");
 * for (auto e = r.next(); e && e->kind != reloco::data_kind::end; e = r.next()) {
 *   // begin_object, text "name", text "eth0", text "mtu", unsigned_integer 1500, text "up", boolean, end_object
 * }
 *
 * reloco::string out;
 * reloco::string_sink sink(out);
 * reloco::json_writer w(sink, 2); // indent by two spaces
 * w.begin_object().key("mtu").value(9000).key("addrs").begin_array() << "10.0.0.1" << "fe80::1";
 * w.end_array().end_object();
 * if (!w.finish())
 *   return; // out holds the text
 * @endcode
 */

#include "array.hpp"
#include "base64.hpp"
#include "bit_ops.hpp"
#include "data_event.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "fixed_int.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "utf.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

#ifdef RELOCO_ENABLE_FLOAT
#include <cstdio>
#include <cstdlib>
#endif

namespace reloco {

namespace detail {

/**
 * @brief Formats the `double` with bits @p bits into @p out (at least `json_int_float_chars` characters) in integer
 * arithmetic (`fixed_int<128, false>`), without floating point or the C library: the shortest decimal that reads
 * back to the same `double`, always with a `.`. A `fixed_point` value stored as a `double` (exactly, when its raw
 * value is under 2^53) reads back to itself too. Returns the length, 0 for NaN and
 * infinities, and `error::unsupported_operation` outside 2^-70 <= |x| <= 2^64 (zero included), a range that
 * covers every `fixed_point` value.
 */
RELOCO_API result<std::size_t> json_format_double_int(std::uint64_t bits, span<char> out) noexcept;
inline constexpr std::size_t json_int_float_chars = 64;

/** @brief Formats the `double` with bits @p bits into @p out (at least 32 characters); 0 for NaN and infinities. */
using json_float_formatter = std::size_t (*)(std::uint64_t bits, span<char> out) noexcept;

/**
 * @brief Converts the JSON number @p text to `double` bits, using @p scratch (at least `text.size() + 1`
 * characters) for the NUL-terminated copy `strtod` needs.
 */
using json_float_parser = result<std::uint64_t> (*)(string_view text, span<char> scratch) noexcept;

#ifdef RELOCO_ENABLE_FLOAT

inline std::size_t json_format_double(std::uint64_t bits, span<char> out) noexcept {
  if ((bits & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL) {
    return 0; // NaN or infinity
  }
  const double v = reloco::bit_cast<double>(bits);
  int n = 0;
  for (int precision = 15; precision <= 17; ++precision) {
    if (out.empty())
      return 0;
    RELOCO_UNSAFE("out is not empty, so snprintf writes at most out.size() characters including a NUL, and strtod "
                  "reads that NUL-terminated text") {
      n = std::snprintf(out.data(), out.size(), "%.*g", precision, v);
      if (n > 0 && static_cast<std::size_t>(n) < out.size() &&
          reloco::bit_cast<std::uint64_t>(std::strtod(out.data(), nullptr)) == bits) {
        break;
      }
    }
  }
  if (n <= 0 || static_cast<std::size_t>(n) >= out.size()) {
    return 0; // out too small for the shortest round-tripping form
  }
  auto len = static_cast<std::size_t>(n);
  bool integral = true;
  for (std::size_t i = 0; i < len; ++i) {
    if (out[i] == '.' || out[i] == 'e') {
      integral = false;
    }
  }
  if (integral && len + 2 < out.size()) { // keep it a float when read back: 1 -> 1.0
    out[len++] = '.';
    out[len++] = '0';
  }
  return len;
}

inline result<std::uint64_t> json_parse_double(string_view text, span<char> scratch) noexcept {
  if (scratch.size() <= text.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  scratch.first(text.size()).copy_from(span<const char>(text));
  scratch[text.size()] = '\0';
  std::uint64_t bits = 0;
  RELOCO_UNSAFE("scratch holds text followed by a NUL (written above), so strtod reads a NUL-terminated string") {
    bits = reloco::bit_cast<std::uint64_t>(std::strtod(scratch.data(), nullptr));
  }
  if ((bits & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL) {
    return reloco::unexpected(error::out_of_range); // overflow to infinity
  }
  return bits;
}

inline constexpr json_float_formatter json_default_float_formatter = &json_format_double;
inline constexpr json_float_parser json_default_float_parser = &json_parse_double;
#else
inline constexpr json_float_formatter json_default_float_formatter = nullptr;
inline constexpr json_float_parser json_default_float_parser = nullptr;
#endif

} // namespace detail

/** @brief Streams JSON text to a `data_sink`. See the file comment. */
class RELOCO_POINTER json_writer {
public:
  /** @brief Compact output with @p indent negative (the default); otherwise one item per line, indented. */
  explicit json_writer(data_sink sink RELOCO_LIFETIMEBOUND, int indent = -1) noexcept
      : sink_(sink), indent_(indent), format_float_(detail::json_default_float_formatter) {}

  RELOCO_API json_writer &null() noexcept RELOCO_LIFETIMEBOUND;
  /** @brief CBOR undefined: written as `null`. */
  json_writer &undefined() noexcept RELOCO_LIFETIMEBOUND { return null(); }
  RELOCO_API json_writer &boolean(bool v) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API json_writer &integer(std::int64_t v) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API json_writer &unsigned_integer(std::uint64_t v) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A float given as `double` bits; needs `RELOCO_ENABLE_FLOAT`. */
  RELOCO_API json_writer &float_bits(std::uint64_t double_bits) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A number given as JSON number text, written as is (`error::invalid_argument` if malformed). */
  RELOCO_API json_writer &number_text(string_view text) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A string, or the key when an object expects one. */
  RELOCO_API json_writer &string(string_view s) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A byte string, as an unpadded base64url string. */
  RELOCO_API json_writer &bytes(span<const std::byte> b) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief An object key (`error::invalid_state` unless an object expects one). */
  RELOCO_API json_writer &key(string_view k) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API json_writer &begin_array() noexcept RELOCO_LIFETIMEBOUND;
  /** @brief The same as `begin_array()`: JSON arrays carry no count. */
  json_writer &begin_array(std::size_t) noexcept RELOCO_LIFETIMEBOUND { return begin_array(); }
  RELOCO_API json_writer &end_array() noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API json_writer &begin_object() noexcept RELOCO_LIFETIMEBOUND;
  /** @brief The same as `begin_object()`: JSON objects carry no count. */
  json_writer &begin_object(std::size_t) noexcept RELOCO_LIFETIMEBOUND { return begin_object(); }
  RELOCO_API json_writer &end_object() noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A CBOR tag: dropped. */
  json_writer &tag(std::uint64_t) noexcept RELOCO_LIFETIMEBOUND { return *this; }
  /** @brief A CBOR simple value: `error::unsupported_operation`. */
  RELOCO_API json_writer &simple(std::uint8_t v) noexcept RELOCO_LIFETIMEBOUND;

#ifdef RELOCO_ENABLE_FLOAT
  json_writer &floating(double v) noexcept RELOCO_LIFETIMEBOUND {
    return float_bits(reloco::bit_cast<std::uint64_t>(v));
  }
  json_writer &value(double v) noexcept RELOCO_LIFETIMEBOUND { return floating(v); }
#endif

  json_writer &value(std::nullptr_t) noexcept RELOCO_LIFETIMEBOUND { return null(); }
  template <typename B, std::enable_if_t<std::is_same_v<B, bool>, int> = 0>
  json_writer &value(B v) noexcept RELOCO_LIFETIMEBOUND {
    return boolean(v);
  }
  template <typename I,
            std::enable_if_t<std::is_integral_v<I> && !std::is_same_v<I, bool> && !std::is_same_v<I, char>, int> = 0>
  json_writer &value(I v) noexcept RELOCO_LIFETIMEBOUND {
    if constexpr (std::is_signed_v<I>) {
      return v < 0 ? integer(v) : unsigned_integer(static_cast<std::uint64_t>(v));
    } else {
      return unsigned_integer(v);
    }
  }
  json_writer &value(string_view s) noexcept RELOCO_LIFETIMEBOUND { return string(s); }
  json_writer &value(span<const std::byte> b) noexcept RELOCO_LIFETIMEBOUND { return bytes(b); }

  /** @brief `w << v` is `w.value(v)`. */
  template <typename T> json_writer &operator<<(const T &v) noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("v is a value, a view or a NUL-terminated string") { return value(v); }
  }

  /** @brief The first error, or `error::invalid_state` unless exactly one complete value was written. */
  [[nodiscard]] result<void> finish() const noexcept {
    if (!status_) {
      return status_;
    }
    if (depth_ != 0 || !root_done_) {
      return reloco::unexpected(error::invalid_state);
    }
    return {};
  }
  /** @brief The first error so far. */
  [[nodiscard]] result<void> status() const noexcept { return status_; }
  /** @brief Containers currently open. */
  [[nodiscard]] constexpr std::size_t depth() const noexcept { return depth_; }

private:
  RELOCO_API void emit(span<const std::byte> bytes) noexcept;
  RELOCO_API void emit_text(string_view text) noexcept;
  RELOCO_API void newline(std::size_t level) noexcept;
  RELOCO_API void item_prefix() noexcept;
  RELOCO_API bool before_value() noexcept;
  RELOCO_API void after_value() noexcept;
  RELOCO_API void quoted(string_view s) noexcept;
  RELOCO_API void open(bool object) noexcept;
  RELOCO_API void close(bool object) noexcept;
  void fail(error e) noexcept {
    if (status_) {
      status_ = reloco::unexpected(e);
    }
  }

  data_sink sink_;
  result<void> status_{};
  std::size_t depth_ = 0;
  detail::data_bit_stack objects_;
  bool first_ = true;
  bool expect_key_ = false;
  bool root_done_ = false;
  int indent_;
  detail::json_float_formatter format_float_;
};

/** @brief Pulls `data_event`s from one JSON text. See the file comment. */
class RELOCO_POINTER json_reader {
public:
  explicit json_reader(string_view text RELOCO_LIFETIMEBOUND) noexcept : text_(text) {}

  /** @brief The next event; `data_kind::end` once the value and any trailing whitespace are read. */
  [[nodiscard]] RELOCO_LT_RETURN(input) RELOCO_API result<data_event> next() noexcept;
  /** @brief Reads through the end of the innermost open array or object (nothing when none is open). */
  [[nodiscard]] RELOCO_API result<void> skip() noexcept;
  /** @brief Characters read so far. */
  [[nodiscard]] constexpr std::size_t consumed() const noexcept { return pos_; }
  /** @brief Arrays and objects currently open. */
  [[nodiscard]] constexpr std::size_t depth() const noexcept { return depth_; }

  /** @brief Copies the string of a `text` event @p e (decoded length `e.value`) into @p out, resolving escapes. */
  [[nodiscard]] static RELOCO_API result<std::size_t> decode_string(const data_event &e, span<char> out) noexcept;

private:
  enum class state : std::uint8_t { value, value_or_end, key, key_or_end, after_value, done };

  /** @brief `next` without the sticky error. */
  RELOCO_LT_RETURN(input) RELOCO_API result<data_event> read() noexcept;
  RELOCO_LT_RETURN(input) RELOCO_API result<data_event> scan_value() noexcept;
  RELOCO_LT_RETURN(input) RELOCO_API result<data_event> scan_string() noexcept;
  RELOCO_LT_RETURN(input) RELOCO_API result<data_event> scan_number() noexcept;
  RELOCO_LT_RETURN(input) RELOCO_API data_event close() noexcept;
  RELOCO_API void skip_whitespace() noexcept;

  string_view text_ RELOCO_LT(input);
  std::size_t pos_ = 0;
  std::size_t depth_ = 0;
  detail::data_bit_stack objects_;
  state state_ = state::value;
  /** @brief Set by the first error, which every later `next` returns. */
  bool failed_ = false;
  error error_ = error::bad_message;
};

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "json_stream.ipp"
#endif

} // namespace reloco
