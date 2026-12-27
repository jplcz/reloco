// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cbor.hpp
 * @brief Streaming CBOR (RFC 8949): a writer that sends items to a `data_sink` and a pull reader that returns
 * `data_event`s, neither allocating. For a whole document as a value, see `json.hpp` (`json::from_cbor`,
 * `json::to_cbor`).
 *
 * - `cbor_writer`: stream style. Every call returns the writer, so calls chain (`w.begin_array().value(1)...`) or
 *   use `<<`. The first error sticks: later calls do nothing, and `finish()` reports it, or an unclosed container.
 *   Integers use their shortest form and floats the shortest width that holds the value exactly (preferred
 *   serialization, RFC 8949 section 4.2.2), so a `double` that is exactly a half or a single takes 3 or 5 bytes.
 *   Arrays and maps are definite when given a count (the caller must then write exactly that many items, or
 *   key/value pairs) and indefinite otherwise. Several top-level items make a CBOR sequence (RFC 8742).
 * - `cbor_reader`: `next()` returns one event at a time and checks well-formedness as it goes: truncation, reserved
 *   encodings, invalid UTF-8 in text, a break where none may be, counts that cannot fit the input. End events are
 *   produced for definite containers too, so a CBOR document gives the same events as the JSON reader. A tag comes
 *   as its own event before the item it tags. Indefinite-length strings come as one `encoded` event; copy them out
 *   with `decode_string`. Reading stops after one top-level item (`data_kind::end`); `consumed()` says where, for
 *   reading a sequence. Negative integers below `INT64_MIN` are `error::out_of_range`.
 *
 * Errors: malformed input is `error::bad_message`; nesting deeper than `data_max_depth` is
 * `error::capacity_exceeded`; invalid UTF-8 given to the writer is `error::invalid_argument`; ending the wrong kind
 * of container, or finishing with one open, is `error::invalid_state`. A reader error is final.
 *
 * Floats are carried as `double` bits, so all of this works without an FPU. `floating(double)` and `value(double)`
 * exist only with `RELOCO_ENABLE_FLOAT`.
 *
 * @code
 * reloco::array<std::byte, 64> storage{};
 * reloco::buffer_sink sink(storage.as_span());
 * reloco::cbor_writer w(sink);
 * w.begin_object(2).key("id").value(7).key("tags").begin_array().value("a").value("b").end_array().end_object();
 * if (!w.finish())
 *   return;
 *
 * reloco::cbor_reader r(sink.written());
 * for (auto e = r.next(); e && e->kind != reloco::data_kind::end; e = r.next()) {
 *   // begin_object (sized, 2), text "id", unsigned_integer 7, text "tags", begin_array, text "a", ...
 * }
 * @endcode
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "data_event.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

namespace detail {

/** @brief The `double` bits of an IEEE 754 half-precision value, exactly. */
[[nodiscard]] constexpr std::uint64_t cbor_half_to_double(std::uint16_t h) noexcept {
  const std::uint64_t sign = std::uint64_t{static_cast<std::uint64_t>(h) >> 15U} << 63U;
  const unsigned exp = (static_cast<unsigned>(h) >> 10U) & 0x1FU;
  std::uint64_t mant = static_cast<std::uint64_t>(h) & 0x3FFU;
  if (exp == 0x1FU) {
    return sign | 0x7FF0000000000000ULL | (mant << 42U);
  }
  if (exp == 0) {
    if (mant == 0) {
      return sign;
    }
    int e = -14;
    while ((mant & 0x400U) == 0) {
      mant <<= 1U;
      --e;
    }
    return sign | (static_cast<std::uint64_t>(e + 1023) << 52U) | ((mant & 0x3FFU) << 42U);
  }
  return sign | (static_cast<std::uint64_t>(exp - 15 + 1023) << 52U) | (mant << 42U);
}

/** @brief The `double` bits of an IEEE 754 single-precision value, exactly. */
[[nodiscard]] constexpr std::uint64_t cbor_single_to_double(std::uint32_t s) noexcept {
  const std::uint64_t sign = std::uint64_t{s >> 31U} << 63U;
  const unsigned exp = (s >> 23U) & 0xFFU;
  std::uint64_t mant = s & 0x7FFFFFU;
  if (exp == 0xFFU) {
    return sign | 0x7FF0000000000000ULL | (mant << 29U);
  }
  if (exp == 0) {
    if (mant == 0) {
      return sign;
    }
    int e = -126;
    while ((mant & 0x800000U) == 0) {
      mant <<= 1U;
      --e;
    }
    return sign | (static_cast<std::uint64_t>(e + 1023) << 52U) | ((mant & 0x7FFFFFU) << 29U);
  }
  return sign | (static_cast<std::uint64_t>(exp - 127 + 1023) << 52U) | (mant << 29U);
}

/** @brief A float in its shortest exact CBOR width: 2, 4 or 8 bytes, and the bits at that width. */
struct cbor_float_encoding {
  unsigned width;
  std::uint64_t bits;
};

/** @brief The shortest of half, single and double that holds the `double` with bits @p d exactly. */
[[nodiscard]] constexpr cbor_float_encoding cbor_shortest_float(std::uint64_t d) noexcept {
  const std::uint64_t sign = d >> 63U;
  const auto exp = static_cast<int>((d >> 52U) & 0x7FFU);
  const std::uint64_t mant = d & ((std::uint64_t{1} << 52U) - 1);
  const std::uint64_t low42 = (std::uint64_t{1} << 42U) - 1;
  const std::uint64_t low29 = (std::uint64_t{1} << 29U) - 1;
  if (exp == 0x7FF) { // infinity or NaN: keep the payload if it survives
    if ((mant & low42) == 0) {
      return {2, (sign << 15U) | 0x7C00U | (mant >> 42U)};
    }
    if ((mant & low29) == 0) {
      return {4, (sign << 31U) | 0x7F800000U | (mant >> 29U)};
    }
    return {8, d};
  }
  if (exp == 0) {
    return mant == 0 ? cbor_float_encoding{2, sign << 15U} : cbor_float_encoding{8, d}; // double subnormals
  }
  const int e = exp - 1023;
  const std::uint64_t sig = (std::uint64_t{1} << 52U) | mant;
  if (e >= -14 && e <= 15 && (mant & low42) == 0) {
    return {2, (sign << 15U) | (static_cast<std::uint64_t>(e + 15) << 10U) | (mant >> 42U)};
  }
  if (e >= -24 && e < -14) {
    const auto shift = static_cast<unsigned>(42 - 14 - e);
    if ((sig & ((std::uint64_t{1} << shift) - 1)) == 0) {
      return {2, (sign << 15U) | (sig >> shift)};
    }
  }
  if (e >= -126 && e <= 127 && (mant & low29) == 0) {
    return {4, (sign << 31U) | (static_cast<std::uint64_t>(e + 127) << 23U) | (mant >> 29U)};
  }
  if (e >= -149 && e < -126) {
    const auto shift = static_cast<unsigned>(29 - 126 - e);
    if ((sig & ((std::uint64_t{1} << shift) - 1)) == 0) {
      return {4, (sign << 31U) | (sig >> shift)};
    }
  }
  return {8, d};
}

} // namespace detail

/** @brief Streams CBOR items to a `data_sink`. See the file comment. */
class RELOCO_POINTER cbor_writer {
public:
  explicit cbor_writer(data_sink sink RELOCO_LIFETIMEBOUND) noexcept : sink_(sink) {}

  RELOCO_API cbor_writer &null() noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API cbor_writer &undefined() noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API cbor_writer &boolean(bool v) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API cbor_writer &integer(std::int64_t v) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API cbor_writer &unsigned_integer(std::uint64_t v) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A float given as the bits of a `double`, written at the shortest exact width. */
  RELOCO_API cbor_writer &float_bits(std::uint64_t double_bits) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A text string; `error::invalid_argument` unless @p s is valid UTF-8. */
  RELOCO_API cbor_writer &string(string_view s) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API cbor_writer &bytes(span<const std::byte> b) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief An object key: the same as `string`. */
  cbor_writer &key(string_view k) noexcept RELOCO_LIFETIMEBOUND { return string(k); }
  /** @brief An indefinite-length array, closed by `end_array`. */
  RELOCO_API cbor_writer &begin_array() noexcept RELOCO_LIFETIMEBOUND;
  /** @brief An array of exactly @p count items. */
  RELOCO_API cbor_writer &begin_array(std::size_t count) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API cbor_writer &end_array() noexcept RELOCO_LIFETIMEBOUND;
  /** @brief An indefinite-length map, closed by `end_object`. */
  RELOCO_API cbor_writer &begin_object() noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A map of exactly @p count key/value pairs. */
  RELOCO_API cbor_writer &begin_object(std::size_t count) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API cbor_writer &end_object() noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A tag for the item written next. */
  RELOCO_API cbor_writer &tag(std::uint64_t number) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A simple value: 0-19 or 32-255 (`error::invalid_argument` otherwise). */
  RELOCO_API cbor_writer &simple(std::uint8_t v) noexcept RELOCO_LIFETIMEBOUND;

#ifdef RELOCO_ENABLE_FLOAT
  cbor_writer &floating(double v) noexcept RELOCO_LIFETIMEBOUND {
    return float_bits(reloco::bit_cast<std::uint64_t>(v));
  }
  cbor_writer &value(double v) noexcept RELOCO_LIFETIMEBOUND { return floating(v); }
#endif

  cbor_writer &value(std::nullptr_t) noexcept RELOCO_LIFETIMEBOUND { return null(); }
  template <typename B, std::enable_if_t<std::is_same_v<B, bool>, int> = 0>
  cbor_writer &value(B v) noexcept RELOCO_LIFETIMEBOUND {
    return boolean(v);
  }
  template <typename I,
            std::enable_if_t<std::is_integral_v<I> && !std::is_same_v<I, bool> && !std::is_same_v<I, char>, int> = 0>
  cbor_writer &value(I v) noexcept RELOCO_LIFETIMEBOUND {
    if constexpr (std::is_signed_v<I>) {
      return v < 0 ? integer(v) : unsigned_integer(static_cast<std::uint64_t>(v));
    } else {
      return unsigned_integer(v);
    }
  }
  cbor_writer &value(string_view s) noexcept RELOCO_LIFETIMEBOUND { return string(s); }
  cbor_writer &value(span<const std::byte> b) noexcept RELOCO_LIFETIMEBOUND { return bytes(b); }

  /** @brief `w << v` is `w.value(v)`. */
  template <typename T> cbor_writer &operator<<(const T &v) noexcept RELOCO_LIFETIMEBOUND { return value(v); }

  /** @brief The first error, or `error::invalid_state` while a container is open. */
  [[nodiscard]] result<void> finish() const noexcept {
    if (!status_) {
      return status_;
    }
    if (depth_ != 0) {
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
  RELOCO_API void head(unsigned major, std::uint64_t arg) noexcept;
  RELOCO_API void open(bool object, bool indefinite) noexcept;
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
  detail::data_bit_stack indefinite_;
};

/** @brief Pulls `data_event`s from one CBOR item. See the file comment. */
class RELOCO_POINTER cbor_reader {
public:
  explicit cbor_reader(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : in_(in) {}

  /** @brief The next event; `data_kind::end` once the top-level item is complete. */
  [[nodiscard]] RELOCO_LT_RETURN(input) RELOCO_API result<data_event> next() noexcept;
  /** @brief Reads through the end of the innermost open array or object (nothing when none is open). */
  [[nodiscard]] RELOCO_API result<void> skip() noexcept;
  /** @brief Input bytes read so far: after `end`, the size of the item. */
  [[nodiscard]] constexpr std::size_t consumed() const noexcept { return pos_; }
  /** @brief Arrays and maps currently open. */
  [[nodiscard]] constexpr std::size_t depth() const noexcept { return depth_; }

  /**
   * @brief Copies the string of a `text` or `bytes` event @p e (whose decoded length is `e.value`) into @p out,
   * joining the chunks of an indefinite-length string.
   */
  [[nodiscard]] static RELOCO_API result<std::size_t> decode_string(const data_event &e, span<std::byte> out) noexcept;

private:
  /** @brief `next` without the sticky error. */
  RELOCO_LT_RETURN(input) RELOCO_API result<data_event> read() noexcept;
  RELOCO_LT_RETURN(input) RELOCO_API data_event close() noexcept;
  RELOCO_API void count_item() noexcept;

  span<const std::byte> in_ RELOCO_LT(input);
  std::size_t pos_ = 0;
  std::size_t depth_ = 0;
  bool done_ = false;
  bool tagged_ = false;
  /** @brief Set by the first error, which every later `next` returns. */
  bool failed_ = false;
  error error_ = error::bad_message;
  detail::data_bit_stack objects_;
  detail::data_bit_stack indefinite_;
  /** @brief Per level: items left (definite) or items read (indefinite, for the key/value parity). */
  array<std::uint32_t, data_max_depth> count_{};
};

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "cbor.ipp"
#endif

} // namespace reloco
