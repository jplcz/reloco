// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file data_event.hpp
 * @brief The event model and output sinks shared by the streaming CBOR (`cbor.hpp`) and JSON (`json_stream.hpp`)
 * readers and writers and the `json` value (`json.hpp`).
 *
 * - `data_event`: one item a reader returns: a scalar, a string, the start or end of an array or object, or a tag.
 *   CBOR and JSON readers return the same events, so the same code can consume either format; the two writers
 *   take the same calls, so the same code can produce either.
 * - `data_sink`: where a writer sends its bytes, a `function_ref` called with each piece. `buffer_sink` fills a
 *   fixed buffer; `string_sink` appends to a `reloco::string`.
 * - `data_max_depth`: how deeply arrays and objects may nest in every reader and writer (64). The state per level
 *   is one bit (four bytes for the CBOR reader), so readers and writers stay small enough to live on the stack.
 *
 * Floating-point numbers travel as the bits of a `double` (`data_kind::float_bits`), so CBOR floats can be read,
 * stored and written without touching the FPU. Converting to and from `double` and decimal text needs
 * `RELOCO_ENABLE_FLOAT` (see `json_stream.hpp`).
 *
 * @code
 * reloco::array<std::byte, 256> storage{};
 * reloco::buffer_sink sink(storage.as_span());
 * reloco::json_writer w(sink);
 * w.begin_object().key("pid").value(42).key("name").value("init").end_object();
 * if (w.finish())
 *   use(sink.written()); // {"pid":42,"name":"init"}
 * @endcode
 */

#include "error.hpp"
#include "expected.hpp"
#include "function_ref.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief How deeply arrays and objects may nest in the CBOR and JSON readers and writers. */
inline constexpr std::size_t data_max_depth = 64;

/** @brief What a `data_event` holds. */
enum class data_kind : std::uint8_t {
  end,              ///< The document is complete: no more events.
  null,             ///< JSON `null`, CBOR null.
  undefined,        ///< CBOR undefined.
  boolean,          ///< `data_event::boolean`.
  integer,          ///< A negative integer: `as_int64()`.
  unsigned_integer, ///< A non-negative integer: `as_uint64()`.
  float_bits,       ///< A floating-point number, as the bits of a `double`: `value`.
  number_text,      ///< A JSON number that is not an integer of at most 64 bits: its text in `raw`.
  text,             ///< A UTF-8 string (also an object key): `text()`, or `decode_string` when `encoded`.
  bytes,            ///< A CBOR byte string: `bytes()`, or `decode_string` when `encoded`.
  begin_array,      ///< `sized` says whether `value` is the element count (CBOR definite length).
  end_array,
  begin_object, ///< `sized` says whether `value` is the entry count (CBOR definite length).
  end_object,
  tag,    ///< A CBOR tag number in `value`; the tagged item is the next event.
  simple, ///< Another CBOR simple value, in `value`.
};

/** @brief One item returned by a CBOR or JSON reader. Views point into the reader's input. */
struct RELOCO_POINTER data_event {
  data_kind kind = data_kind::end;
  /** @brief The value of a `boolean` event. */
  bool boolean = false;
  /**
   * @brief For `text` and `bytes`: `raw` is not the string itself (JSON escapes, CBOR chunks); use the reader's
   * `decode_string`.
   */
  bool encoded = false;
  /** @brief For `begin_array` and `begin_object`: the element count in `value` is known. */
  bool sized = false;
  /**
   * @brief The payload: the integer (two's complement for `integer`), the `double` bits, the decoded length of a
   * string, a container's count, a tag or simple value.
   */
  std::uint64_t value = 0;
  /** @brief The input bytes of a string (between the quotes, or the CBOR payload) or of a `number_text`. */
  span<const std::byte> raw RELOCO_LT(input);

  [[nodiscard]] constexpr std::int64_t as_int64() const noexcept { return static_cast<std::int64_t>(value); }
  [[nodiscard]] constexpr std::uint64_t as_uint64() const noexcept { return value; }
  /** @brief The text of a `text` event that is not `encoded`, or of a `number_text`. */
  [[nodiscard]] RELOCO_LT_RETURN(input) string_view text() const noexcept {

    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes of UTF-8 text viewed as characters
    RELOCO_UNSAFE("raw holds the event's text bytes; viewing bytes as chars of the same size reads them as written") {
      return string_view(reinterpret_cast<const char *>(raw.data()), raw.size());
    }
  }
  /** @brief The bytes of a `bytes` event that is not `encoded`. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> bytes() const noexcept { return raw; }
};

/** @brief Where a writer sends its output: called with each piece, in order. */
using data_sink = function_ref<result<void>(span<const std::byte>)>;

/** @brief A `data_sink` target that fills a fixed buffer; `error::capacity_exceeded` once it is full. */
class RELOCO_POINTER buffer_sink {
public:
  constexpr explicit buffer_sink(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  [[nodiscard]] result<void> operator()(span<const std::byte> piece) noexcept {
    if (piece.size() > out_.size() - size_) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    out_.subspan(size_, piece.size()).copy_from(piece);
    size_ += piece.size();
    return {};
  }

  /** @brief Bytes written so far. */
  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }
  /** @brief The bytes written so far. */
  [[nodiscard]] span<const std::byte> written() const noexcept { return out_.first(size_); }
  /** @brief The output written so far, as text (for JSON). */
  [[nodiscard]] string_view text() const noexcept {
    data_event e;
    e.raw = written();
    return e.text();
  }

private:
  span<std::byte> out_;
  std::size_t size_ = 0;
};

/** @brief A `data_sink` target that appends to a `reloco::string`. */
class RELOCO_POINTER string_sink {
public:
  explicit string_sink(string &out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  [[nodiscard]] result<void> operator()(span<const std::byte> piece) noexcept {
    data_event e;
    e.raw = piece;
    return out_.try_append(e.text());
  }

private:
  string &out_;
};

namespace detail {

/** @brief A bit per nesting level, for the writers' and readers' container state. */
struct data_bit_stack {
  std::uint64_t bits = 0;
  [[nodiscard]] constexpr bool get(std::size_t level) const noexcept { return ((bits >> level) & 1U) != 0; }
  constexpr void set(std::size_t level, bool on) noexcept {
    bits = on ? (bits | (std::uint64_t{1} << level)) : (bits & ~(std::uint64_t{1} << level));
  }
};
static_assert(data_max_depth <= 64, "data_bit_stack holds one bit per level");

/** @brief Bytes of @p text, for passing text to a `data_sink`. */
[[nodiscard]] inline span<const std::byte> data_text_bytes(string_view text RELOCO_LIFETIMEBOUND) noexcept {
  return text.as_bytes();
}

} // namespace detail

} // namespace reloco
