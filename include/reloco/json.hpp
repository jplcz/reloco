// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file json.hpp
 * @brief `json`: a JSON/CBOR document as a value, in the style of nlohmann::json but fallible and allocator-aware:
 * parse JSON text or CBOR into it, inspect and change it, and write it back out as either.
 *
 * - **Types**: null, boolean, signed and unsigned 64-bit integers, float, string, binary (CBOR byte strings),
 *   array and object. Objects keep insertion order; a lookup finds the last entry with that key, as a parsed
 *   document with a repeated key would have it. Lookups by key and by index walk the entries (linear time):
 *   this is a document model for configuration, messages and boot data, not an index.
 * - **Building**: `json(42)`, `json(true)`, `json(nullptr)`, `json::object()`, `json::array()` never allocate;
 *   `json::try_string`, `try_set`, `try_push_back` allocate and return `result`. Setting a key on a null value
 *   makes it an object, pushing onto a null value makes it an array.
 * - **Reading**: `get<T>()` returns `result<T>` (`error::invalid_argument` for the wrong type,
 *   `error::out_of_range` for an integer that does not fit `T`). `j["a"]["b"]` on a const value is a `json_cref`
 *   view that carries a missing key or index along, so `j["a"]["b"].get<int>()` is `error::not_found` instead of
 *   undefined behaviour; `value(key, fallback)` reads with a default. `try_at` gives a mutable reference.
 * - **Converting**: `parse(text)`, `from_cbor(bytes)`, `dump(indent)`, `to_cbor()`, or `write(writer)` to stream
 *   into a `json_writer` or `cbor_writer`. CBOR maps need text keys; CBOR tags are an error unless
 *   `json_cbor_tags::ignore`; CBOR undefined reads as null. Integers below `INT64_MIN` are `error::out_of_range`.
 *   Binary values are written to JSON as base64url strings.
 * - **Classes**: `json_serialize.hpp` (included here) converts described types, as nlohmann's `to_json`/
 *   `from_json` do: `json::try_from(v)`, `j.get<T>()`, `j.get_to(v)`, and streaming without a `json` in between.
 * - **Floats** are stored as `double` bits. JSON numbers that are not 64-bit integers, `json(double)` and
 *   `get<double>()` need `RELOCO_ENABLE_FLOAT` (see `json_stream.hpp`); without it parsing such a number is
 *   `error::unsupported_operation`, while CBOR floats are still read, kept and written exactly.
 *
 * Nothing recurses: destroying, cloning, comparing, parsing and writing a value walk it with parent links, so
 * nesting depth costs no stack. Readers and writers limit nesting to `data_max_depth` (64) levels.
 * Equality compares objects entry by entry in order, integers by value across signedness, and floats by IEEE 754
 * rules (`-0 == 0`, NaN is unequal to everything).
 *
 * @code
 * auto doc = reloco::json::parse(R"({"name":"eth0","mtu":1500,"addrs":["10.0.0.1"]})");
 * if (!doc)
 *   return;
 * const reloco::json &cfg = *doc;
 * auto mtu = cfg["mtu"].get<std::uint32_t>();      // 1500
 * auto first = cfg["addrs"][0].get<reloco::string_view>(); // "10.0.0.1"
 * bool up = cfg.value("up", false);                 // missing: the fallback
 *
 * reloco::json reply = reloco::json::object();
 * if (!reply.try_set("ok", true) || !reply.try_set("iface", "eth0"))
 *   return;
 * auto text = reply.dump();   // result<reloco::string>: {"ok":true,"iface":"eth0"}
 * auto cbor = reply.to_cbor(); // result<reloco::vector<std::byte>>
 * @endcode
 */

#include "allocator.hpp"
#include "cbor.hpp"
#include "data_event.hpp"
#include "default_allocator.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "json_stream.hpp"
#include "msgpack.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <new>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief The type of a `json` value. */
enum class json_type : std::uint8_t {
  null,
  boolean,
  number_integer,  ///< `std::int64_t`
  number_unsigned, ///< `std::uint64_t`
  number_float,    ///< `double`, stored as its bits
  text,            ///< a string (`is_string()`)
  binary,          ///< CBOR byte string
  array,
  object,
};

/** @brief What `json::from_cbor` does with CBOR tags. */
enum class json_cbor_tags : std::uint8_t {
  error,  ///< `error::unsupported_operation`.
  ignore, ///< Drop the tag, keep the tagged item.
};

class json;
class json_cref;
class data_path;

namespace detail {
struct json_node;
struct json_block;
template <bool Const> class json_iterator;
template <bool Const> class json_item_range;
struct json_access;
struct json_impl;
} // namespace detail

/** @brief A JSON/CBOR document value. See the file comment. */
class RELOCO_OWNER json {
public:
  using iterator = detail::json_iterator<false>;
  using const_iterator = detail::json_iterator<true>;

  /** @brief Null, using the default allocator for what is added to it later (see `json(allocator_ref)`). */
  json() noexcept : json(default_allocator()) {}
  /** @brief Null, with @p alloc for what is added to it later. */
  explicit json(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : alloc_(alloc) {}
  /**
   * @brief Null, with no allocator. Null, booleans and numbers need no memory, so they carry no allocator and never
   * touch `default_allocator()`: stored into a value (`try_set`, `try_push_back`, assignment), they take its
   * allocator. Adding entries to one directly is `error::unsupported_operation`.
   */
  json(std::nullptr_t) noexcept {}
  template <typename B, std::enable_if_t<std::is_same_v<B, bool>, int> = 0>
  json(B v) noexcept : type_(json_type::boolean), word_(v ? 1 : 0) {}
  template <typename I,
            std::enable_if_t<std::is_integral_v<I> && !std::is_same_v<I, bool> && !std::is_same_v<I, char>, int> = 0>
  json(I v) noexcept
      : type_(std::is_signed_v<I> ? json_type::number_integer : json_type::number_unsigned),
        word_(static_cast<std::uint64_t>(v)) {}
#ifdef RELOCO_ENABLE_FLOAT
  json(double v) noexcept : type_(json_type::number_float), word_(reloco::bit_cast<std::uint64_t>(v)) {}
#endif

  /** @brief A float given as the bits of a `double`. */
  [[nodiscard]] static json from_float_bits(std::uint64_t bits) noexcept {
    json j;
    j.type_ = json_type::number_float;
    j.word_ = bits;
    return j;
  }
  /** @brief An empty object; entries added later use @p alloc. */
  [[nodiscard]] static json object(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    json j(alloc);
    j.type_ = json_type::object;
    return j;
  }
  /** @brief An empty array; elements added later use @p alloc. */
  [[nodiscard]] static json array(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    json j(alloc);
    j.type_ = json_type::array;
    return j;
  }
  /** @brief A string (a copy of @p s, which must be valid UTF-8: `error::invalid_argument` otherwise). */
  [[nodiscard]] static RELOCO_API result<json>
  try_string(string_view s, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept;
  /** @brief A binary value (a copy of @p b). */
  [[nodiscard]] static RELOCO_API result<json>
  try_binary(span<const std::byte> b, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept;

  json(json &&other) noexcept { take(other); }
  /**
   * @brief Takes @p other's value. A value that owns no memory (null, a boolean, a number, an empty container)
   * keeps this value's allocator, so assigning into an entry keeps the document's allocator. A string or a non-empty
   * container brings its own allocator (its memory came from there); `try_set` and `try_push_back` copy it into
   * the document's allocator instead.
   */
  json &operator=(json &&other) noexcept {
    if (this != &other) {
      json tmp(std::move(other)); // other may be inside this value
      const allocator_ref mine = alloc_;
      release();
      take(tmp);
      if (mine && !owns_memory()) {
        alloc_ = mine;
      }
    }
    return *this;
  }
  json(const json &) = delete;
  json &operator=(const json &) = delete;
  /** @brief Swaps two values whole, allocators included. Neither may be inside the other. */
  friend void swap(json &a, json &b) noexcept {
    json t(a.alloc_);
    t.take(a);
    a.take(b);
    b.take(t);
  }
  ~json() noexcept { release(); }

  /** @brief A deep copy using @p alloc. */
  [[nodiscard]] RELOCO_API result<json> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept;
  /** @brief A deep copy using this value's allocator. */
  [[nodiscard]] result<json> try_clone() const noexcept { return try_clone(alloc_); }

  // ---- type ----------------------------------------------------------------------------------------------------

  [[nodiscard]] constexpr json_type type() const noexcept { return type_; }
  /** @brief "null", "boolean", "number", "string", "binary", "array" or "object". */
  [[nodiscard]] RELOCO_API string_view type_name() const noexcept;
  [[nodiscard]] constexpr bool is_null() const noexcept { return type_ == json_type::null; }
  [[nodiscard]] constexpr bool is_boolean() const noexcept { return type_ == json_type::boolean; }
  [[nodiscard]] constexpr bool is_number() const noexcept { return is_number_integer() || is_number_float(); }
  /** @brief Signed or unsigned integer. */
  [[nodiscard]] constexpr bool is_number_integer() const noexcept {
    return type_ == json_type::number_integer || type_ == json_type::number_unsigned;
  }
  [[nodiscard]] constexpr bool is_number_unsigned() const noexcept { return type_ == json_type::number_unsigned; }
  [[nodiscard]] constexpr bool is_number_float() const noexcept { return type_ == json_type::number_float; }
  [[nodiscard]] constexpr bool is_string() const noexcept { return type_ == json_type::text; }
  [[nodiscard]] constexpr bool is_binary() const noexcept { return type_ == json_type::binary; }
  [[nodiscard]] constexpr bool is_array() const noexcept { return type_ == json_type::array; }
  [[nodiscard]] constexpr bool is_object() const noexcept { return type_ == json_type::object; }
  [[nodiscard]] constexpr bool is_structured() const noexcept { return is_array() || is_object(); }
  [[nodiscard]] constexpr bool is_primitive() const noexcept { return !is_structured(); }

  /** @brief Entries of an object or array; 0 for null; 1 for anything else (as in nlohmann::json). */
  [[nodiscard]] RELOCO_API std::size_t size() const noexcept;
  [[nodiscard]] bool empty() const noexcept { return size() == 0; }
  [[nodiscard]] allocator_ref get_allocator() const noexcept { return alloc_; }

  // ---- reading -------------------------------------------------------------------------------------------------

  /**
   * @brief The value as @p T: `bool`, an integer type (range-checked), `string_view`, `span<const std::byte>`
   * (binary), or with `RELOCO_ENABLE_FLOAT` `double` (from any number).
   */
  template <typename T> [[nodiscard]] result<T> get() const & noexcept RELOCO_LIFETIMEBOUND;
  template <typename T> result<T> get() const && = delete;
  /**
   * @brief `get<T>()` for a type `json_serialize.hpp` converts, with @p alloc for everything the result allocates
   * (its strings, containers, ...). The result belongs to the caller, so it need not use this value's allocator;
   * `get<T>()` uses this value's allocator, so a result that must outlive the document should name its own.
   */
  template <typename T> [[nodiscard]] result<T> get(allocator_ref alloc) const & noexcept;
  /** @brief `get<T>()`, recording in @p where the JSON Pointer of a failure inside the value. */
  template <typename T> [[nodiscard]] result<T> get(data_path &where) const & noexcept { return get<T>(where, alloc_); }
  template <typename T> [[nodiscard]] result<T> get(data_path &where, allocator_ref alloc) const & noexcept;
  /**
   * @brief Reads the value into @p out, a type `json_serialize.hpp` can convert, filling it in place (like
   * nlohmann's `get_to`). Everything the read allocates comes from @p alloc, or without it from this value's
   * allocator: strings and containers it refills move to it, and new elements are made with it.
   */
  template <typename T> [[nodiscard]] result<void> get_to(T &out) const & noexcept { return get_to(out, alloc_); }
  template <typename T> [[nodiscard]] result<void> get_to(T &out, allocator_ref alloc) const & noexcept;
  template <typename T> [[nodiscard]] result<void> get_to(T &out, data_path &where) const & noexcept {
    return get_to(out, where, alloc_);
  }
  template <typename T>
  [[nodiscard]] result<void> get_to(T &out, data_path &where, allocator_ref alloc) const & noexcept;
  /** @brief The value of @p v, a type `json_serialize.hpp` can convert (described, hooked or built in). */
  template <typename T>
  [[nodiscard]] static result<json> try_from(const T &v,
                                             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept;
  /** @brief The `double` bits of a float. */
  [[nodiscard]] result<std::uint64_t> float_bits() const noexcept {
    if (type_ != json_type::number_float) {
      return reloco::unexpected(error::invalid_argument);
    }
    return word_;
  }

  /** @brief The entry @p key of an object, as a view (missing when absent or not an object). */
  [[nodiscard]] json_cref operator[](string_view key) const & noexcept RELOCO_LIFETIMEBOUND;
  /** @brief Element @p index of an array, as a view (missing when out of range or not an array). */
  [[nodiscard]] json_cref operator[](std::size_t index) const & noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] json_cref operator[](int index) const & noexcept RELOCO_LIFETIMEBOUND;
  json_cref operator[](string_view) const && = delete;
  json_cref operator[](std::size_t) const && = delete;
  json_cref operator[](int) const && = delete;

  /** @brief The entry @p key, or @p fallback when it is absent or not a @p T. */
  template <typename T, std::enable_if_t<!std::is_convertible_v<T, string_view>, int> = 0>
  [[nodiscard]] T value(string_view key, T fallback) const noexcept;
  [[nodiscard]] string_view value(string_view key,
                                  string_view fallback RELOCO_LIFETIMEBOUND) const & noexcept RELOCO_LIFETIMEBOUND;

  [[nodiscard]] RELOCO_API bool contains(string_view key) const noexcept;
  /** @brief The entry @p key (`error::not_found`; `error::invalid_argument` if not an object). */
  [[nodiscard]] RELOCO_API result<json &> try_at(string_view key) & noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] RELOCO_API result<const json &>
  try_at(string_view key) const & noexcept RELOCO_LIFETIMEBOUND;
  /** @brief Element @p index (`error::out_of_bounds`; `error::invalid_argument` if not an array). */
  [[nodiscard]] RELOCO_API result<json &>
  try_at(std::size_t index) & noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] RELOCO_API result<const json &>
  try_at(std::size_t index) const & noexcept RELOCO_LIFETIMEBOUND;

  // ---- changing ------------------------------------------------------------------------------------------------

  /**
   * @brief Sets @p key to @p v, replacing an existing entry; a null value becomes an object first
   * (`error::invalid_argument` for any other non-object).
   */
  [[nodiscard]] RELOCO_API result<json &> try_set(string_view key,
                                                                        json v) & noexcept RELOCO_LIFETIMEBOUND;
  /** @brief Sets @p key to a copy of the string @p s. */
  [[nodiscard]] RELOCO_API result<json &> try_set(string_view key,
                                                                        string_view s) & noexcept RELOCO_LIFETIMEBOUND;
  /** @brief Sets @p key to null (which takes this value's allocator). */
  result<json &> try_set(string_view key, std::nullptr_t) & noexcept RELOCO_LIFETIMEBOUND {
    return try_set(key, json(nullptr));
  }
  /** @brief `try_set(key, json(v))` for a value that needs no allocation. */
  template <typename T,
            std::enable_if_t<std::is_constructible_v<json, T> && !std::is_convertible_v<T, string_view>, int> = 0>
  result<json &> try_set(string_view key, T v) & noexcept RELOCO_LIFETIMEBOUND {
    return try_set(key, json(v));
  }
  /** @brief Sets @p key to `try_from(v)`, for a type `json_serialize.hpp` can convert. */
  template <typename T, std::enable_if_t<!std::is_constructible_v<json, const T &> &&
                                             !std::is_convertible_v<const T &, string_view> && !std::is_same_v<T, json>,
                                         int> = 0>
  result<json &> try_set(string_view key, const T &v) & noexcept RELOCO_LIFETIMEBOUND {
    auto j = try_from(v, alloc_);
    if (!j) {
      return reloco::unexpected(j.error());
    }
    return try_set(key, std::move(*j));
  }
  /**
   * @brief Adds the entry @p key without looking for an existing one (an object then holds the key twice, and
   * lookups find the newer entry); a null value becomes an object first. Faster than `try_set` for building.
   */
  [[nodiscard]] RELOCO_API result<json &> try_append(string_view key,
                                                                           json v) & noexcept RELOCO_LIFETIMEBOUND;
  /** @brief Appends @p v; a null value becomes an array first (`error::invalid_argument` for a non-array). */
  [[nodiscard]] RELOCO_API result<json &> try_push_back(json v) & noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] RELOCO_API result<json &>
  try_push_back(string_view s) & noexcept RELOCO_LIFETIMEBOUND;
  result<json &> try_push_back(std::nullptr_t) & noexcept RELOCO_LIFETIMEBOUND {
    return try_push_back(json(nullptr));
  }
  template <typename T,
            std::enable_if_t<std::is_constructible_v<json, T> && !std::is_convertible_v<T, string_view>, int> = 0>
  result<json &> try_push_back(T v) & noexcept RELOCO_LIFETIMEBOUND {
    return try_push_back(json(v));
  }
  /** @brief Appends `try_from(v)`, for a type `json_serialize.hpp` can convert. */
  template <typename T, std::enable_if_t<!std::is_constructible_v<json, const T &> &&
                                             !std::is_convertible_v<const T &, string_view> && !std::is_same_v<T, json>,
                                         int> = 0>
  result<json &> try_push_back(const T &v) & noexcept RELOCO_LIFETIMEBOUND {
    auto j = try_from(v, alloc_);
    if (!j) {
      return reloco::unexpected(j.error());
    }
    return try_push_back(std::move(*j));
  }
  /** @brief Puts @p v before element @p index of an array, or at its end if that is `size()`; more is `out_of_bounds`.
   */
  [[nodiscard]] RELOCO_API result<json &> try_insert(std::size_t index, json v) & noexcept RELOCO_LIFETIMEBOUND;
  /** @brief Removes the entry @p key (the last one, if repeated); false when absent. */
  RELOCO_API bool erase(string_view key) noexcept;
  /** @brief Removes element @p index of an array; false when out of range. */
  RELOCO_API bool erase(std::size_t index) noexcept;
  /** @brief Empties an object, array, string or binary value, or zeroes a number or boolean (keeping the type). */
  RELOCO_API void clear() noexcept;

  // ---- iteration -----------------------------------------------------------------------------------------------

  /** @brief The values of an array or object, in order (an empty range for anything else); `key()` on objects. */
  [[nodiscard]] iterator begin() & noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] iterator end() & noexcept;
  [[nodiscard]] const_iterator begin() const & noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] const_iterator end() const & noexcept;
  /** @brief Entries with `key()` and `value()`, for `for (auto e : j.items())`. */
  [[nodiscard]] detail::json_item_range<false> items() & noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] detail::json_item_range<true> items() const & noexcept RELOCO_LIFETIMEBOUND;

  // ---- conversion ----------------------------------------------------------------------------------------------

  /** @brief Parses JSON text (see `json_reader` for the rules). */
  [[nodiscard]] static result<json> parse(string_view text,
                                          allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    return parse_with(text, alloc, detail::json_default_float_parser);
  }
  /** @brief Reads one CBOR item; trailing bytes are `error::bad_message`. */
  [[nodiscard]] static RELOCO_API result<json> from_cbor(span<const std::byte> bytes,
                                                         allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator(),
                                                         json_cbor_tags tags = json_cbor_tags::error) noexcept;

  /** @brief Streams the value into @p w (which can carry more around it), returning `w.status()`. */
  RELOCO_API result<void> write(json_writer &w) const noexcept;
  RELOCO_API result<void> write(cbor_writer &w) const noexcept;
  RELOCO_API result<void> write(msgpack_writer &w) const noexcept;

  /** @brief JSON text, compact or with @p indent spaces per level, using this value's allocator. */
  [[nodiscard]] result<string> dump(int indent = -1) const noexcept { return dump(alloc_, indent); }
  /** @brief JSON text in a string using @p out_alloc. */
  [[nodiscard]] result<string> dump(allocator_ref out_alloc RELOCO_LIFETIMEBOUND, int indent = -1) const noexcept {
    auto out = string::try_allocate(out_alloc);
    if (!out) {
      return out;
    }
    string_sink sink(*out);
    json_writer w(sink, indent);
    if (auto r = write(w); !r) {
      return reloco::unexpected(r.error());
    }
    if (auto r = w.finish(); !r) {
      return reloco::unexpected(r.error());
    }
    return out;
  }
  /** @brief JSON text into @p out; returns its length. */
  [[nodiscard]] result<std::size_t> dump(span<char> out, int indent = -1) const noexcept {
    buffer_sink sink(out.as_writable_bytes());
    json_writer w(sink, indent);
    if (auto r = write(w); !r) {
      return reloco::unexpected(r.error());
    }
    if (auto r = w.finish(); !r) {
      return reloco::unexpected(r.error());
    }
    return sink.size();
  }
  /** @brief The CBOR encoding. */
  [[nodiscard]] result<vector<std::byte>> to_cbor() const noexcept { return to_cbor(alloc_); }
  /** @brief The CBOR encoding, in a vector using @p out_alloc. */
  [[nodiscard]] result<vector<std::byte>> to_cbor(allocator_ref out_alloc RELOCO_LIFETIMEBOUND) const noexcept {
    auto out = vector<std::byte>::try_allocate(out_alloc);
    if (!out) {
      return out;
    }
    vector<std::byte> &bytes = *out;
    auto append = [&bytes](span<const std::byte> piece) noexcept -> result<void> { return bytes.try_append(piece); };
    cbor_writer w(append);
    if (auto r = write(w); !r) {
      return reloco::unexpected(r.error());
    }
    return out;
  }
  /** @brief The CBOR encoding into @p out; returns its length. */
  [[nodiscard]] result<std::size_t> to_cbor(span<std::byte> out) const noexcept {
    buffer_sink sink(out);
    cbor_writer w(sink);
    if (auto r = write(w); !r) {
      return reloco::unexpected(r.error());
    }
    return sink.size();
  }

  friend RELOCO_API bool operator==(const json &a, const json &b) noexcept;
  friend bool operator!=(const json &a, const json &b) noexcept { return !(a == b); }

  /**
   * @brief Reads one value from a reader positioned inside a larger document: @p first is the value's first event,
   * already returned by `r.next()`. Stops after the value, leaving the reader at the event after it.
   */
  [[nodiscard]] static result<json> read_from(json_reader &r, const data_event &first,
                                              allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    return read_from_with(r, first, alloc, detail::json_default_float_parser);
  }
  [[nodiscard]] static RELOCO_API result<json> read_from(cbor_reader &r, const data_event &first,
                                                         allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator(),
                                                         json_cbor_tags tags = json_cbor_tags::error) noexcept;
  [[nodiscard]] static RELOCO_API result<json> read_from(msgpack_reader &r, const data_event &first,
                                                         allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator(),
                                                         json_cbor_tags tags = json_cbor_tags::error) noexcept;
  [[nodiscard]] static RELOCO_API result<json> read_from_with(json_reader &r, const data_event &first,
                                                              allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                              detail::json_float_parser parse_float) noexcept;

  /** @brief `parse` with an explicit float parser (null: non-integer numbers are unsupported). */
  [[nodiscard]] static RELOCO_API result<json> parse_with(string_view text, allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                          detail::json_float_parser parse_float) noexcept;

private:
  friend struct detail::json_node;
  friend class json_cref;
  template <bool Const> friend class detail::json_iterator;
  friend struct detail::json_access;
  friend struct detail::json_impl;

  void take(json &other) noexcept;
  RELOCO_API void release() noexcept;
  [[nodiscard]] string_view text() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("private: callers call it on a text value, whose data_ holds size_ bytes of text this value owns (or "
                  "null with size 0)") {
      return string_view(reinterpret_cast<const char *>(data_), static_cast<std::size_t>(size_));
    }
  }
  [[nodiscard]] RELOCO_API detail::json_node *find(string_view key) const noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] RELOCO_API detail::json_node *node_at(std::size_t index) const noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] RELOCO_API result<detail::json_node *> append(string_view key, json &&v) noexcept RELOCO_LIFETIMEBOUND;
  /** @brief `append` of a value that uses this one's allocator already. */
  [[nodiscard]] RELOCO_API result<detail::json_node *> append_own(string_view key,
                                                                  json &&v) noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] detail::json_node *first() const noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] bool owns_memory() const noexcept { return data_ != nullptr || block_ != nullptr; }

  json_type type_ = json_type::null;
  /** @brief bool, integer bits or `double` bits. */
  std::uint64_t word_ = 0;
  /** @brief String or binary bytes (owned). */
  std::byte *data_ = nullptr;
  std::size_t size_ = 0;
  /** @brief The entries of a non-empty array or object (owned). */
  detail::json_block *block_ = nullptr;
  allocator_ref alloc_;
  /** @brief The node this value is stored in, when it is an entry of an array or object; never moved. */
  detail::json_node *home_ = nullptr;
};

namespace detail {

/** @brief The entries of an array or object: a list of nodes and the value that owns it. */
struct json_block {
  json_node *first = nullptr;
  json_node *last = nullptr;
  std::size_t size = 0;
  /** @brief The array or object value this block belongs to (kept current when that value moves). */
  json *owner = nullptr;
};

/** @brief One entry: links, its key (stored right after the node; empty in arrays) and its value. */
struct RELOCO_OWNER json_node {
  json_node *prev = nullptr;
  json_node *next = nullptr;
  json_block *parent = nullptr;
  std::size_t key_size = 0;
  json value;

  json_node(json_block *p RELOCO_LIFETIMEBOUND, string_view key, json &&v) noexcept
      : parent(p), key_size(key.size()), value(std::move(v)) {
    value.home_ = this;
  }
  json_node(const json_node &) = delete; // value.home_ and the neighbours point here
  json_node &operator=(const json_node &) = delete;
  [[nodiscard]] string_view key() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE(
        "the node's key is stored right after it, key_size bytes long, in the block new_node sized for both") {
      return string_view(reinterpret_cast<const char *>(this + 1), key_size);
    }
  }
};

/** @brief Iterates the values of an array or object. */
template <bool Const> class RELOCO_POINTER json_iterator {
public:
  using value_type = json;
  using reference = std::conditional_t<Const, const json &, json &>;
  using pointer = std::conditional_t<Const, const json *, json *>;
  using difference_type = std::ptrdiff_t;
  using iterator_category = std::forward_iterator_tag;

  constexpr json_iterator() noexcept = default;
  RELOCO_UNSAFE("n is null (the end) or a node of an array or object that outlives every use of the iterator")
  constexpr explicit json_iterator(json_node *n) noexcept : node_(n) {}

  [[nodiscard]] reference operator*() const noexcept { return node().value; }
  [[nodiscard]] pointer operator->() const noexcept { return &node().value; }
  /** @brief The key of an object entry (empty in arrays). */
  [[nodiscard]] string_view key() const noexcept { return node().key(); }
  /** @brief The value, as in nlohmann's `items()`. */
  [[nodiscard]] reference value() const noexcept { return node().value; }
  json_iterator &operator++() noexcept {
    node_ = node().next;
    return *this;
  }
  json_iterator operator++(int) noexcept {
    json_iterator old = *this;
    node_ = node().next;
    return old;
  }
  friend bool operator==(json_iterator a, json_iterator b) noexcept { return a.node_ == b.node_; }
  friend bool operator!=(json_iterator a, json_iterator b) noexcept { return a.node_ != b.node_; }

private:
  // The node the iterator is at; asserts it is not at the end.
  [[nodiscard]] json_node &node() const noexcept {
    RELOCO_ASSERT(node_ != nullptr, "json_iterator: dereferenced or advanced at the end");
    RELOCO_UNSAFE("node_ is not null, checked above, and points at a node of a container that outlives the iterator: "
                  "only the unsafe constructor sets it") {
      return *node_;
    }
  }

  json_node *node_ = nullptr;
};

/** @brief `json::items()`: iterators that dereference to themselves, giving `key()` and `value()`. */
template <bool Const> class RELOCO_POINTER json_item_range {
public:
  class iterator : public json_iterator<Const> {
  public:
    using json_iterator<Const>::json_iterator;
    [[nodiscard]] const iterator &operator*() const noexcept RELOCO_LIFETIMEBOUND { return *this; }
  };
  RELOCO_UNSAFE("first is null or the first node of an array or object that outlives every use of the range")
  constexpr explicit json_item_range(json_node *first) noexcept : first_(first) {}
  [[nodiscard]] iterator begin() const noexcept {
    // first_ is what the unsafe constructor was given: null or a node of a live container

    return iterator(first_);
  }
  [[nodiscard]] iterator end() const noexcept {
    // null is the end
    return iterator(nullptr);
  }

private:
  json_node *first_;
};

struct json_access {
  [[nodiscard]] static const json *find(const json &j RELOCO_LIFETIMEBOUND, string_view key) noexcept {
    json_node *n = j.find(key);
    RELOCO_UNSAFE("n is null or a node of j (find returns its own nodes), which outlives the result as j does") {
      return n != nullptr ? &n->value : nullptr;
    }
  }
  [[nodiscard]] static const json *at(const json &j RELOCO_LIFETIMEBOUND, std::size_t index) noexcept {
    json_node *n = j.node_at(index);
    RELOCO_UNSAFE("n is null or a node of j (node_at returns its own nodes), which outlives the result as j does") {
      return n != nullptr ? &n->value : nullptr;
    }
  }
};

template <typename T>
inline constexpr bool json_gettable_integer_v =
    std::is_integral_v<T> && !std::is_same_v<T, bool> && !std::is_same_v<T, char>;

} // namespace detail

/**
 * @brief A read-only view of a `json` value that may be missing, from `json::operator[]`: indexing a missing view
 * gives a missing view, and reading one is `error::not_found`. Type queries treat a missing value as null; tell
 * them apart with `exists()`.
 */
class RELOCO_POINTER json_cref {
public:
  constexpr json_cref() noexcept = default;
  json_cref(const json &j RELOCO_LIFETIMEBOUND) noexcept : p_(&j) {}

  [[nodiscard]] constexpr bool exists() const noexcept { return p_ != nullptr; }
  constexpr explicit operator bool() const noexcept { return exists(); }
  /** @brief The value (`error::not_found` when missing). */
  [[nodiscard]] result<const json &> try_get() const noexcept {
    if (p_ == nullptr) {
      return reloco::unexpected(error::not_found);
    }
    RELOCO_UNSAFE("p_ is not null (checked above) and is the value this reference borrows") { return *p_; }
  }

  [[nodiscard]] json_type type() const noexcept {
    RELOCO_UNSAFE("p_ is null or the value this reference borrows (its constructor is RELOCO_LIFETIMEBOUND, and the "
                  "private one takes a pointer into a value the caller borrows)") {
      return p_ != nullptr ? p_->type() : json_type::null;
    }
  }
  [[nodiscard]] bool is_null() const noexcept { return type() == json_type::null; }
  [[nodiscard]] bool is_boolean() const noexcept { return type() == json_type::boolean; }
  [[nodiscard]] bool is_number() const noexcept {
    RELOCO_UNSAFE("p_ is null or the value this reference borrows (its constructor is RELOCO_LIFETIMEBOUND, and the "
                  "private one takes a pointer into a value the caller borrows)") {
      return p_ != nullptr && p_->is_number();
    }
  }
  [[nodiscard]] bool is_number_integer() const noexcept {
    RELOCO_UNSAFE("p_ is null or the value this reference borrows (its constructor is RELOCO_LIFETIMEBOUND, and the "
                  "private one takes a pointer into a value the caller borrows)") {
      return p_ != nullptr && p_->is_number_integer();
    }
  }
  [[nodiscard]] bool is_number_float() const noexcept { return type() == json_type::number_float; }
  [[nodiscard]] bool is_string() const noexcept { return type() == json_type::text; }
  [[nodiscard]] bool is_binary() const noexcept { return type() == json_type::binary; }
  [[nodiscard]] bool is_array() const noexcept { return type() == json_type::array; }
  [[nodiscard]] bool is_object() const noexcept { return type() == json_type::object; }
  [[nodiscard]] std::size_t size() const noexcept {
    RELOCO_UNSAFE("p_ is null or the value this reference borrows (its constructor is RELOCO_LIFETIMEBOUND, and the "
                  "private one takes a pointer into a value the caller borrows)") {
      return p_ != nullptr ? p_->size() : 0;
    }
  }
  [[nodiscard]] bool contains(string_view key) const noexcept {
    RELOCO_UNSAFE("p_ is null or the value this reference borrows (its constructor is RELOCO_LIFETIMEBOUND, and the "
                  "private one takes a pointer into a value the caller borrows)") {
      return p_ != nullptr && p_->contains(key);
    }
  }

  [[nodiscard]] json_cref operator[](string_view key) const noexcept {
    RELOCO_UNSAFE("p_ is null or the value this reference borrows (its constructor is RELOCO_LIFETIMEBOUND, and the "
                  "private one takes a pointer into a value the caller borrows)") {
      return p_ != nullptr ? (*p_)[key] : json_cref();
    }
  }
  [[nodiscard]] json_cref operator[](std::size_t index) const noexcept {
    RELOCO_UNSAFE("p_ is null or the value this reference borrows (its constructor is RELOCO_LIFETIMEBOUND, and the "
                  "private one takes a pointer into a value the caller borrows)") {
      return p_ != nullptr ? (*p_)[index] : json_cref();
    }
  }
  [[nodiscard]] json_cref operator[](int index) const noexcept {
    return index < 0 ? json_cref() : (*this)[static_cast<std::size_t>(index)];
  }

  template <typename T> [[nodiscard]] result<T> get() const noexcept {
    if (p_ == nullptr) {
      return reloco::unexpected(error::not_found);
    }
    RELOCO_UNSAFE("p_ is not null (checked above) and is the value this reference borrows") {
      return p_->template get<T>();
    }
  }
  template <typename T, std::enable_if_t<!std::is_convertible_v<T, string_view>, int> = 0>
  [[nodiscard]] T value(string_view key, T fallback) const noexcept {
    return p_ != nullptr ? p_->value(key, fallback) : fallback;
  }
  [[nodiscard]] string_view value(string_view key, string_view fallback RELOCO_LIFETIMEBOUND) const noexcept {
    RELOCO_UNSAFE("p_ is null or the value this reference borrows (its constructor is RELOCO_LIFETIMEBOUND, and the "
                  "private one takes a pointer into a value the caller borrows)") {
      return p_ != nullptr ? p_->value(key, fallback) : fallback;
    }
  }

private:
  explicit json_cref(const json *p RELOCO_LIFETIMEBOUND) noexcept : p_(p) {}
  friend class json;
  const json *p_ = nullptr;
};

// ---- inline members -------------------------------------------------------------------------------------------

inline void json::take(json &other) noexcept {
  type_ = other.type_;
  word_ = other.word_;
  data_ = other.data_;
  size_ = other.size_;
  block_ = other.block_;
  alloc_ = other.alloc_;
  if (block_ != nullptr) {
    RELOCO_UNSAFE(
        "block_ was taken from other and is the block this value now owns; its owner link must follow the value") {
      block_->owner = this;
    }
  }
  other.type_ = json_type::null;
  other.word_ = 0;
  other.data_ = nullptr;
  other.size_ = 0;
  other.block_ = nullptr;
}

inline detail::json_node *json::first() const noexcept {
  RELOCO_UNSAFE("block_ is null or the block this value owns, whose first is null or its first node") {
    return block_ != nullptr ? block_->first : nullptr;
  }
}

inline json::iterator json::begin() & noexcept {
  RELOCO_UNSAFE("first() is null or the first node of this array or object, which the iterator borrows") {
    return iterator(first());
  }
}
inline json::iterator json::end() & noexcept {
  RELOCO_UNSAFE("null is the end") { return iterator(nullptr); }
}
inline json::const_iterator json::begin() const & noexcept {
  RELOCO_UNSAFE("first() is null or the first node of this array or object, which the iterator borrows") {
    return const_iterator(first());
  }
}
inline json::const_iterator json::end() const & noexcept {
  RELOCO_UNSAFE("null is the end") { return const_iterator(nullptr); }
}
inline detail::json_item_range<false> json::items() & noexcept {
  RELOCO_UNSAFE("first() is null or the first node of this array or object, which the range borrows") {
    return detail::json_item_range<false>(first());
  }
}
inline detail::json_item_range<true> json::items() const & noexcept {
  RELOCO_UNSAFE("first() is null or the first node of this array or object, which the range borrows") {
    return detail::json_item_range<true>(first());
  }
}

inline json_cref json::operator[](string_view key) const & noexcept {
  return json_cref(detail::json_access::find(*this, key));
}
inline json_cref json::operator[](std::size_t index) const & noexcept {
  return json_cref(detail::json_access::at(*this, index));
}
inline json_cref json::operator[](int index) const & noexcept {
  return index < 0 ? json_cref() : (*this)[static_cast<std::size_t>(index)];
}

template <typename T> result<T> json::get() const & noexcept {
  if constexpr (std::is_same_v<T, bool>) {
    if (type_ != json_type::boolean) {
      return reloco::unexpected(error::invalid_argument);
    }
    return word_ != 0;
  } else if constexpr (detail::json_gettable_integer_v<T>) {
    if (type_ == json_type::number_integer) {
      const auto v = static_cast<std::int64_t>(word_);
      if constexpr (std::is_signed_v<T>) {
        if (v < static_cast<std::int64_t>(std::numeric_limits<T>::min()) ||
            v > static_cast<std::int64_t>(std::numeric_limits<T>::max())) {
          return reloco::unexpected(error::out_of_range);
        }
      } else {
        if (v < 0 || static_cast<std::uint64_t>(v) > static_cast<std::uint64_t>(std::numeric_limits<T>::max())) {
          return reloco::unexpected(error::out_of_range);
        }
      }
      return static_cast<T>(v);
    }
    if (type_ == json_type::number_unsigned) {
      if (word_ > static_cast<std::uint64_t>(std::numeric_limits<T>::max())) {
        return reloco::unexpected(error::out_of_range);
      }
      return static_cast<T>(word_);
    }
    return reloco::unexpected(error::invalid_argument);
  } else if constexpr (std::is_same_v<T, string_view>) {
    if (type_ != json_type::text) {
      return reloco::unexpected(error::invalid_argument);
    }
    return text();
  } else if constexpr (std::is_same_v<T, span<const std::byte>>) {
    if (type_ != json_type::binary) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_UNSAFE("a binary value refers to size_ bytes") { return span<const std::byte>(data_, size_); }
#ifdef RELOCO_ENABLE_FLOAT
  } else if constexpr (std::is_same_v<T, double>) {
    switch (type_) {
    case json_type::number_float:
      return reloco::bit_cast<double>(word_);
    case json_type::number_integer:
      return static_cast<double>(static_cast<std::int64_t>(word_));
    case json_type::number_unsigned:
      return static_cast<double>(word_);
    default:
      return reloco::unexpected(error::invalid_argument);
    }
#endif
  } else {
    return get<T>(alloc_);
  }
}

template <typename T, std::enable_if_t<!std::is_convertible_v<T, string_view>, int>>
T json::value(string_view key, T fallback) const noexcept {
  const json *v = detail::json_access::find(*this, key);
  if (v == nullptr) {
    return fallback;
  }
  RELOCO_UNSAFE("v is not null (checked above) and is a value of this object, which outlives the call") {
    auto r = v->template get<T>();
    return r ? *r : fallback;
  }
}

inline string_view json::value(string_view key, string_view fallback) const & noexcept {
  const json *v = detail::json_access::find(*this, key);
  RELOCO_UNSAFE("v is null or a value of this object; text() is called only on a string (checked first)") {
    return v != nullptr && v->is_string() ? v->text() : fallback;
  }
}

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "json.ipp"
#endif

} // namespace reloco

#include "json_serialize.hpp"
