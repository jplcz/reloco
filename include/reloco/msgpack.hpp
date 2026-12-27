// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file msgpack.hpp
 * @brief Streaming MessagePack: a writer that sends items to a `data_sink`, and a pull reader that returns the same
 * `data_event`s as those of CBOR and JSON. Neither allocates.
 *
 * @code
 * reloco::buffer_sink sink(storage.as_span());
 * reloco::msgpack_writer w(sink);
 * w.begin_object(2).key("id").value(7).key("tags").begin_array(2).value("a").value("b").end_array().end_object();
 * if (!w.finish()) return;
 *
 * reloco::msgpack_reader r(sink.written());
 * for (auto e = r.next(); e && e->kind != reloco::data_kind::end; e = r.next()) { ... }
 *
 * auto n = reloco::write_msgpack(config, storage.as_span());       // your own types: json_serialize.hpp
 * auto ok = reloco::read_msgpack(bytes, config);
 * @endcode
 *
 * - Every call of the writer returns it, so calls chain. The first error sticks, and `finish()` gives it. Numbers take
 *   the shortest form that holds them exactly.
 * - MessagePack says how many items an array or a map has before the first one. The caller must then write exactly that
 *   many: the writer does not count them.
 * - An extension comes as the event `tag`, whose `as_int64()` is its type (-128 to 127), and after it `bytes`. Type -1
 *   is a time: `msgpack_timestamp`.
 * - Reading stops after one item (`data_kind::end`); `consumed()` says where, to go on with the next one.
 *
 * Errors: malformed input, also text that is not UTF-8, is `error::bad_message`; nesting deeper than `data_max_depth`
 * is `error::capacity_exceeded`. A reader error is final. Text for the writer that is not UTF-8 is
 * `error::invalid_argument`; ending the wrong kind of container, or finishing with one open, is
 * `error::invalid_state`.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "cbor.hpp" // for the bits of floats
#include "civil_time.hpp"
#include "data_event.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief Streams MessagePack items to a `data_sink`. See the file comment. */
class RELOCO_POINTER msgpack_writer {
public:
  explicit msgpack_writer(data_sink sink RELOCO_LIFETIMEBOUND) noexcept : sink_(sink) {}

  RELOCO_API msgpack_writer &null() noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API msgpack_writer &boolean(bool v) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API msgpack_writer &integer(std::int64_t v) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API msgpack_writer &unsigned_integer(std::uint64_t v) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A float given as the bits of a `double`: written as a `float` if that is the same number. */
  RELOCO_API msgpack_writer &float_bits(std::uint64_t double_bits) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A text; `error::invalid_argument` unless @p s is valid UTF-8, `message_too_large` from 4 GiB. */
  RELOCO_API msgpack_writer &string(string_view s) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API msgpack_writer &bytes(span<const std::byte> b) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief The key of an entry: the same as `string`. */
  msgpack_writer &key(string_view k) noexcept RELOCO_LIFETIMEBOUND { return string(k); }
  /** @brief An array of exactly @p count items. */
  RELOCO_API msgpack_writer &begin_array(std::size_t count) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API msgpack_writer &end_array() noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A map of exactly @p count entries. */
  RELOCO_API msgpack_writer &begin_object(std::size_t count) noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API msgpack_writer &end_object() noexcept RELOCO_LIFETIMEBOUND;
  /** @brief Bytes with a meaning: 0 to 127 is up to the program, below 0 is MessagePack's. */
  RELOCO_API msgpack_writer &extension(std::int8_t type, span<const std::byte> data) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A time, which is an extension of type -1. */
  RELOCO_API msgpack_writer &timestamp(const civil_time &t) noexcept RELOCO_LIFETIMEBOUND;

#ifdef RELOCO_ENABLE_FLOAT
  msgpack_writer &floating(double v) noexcept RELOCO_LIFETIMEBOUND {
    return float_bits(reloco::bit_cast<std::uint64_t>(v));
  }
  msgpack_writer &value(double v) noexcept RELOCO_LIFETIMEBOUND { return floating(v); }
#endif

  msgpack_writer &value(std::nullptr_t) noexcept RELOCO_LIFETIMEBOUND { return null(); }
  template <typename B, std::enable_if_t<std::is_same_v<B, bool>, int> = 0>
  msgpack_writer &value(B v) noexcept RELOCO_LIFETIMEBOUND {
    return boolean(v);
  }
  template <typename I,
            std::enable_if_t<std::is_integral_v<I> && !std::is_same_v<I, bool> && !std::is_same_v<I, char>, int> = 0>
  msgpack_writer &value(I v) noexcept RELOCO_LIFETIMEBOUND {
    if constexpr (std::is_signed_v<I>) {
      return integer(v);
    } else {
      return unsigned_integer(v);
    }
  }
  msgpack_writer &value(string_view s) noexcept RELOCO_LIFETIMEBOUND { return string(s); }
  msgpack_writer &value(span<const std::byte> b) noexcept RELOCO_LIFETIMEBOUND { return bytes(b); }

  /** @brief `w << v` is `w.value(v)`. */
  template <typename T> msgpack_writer &operator<<(const T &v) noexcept RELOCO_LIFETIMEBOUND { return value(v); }

  /** @brief The first error, or `error::invalid_state` while a container is open. */
  [[nodiscard]] result<void> finish() const noexcept {
    if (!status_) {
      return status_;
    }
    return depth_ != 0 ? result<void>(reloco::unexpected(error::invalid_state)) : result<void>();
  }
  /** @brief The first error so far. */
  [[nodiscard]] result<void> status() const noexcept { return status_; }
  /** @brief Containers currently open. */
  [[nodiscard]] constexpr std::size_t depth() const noexcept { return depth_; }

private:
  RELOCO_API void emit(span<const std::byte> bytes) noexcept;
  /** @brief @p code and the lowest @p size bytes of @p v. */
  RELOCO_API void head(unsigned code, std::uint64_t v, std::size_t size) noexcept;
  /** @brief A length in 1, 2 or 4 bytes, after @p code, @p code + 1 or @p code + 2. */
  RELOCO_API void length(unsigned code, std::size_t n) noexcept;
  RELOCO_API void open(bool object, std::size_t count) noexcept;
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
};

/** @brief Pulls `data_event`s from one MessagePack item. See the file comment. */
class RELOCO_POINTER msgpack_reader {
public:
  explicit msgpack_reader(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : in_(in) {}

  /** @brief The next event; `data_kind::end` once the item is complete. */
  [[nodiscard]] RELOCO_LT_RETURN(input) RELOCO_API result<data_event> next() noexcept;
  /** @brief Reads through the end of the innermost open array or map (nothing when none is open). */
  [[nodiscard]] RELOCO_API result<void> skip() noexcept;
  /** @brief Input bytes read so far: after `end`, the size of the item. */
  [[nodiscard]] constexpr std::size_t consumed() const noexcept { return pos_; }
  /** @brief Arrays and maps currently open. */
  [[nodiscard]] constexpr std::size_t depth() const noexcept { return depth_; }

  /** @brief Copies the string of a `text` or `bytes` event into @p out. Its `raw` is the same, without a copy. */
  [[nodiscard]] static RELOCO_API result<std::size_t> decode_string(const data_event &e, span<std::byte> out) noexcept;

private:
  RELOCO_LT_RETURN(input) RELOCO_API result<data_event> read() noexcept;
  [[nodiscard]] RELOCO_API result<std::uint64_t> number(std::size_t size) noexcept;
  RELOCO_LT_RETURN(input) RELOCO_API result<data_event> string(data_kind kind, std::uint64_t size) noexcept;
  RELOCO_LT_RETURN(input) RELOCO_API result<data_event> container(bool object, std::uint64_t count) noexcept;
  RELOCO_LT_RETURN(input) RELOCO_API result<data_event> extension(std::uint64_t size) noexcept;
  void count_item() noexcept {
    if (depth_ != 0) {
      --count_[depth_ - 1];
    } else {
      done_ = true;
    }
  }

  span<const std::byte> in_ RELOCO_LT(input);
  std::size_t pos_ = 0;
  std::size_t depth_ = 0;
  std::size_t extension_ = 0; ///< The size of what is to come after `tag`.
  bool tagged_ = false;
  bool done_ = false;
  /** @brief Set by the first error, which every later `next` returns. */
  bool failed_ = false;
  error error_ = error::bad_message;
  detail::data_bit_stack objects_;
  array<std::uint32_t, data_max_depth> count_{}; ///< Per level: items left.
};

/** @brief The time in @p data, the bytes of an extension of type -1. `bad_message` if it is none, `out_of_range`
 * outside of the years 0 to 9999. */
[[nodiscard]] RELOCO_API result<civil_time> msgpack_timestamp(span<const std::byte> data) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "msgpack.ipp"
#endif

} // namespace reloco
