// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file json_serialize.hpp
 * @brief Class serialization for `json` and for the streams of JSON, CBOR and MessagePack, in the
 * style of nlohmann::json: describe a type once and convert it to and from a `json` value, JSON text or CBOR. Also
 * reachable through `json.hpp`.
 *
 * **Describing a type.**
 * - `RELOCO_JSON_FIELDS(Type, a, b, c)` at namespace scope (public members), or
 *   `RELOCO_JSON_FIELDS_INTRUSIVE(Type, a, b, c)` inside the class (any members). A missing key is
 *   `error::not_found`; a missing `optional` member becomes empty. The `..._WITH_DEFAULTS` variants keep a missing
 *   member's current value instead. Unknown keys are ignored. Up to 64 fields.
 * - `RELOCO_JSON_ENUM(Enum, a, b, c)`: the enumerators as strings ("a", "b", "c"). Enums without it are integers.
 * - nlohmann-style hooks found by argument-dependent lookup, for full control:
 *   `result<void> to_json(reloco::json &out, const T &v) noexcept` and
 *   `result<void> from_json(const reloco::json &j, T &v) noexcept`.
 * - `json_adapter<T>` specialized with the same two static functions, for types whose namespace you cannot add to.
 *
 * **Built in:** `bool`, integers (range-checked), `string_view` (writing; reading views the source), any string
 * with `view()`/`try_append`/`try_resize` (`reloco::string`, `inline_string<N>`, ...), `optional<T>` (null when
 * empty), sequences with `try_push_back` (`vector`, `inline_vector<T, N>`, ...), `array<T, N>` (exactly N),
 * `span<const T>` (writing), string-keyed maps with `try_insert` (`flat_map`, `tree_map`, `btree_map`, ...), byte
 * sequences (CBOR byte strings, base64url text in JSON), `json` itself, `fixed_point<Rep, F>` (always: exact
 * conversions in integer arithmetic, so it suits code without an FPU; from JSON text that went through a `json`
 * value, which keeps fractions as `double`, it may be rounded twice), and with `RELOCO_ENABLE_FLOAT` `float` and
 * `double`.
 *
 * **Converting.**
 * - Value: `json::try_from(v)`, `j.get<T>()`, `j.get_to(v)`, `j.try_set(key, v)`, `j.try_push_back(v)`.
 * - Streams, no `json` in between: `write_data(writer, v)`, `read_data(reader, v)`, and for whole documents
 *   `write_json(v, out)`, `write_cbor(v, out)`, `read_json(text, v)`, `read_cbor(bytes, v)`, and `write_msgpack`,
 *   `read_msgpack`. With fixed-capacity
 *   members (`inline_string`, `inline_vector`, `array`) these never allocate, so a kernel can load a configuration
 *   straight into a struct.
 * - Passing a `data_path` to the reading functions records where a failure happened, as a JSON Pointer
 *   (`/ifaces/2/mtu`).
 *
 * Reading into a value fills it in place: members of a struct, and the struct itself, start from their current
 * (normally default) values, and containers are cleared first. Strings read into `string_view` view the source
 * text, so they need unescaped JSON (an escaped one is `error::unsupported_operation`).
 *
 * **Allocators.** Reading takes an allocator, and everything the read allocates comes from it (unless given:
 * the document's allocator for `json::get<T>()`/`get_to`, `default_allocator()` for `read_json`/`read_cbor`/
 * `read_data`): strings and containers being refilled move to it, and new elements, map entries and `optional`
 * values are made with it (by `T::try_allocate(alloc)`). It need not be the document's allocator: parse into a fast
 * work buffer and keep the result on the heap. Writing to a `json` value allocates from that value's allocator.
 * - A struct that is created during a read uses its `try_allocate(allocator_ref)` when it has one, else its default
 *   constructor.
 * - A hook may take the allocator: `from_json(const json &, T &, allocator_ref)`.
 * - Streaming a type with only hooks goes through a temporary `json`, made with the read's allocator, or with the
 *   `work` allocator (also `default_allocator()` unless given) when writing.
 *
 * Conversion follows the type's structure, and containers nested deeper than `data_max_depth` levels (in the
 * type, or in a `json` value being converted) are `error::capacity_exceeded`.
 *
 * @code
 * struct iface {
 *   reloco::inline_string<16> name;
 *   std::uint32_t mtu = 1500;
 *   reloco::optional<bool> up;
 * };
 * RELOCO_JSON_FIELDS_WITH_DEFAULTS(iface, name, mtu, up)
 *
 * iface eth0;
 * reloco::data_path where;
 * if (auto r = reloco::read_json(R"({"name":"eth0","mtu":9000})", eth0, where); !r)
 *   log("config %.*s: %s", int(where.view().size()), where.view().data(), reloco::error_name(r.error()));
 *
 * reloco::array<std::byte, 64> buf{};
 * auto n = reloco::write_cbor(eth0, buf.as_span()); // a3 64 "name" 64 "eth0" ...: no allocation
 * auto j = reloco::json::try_from(eth0);            // or as a value
 * @endcode
 */

#include "array.hpp"
#include "base64.hpp"
#include "cbor.hpp"
#include "concepts.hpp"
#include "data_event.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "fixed_int.hpp"
#include "fixed_point.hpp"
#include "json.hpp"
#include "json_stream.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

// ---- describing types -----------------------------------------------------------------------------------------

#define RELOCO_JSON_EXPAND(x) x
#define RELOCO_JSON_FE_1(m, x) m(x)
#define RELOCO_JSON_FE_2(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_1(m, __VA_ARGS__))
#define RELOCO_JSON_FE_3(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_2(m, __VA_ARGS__))
#define RELOCO_JSON_FE_4(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_3(m, __VA_ARGS__))
#define RELOCO_JSON_FE_5(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_4(m, __VA_ARGS__))
#define RELOCO_JSON_FE_6(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_5(m, __VA_ARGS__))
#define RELOCO_JSON_FE_7(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_6(m, __VA_ARGS__))
#define RELOCO_JSON_FE_8(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_7(m, __VA_ARGS__))
#define RELOCO_JSON_FE_9(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_8(m, __VA_ARGS__))
#define RELOCO_JSON_FE_10(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_9(m, __VA_ARGS__))
#define RELOCO_JSON_FE_11(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_10(m, __VA_ARGS__))
#define RELOCO_JSON_FE_12(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_11(m, __VA_ARGS__))
#define RELOCO_JSON_FE_13(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_12(m, __VA_ARGS__))
#define RELOCO_JSON_FE_14(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_13(m, __VA_ARGS__))
#define RELOCO_JSON_FE_15(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_14(m, __VA_ARGS__))
#define RELOCO_JSON_FE_16(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_15(m, __VA_ARGS__))
#define RELOCO_JSON_FE_17(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_16(m, __VA_ARGS__))
#define RELOCO_JSON_FE_18(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_17(m, __VA_ARGS__))
#define RELOCO_JSON_FE_19(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_18(m, __VA_ARGS__))
#define RELOCO_JSON_FE_20(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_19(m, __VA_ARGS__))
#define RELOCO_JSON_FE_21(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_20(m, __VA_ARGS__))
#define RELOCO_JSON_FE_22(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_21(m, __VA_ARGS__))
#define RELOCO_JSON_FE_23(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_22(m, __VA_ARGS__))
#define RELOCO_JSON_FE_24(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_23(m, __VA_ARGS__))
#define RELOCO_JSON_FE_25(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_24(m, __VA_ARGS__))
#define RELOCO_JSON_FE_26(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_25(m, __VA_ARGS__))
#define RELOCO_JSON_FE_27(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_26(m, __VA_ARGS__))
#define RELOCO_JSON_FE_28(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_27(m, __VA_ARGS__))
#define RELOCO_JSON_FE_29(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_28(m, __VA_ARGS__))
#define RELOCO_JSON_FE_30(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_29(m, __VA_ARGS__))
#define RELOCO_JSON_FE_31(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_30(m, __VA_ARGS__))
#define RELOCO_JSON_FE_32(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_31(m, __VA_ARGS__))
#define RELOCO_JSON_FE_33(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_32(m, __VA_ARGS__))
#define RELOCO_JSON_FE_34(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_33(m, __VA_ARGS__))
#define RELOCO_JSON_FE_35(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_34(m, __VA_ARGS__))
#define RELOCO_JSON_FE_36(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_35(m, __VA_ARGS__))
#define RELOCO_JSON_FE_37(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_36(m, __VA_ARGS__))
#define RELOCO_JSON_FE_38(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_37(m, __VA_ARGS__))
#define RELOCO_JSON_FE_39(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_38(m, __VA_ARGS__))
#define RELOCO_JSON_FE_40(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_39(m, __VA_ARGS__))
#define RELOCO_JSON_FE_41(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_40(m, __VA_ARGS__))
#define RELOCO_JSON_FE_42(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_41(m, __VA_ARGS__))
#define RELOCO_JSON_FE_43(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_42(m, __VA_ARGS__))
#define RELOCO_JSON_FE_44(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_43(m, __VA_ARGS__))
#define RELOCO_JSON_FE_45(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_44(m, __VA_ARGS__))
#define RELOCO_JSON_FE_46(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_45(m, __VA_ARGS__))
#define RELOCO_JSON_FE_47(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_46(m, __VA_ARGS__))
#define RELOCO_JSON_FE_48(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_47(m, __VA_ARGS__))
#define RELOCO_JSON_FE_49(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_48(m, __VA_ARGS__))
#define RELOCO_JSON_FE_50(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_49(m, __VA_ARGS__))
#define RELOCO_JSON_FE_51(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_50(m, __VA_ARGS__))
#define RELOCO_JSON_FE_52(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_51(m, __VA_ARGS__))
#define RELOCO_JSON_FE_53(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_52(m, __VA_ARGS__))
#define RELOCO_JSON_FE_54(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_53(m, __VA_ARGS__))
#define RELOCO_JSON_FE_55(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_54(m, __VA_ARGS__))
#define RELOCO_JSON_FE_56(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_55(m, __VA_ARGS__))
#define RELOCO_JSON_FE_57(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_56(m, __VA_ARGS__))
#define RELOCO_JSON_FE_58(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_57(m, __VA_ARGS__))
#define RELOCO_JSON_FE_59(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_58(m, __VA_ARGS__))
#define RELOCO_JSON_FE_60(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_59(m, __VA_ARGS__))
#define RELOCO_JSON_FE_61(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_60(m, __VA_ARGS__))
#define RELOCO_JSON_FE_62(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_61(m, __VA_ARGS__))
#define RELOCO_JSON_FE_63(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_62(m, __VA_ARGS__))
#define RELOCO_JSON_FE_64(m, x, ...) m(x) && RELOCO_JSON_EXPAND(RELOCO_JSON_FE_63(m, __VA_ARGS__))
#define RELOCO_JSON_PICK(_1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, _13, _14, _15, _16, _17, _18, _19, _20,    \
                         _21, _22, _23, _24, _25, _26, _27, _28, _29, _30, _31, _32, _33, _34, _35, _36, _37, _38,     \
                         _39, _40, _41, _42, _43, _44, _45, _46, _47, _48, _49, _50, _51, _52, _53, _54, _55, _56,     \
                         _57, _58, _59, _60, _61, _62, _63, _64, NAME, ...)                                            \
  NAME
#define RELOCO_JSON_FOR_EACH(m, ...)                                                                                   \
  RELOCO_JSON_EXPAND(RELOCO_JSON_PICK(                                                                                 \
      __VA_ARGS__, RELOCO_JSON_FE_64, RELOCO_JSON_FE_63, RELOCO_JSON_FE_62, RELOCO_JSON_FE_61, RELOCO_JSON_FE_60,      \
      RELOCO_JSON_FE_59, RELOCO_JSON_FE_58, RELOCO_JSON_FE_57, RELOCO_JSON_FE_56, RELOCO_JSON_FE_55,                   \
      RELOCO_JSON_FE_54, RELOCO_JSON_FE_53, RELOCO_JSON_FE_52, RELOCO_JSON_FE_51, RELOCO_JSON_FE_50,                   \
      RELOCO_JSON_FE_49, RELOCO_JSON_FE_48, RELOCO_JSON_FE_47, RELOCO_JSON_FE_46, RELOCO_JSON_FE_45,                   \
      RELOCO_JSON_FE_44, RELOCO_JSON_FE_43, RELOCO_JSON_FE_42, RELOCO_JSON_FE_41, RELOCO_JSON_FE_40,                   \
      RELOCO_JSON_FE_39, RELOCO_JSON_FE_38, RELOCO_JSON_FE_37, RELOCO_JSON_FE_36, RELOCO_JSON_FE_35,                   \
      RELOCO_JSON_FE_34, RELOCO_JSON_FE_33, RELOCO_JSON_FE_32, RELOCO_JSON_FE_31, RELOCO_JSON_FE_30,                   \
      RELOCO_JSON_FE_29, RELOCO_JSON_FE_28, RELOCO_JSON_FE_27, RELOCO_JSON_FE_26, RELOCO_JSON_FE_25,                   \
      RELOCO_JSON_FE_24, RELOCO_JSON_FE_23, RELOCO_JSON_FE_22, RELOCO_JSON_FE_21, RELOCO_JSON_FE_20,                   \
      RELOCO_JSON_FE_19, RELOCO_JSON_FE_18, RELOCO_JSON_FE_17, RELOCO_JSON_FE_16, RELOCO_JSON_FE_15,                   \
      RELOCO_JSON_FE_14, RELOCO_JSON_FE_13, RELOCO_JSON_FE_12, RELOCO_JSON_FE_11, RELOCO_JSON_FE_10, RELOCO_JSON_FE_9, \
      RELOCO_JSON_FE_8, RELOCO_JSON_FE_7, RELOCO_JSON_FE_6, RELOCO_JSON_FE_5, RELOCO_JSON_FE_4, RELOCO_JSON_FE_3,      \
      RELOCO_JSON_FE_2, RELOCO_JSON_FE_1, )(m, __VA_ARGS__))
#define RELOCO_JSON_COUNT(...)                                                                                         \
  RELOCO_JSON_EXPAND(RELOCO_JSON_PICK(__VA_ARGS__, 64, 63, 62, 61, 60, 59, 58, 57, 56, 55, 54, 53, 52, 51, 50, 49, 48, \
                                      47, 46, 45, 44, 43, 42, 41, 40, 39, 38, 37, 36, 35, 34, 33, 32, 31, 30, 29, 28,  \
                                      27, 26, 25, 24, 23, 22, 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, \
                                      6, 5, 4, 3, 2, 1, ))

#define RELOCO_JSON_FIELD_CALL(m) f(::reloco::string_view(#m), self.m)
#define RELOCO_JSON_ENUMERATOR_CALL(e) f(reloco_json_enum_type::e, ::reloco::string_view(#e))

#define RELOCO_JSON_DESCRIBE(prefix, Type, missing_ok, ...)                                                            \
  template <typename F> prefix bool reloco_json_fields(Type &self, F &&f) noexcept {                                   \
    return RELOCO_JSON_FOR_EACH(RELOCO_JSON_FIELD_CALL, __VA_ARGS__);                                                  \
  }                                                                                                                    \
  template <typename F> prefix bool reloco_json_fields(const Type &self, F &&f) noexcept {                             \
    return RELOCO_JSON_FOR_EACH(RELOCO_JSON_FIELD_CALL, __VA_ARGS__);                                                  \
  }                                                                                                                    \
  prefix constexpr bool reloco_json_missing_ok(const Type *) noexcept { return missing_ok; }                           \
  prefix constexpr std::size_t reloco_json_field_count(const Type *) noexcept { return RELOCO_JSON_COUNT(__VA_ARGS__); }

/** @brief Serializes the listed public members of @p Type as an object. Use at namespace scope. */
#define RELOCO_JSON_FIELDS(Type, ...) RELOCO_JSON_DESCRIBE(inline, Type, false, __VA_ARGS__)
/** @brief As `RELOCO_JSON_FIELDS`, but a missing key leaves the member unchanged. */
#define RELOCO_JSON_FIELDS_WITH_DEFAULTS(Type, ...) RELOCO_JSON_DESCRIBE(inline, Type, true, __VA_ARGS__)
/** @brief As `RELOCO_JSON_FIELDS`, inside the class body, so private members can be listed. */
#define RELOCO_JSON_FIELDS_INTRUSIVE(Type, ...) RELOCO_JSON_DESCRIBE(friend, Type, false, __VA_ARGS__)
/** @brief As `RELOCO_JSON_FIELDS_WITH_DEFAULTS`, inside the class body. */
#define RELOCO_JSON_FIELDS_INTRUSIVE_WITH_DEFAULTS(Type, ...) RELOCO_JSON_DESCRIBE(friend, Type, true, __VA_ARGS__)

/** @brief Serializes @p Enum as the names of the listed enumerators. Use in the enum's namespace. */
#define RELOCO_JSON_ENUM(Enum, ...)                                                                                    \
  template <typename F> inline bool reloco_json_enum(const Enum *, F &&f) noexcept {                                   \
    using reloco_json_enum_type = Enum;                                                                                \
    return RELOCO_JSON_FOR_EACH(RELOCO_JSON_ENUMERATOR_CALL, __VA_ARGS__);                                             \
  }

namespace reloco {

/**
 * @brief Where a conversion failed, as a JSON Pointer (RFC 6901) such as `/ifaces/2/mtu`, in a fixed buffer. When
 * the path does not fit, the outermost segments are dropped and `truncated()` is set.
 */
class data_path {
public:
  static constexpr std::size_t capacity = 128;

  /** @brief The path; empty when the failure was at the top. */
  [[nodiscard]] string_view view() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("start_ never exceeds capacity, the size of buf_") {
      return string_view(buf_.data() + start_, capacity - start_);
    }
  }
  [[nodiscard]] constexpr bool empty() const noexcept { return start_ == capacity; }
  [[nodiscard]] constexpr bool truncated() const noexcept { return truncated_; }
  void clear() noexcept {
    start_ = capacity;
    truncated_ = false;
  }

  /** @brief Adds the object key @p key in front (escaping `~` and `/`). */
  void prepend_key(string_view key) noexcept {
    std::size_t n = 1;
    for (const char c : key) {
      n += (c == '~' || c == '/') ? 2 : 1;
    }
    if (n > start_) {
      truncated_ = true;
      return;
    }
    std::size_t at = start_ - n;
    start_ = at;
    buf_[at++] = '/';
    for (const char c : key) {
      if (c == '~' || c == '/') {
        buf_[at++] = '~';
        buf_[at++] = c == '~' ? '0' : '1';
      } else {
        buf_[at++] = c;
      }
    }
  }

  /** @brief Adds the array index @p index in front. */
  void prepend_index(std::size_t index) noexcept {
    array<char, 24> digits{};
    std::size_t i = digits.size();
    do {
      digits[--i] = static_cast<char>('0' + index % 10);
      index /= 10;
    } while (index != 0);
    const std::size_t n = digits.size() - i + 1;
    if (n > start_) {
      truncated_ = true;
      return;
    }
    start_ -= n;
    buf_[start_] = '/';
    for (std::size_t k = 0; k + 1 < n; ++k) {
      buf_[start_ + 1 + k] = digits[i + k];
    }
  }

private:
  array<char, capacity> buf_{};
  std::size_t start_ = capacity;
  bool truncated_ = false;
};

/**
 * @brief Specialize for a type you cannot add functions next to, with
 * `static result<void> to_json(json &out, const T &v) noexcept` and
 * `static result<void> from_json(const json &j, T &v) noexcept` (like nlohmann's `adl_serializer`).
 */
template <typename T, typename = void> struct json_adapter {};

namespace detail::json_ser {

// ---- what kind of type --------------------------------------------------------------------------------------------

template <typename T> inline constexpr bool dependent_false_v = false;

struct field_probe {
  template <typename M> bool operator()(string_view, M &) const noexcept { return true; }
};
template <typename E> struct enum_probe {
  bool operator()(E, string_view) const noexcept { return true; }
};

template <typename T, typename = void> struct has_fields : std::false_type {};
template <typename T>
struct has_fields<T,
                  std::void_t<decltype(reloco_json_fields(std::declval<const T &>(), std::declval<field_probe &>()))>>
    : std::true_type {};

template <typename T, typename = void> struct has_enum_names : std::false_type {};
template <typename T>
struct has_enum_names<
    T, std::void_t<decltype(reloco_json_enum(static_cast<const T *>(nullptr), std::declval<enum_probe<T> &>()))>>
    : std::true_type {};

template <typename T, typename = void> struct has_adl_to : std::false_type {};
template <typename T>
struct has_adl_to<T, std::void_t<decltype(to_json(std::declval<json &>(), std::declval<const T &>()))>>
    : std::true_type {};
template <typename T, typename = void> struct has_adl_from : std::false_type {};
template <typename T>
struct has_adl_from<T, std::void_t<decltype(from_json(std::declval<const json &>(), std::declval<T &>()))>>
    : std::true_type {};
/** @brief `from_json(j, v, allocator_ref)`: also given the caller's allocator. */
template <typename T, typename = void> struct has_adl_alloc_hook : std::false_type {};
template <typename T>
struct has_adl_alloc_hook<T, std::void_t<decltype(from_json(std::declval<const json &>(), std::declval<T &>(),
                                                            std::declval<allocator_ref>()))>> : std::true_type {};
template <typename T>
struct has_adl_hooks
    : std::bool_constant<has_adl_to<T>::value && (has_adl_from<T>::value || has_adl_alloc_hook<T>::value)> {};

template <typename T, typename = void> struct has_adapter_to : std::false_type {};
template <typename T>
struct has_adapter_to<
    T, std::void_t<decltype(json_adapter<T>::to_json(std::declval<json &>(), std::declval<const T &>()))>>
    : std::true_type {};
template <typename T, typename = void> struct has_adapter_from : std::false_type {};
template <typename T>
struct has_adapter_from<
    T, std::void_t<decltype(json_adapter<T>::from_json(std::declval<const json &>(), std::declval<T &>()))>>
    : std::true_type {};
template <typename T, typename = void> struct has_adapter_alloc_hook : std::false_type {};
template <typename T>
struct has_adapter_alloc_hook<T,
                              std::void_t<decltype(json_adapter<T>::from_json(
                                  std::declval<const json &>(), std::declval<T &>(), std::declval<allocator_ref>()))>>
    : std::true_type {};
template <typename T>
struct has_adapter
    : std::bool_constant<has_adapter_to<T>::value && (has_adapter_from<T>::value || has_adapter_alloc_hook<T>::value)> {
};

template <typename T, typename = void> struct has_member_get_allocator : std::false_type {};
template <typename T>
struct has_member_get_allocator<T, std::void_t<decltype(allocator_ref(std::declval<const T &>().get_allocator()))>>
    : std::true_type {};
template <typename T, typename = void> struct has_static_get_allocator : std::false_type {};
template <typename T>
struct has_static_get_allocator<T, std::void_t<decltype(allocator_ref(T::get_allocator()))>> : std::true_type {};
/**
 * @brief The container owns an allocator. `inline_vector` and `outline_vector` have a static `get_allocator()`
 * that only names the default one; they own none, so their elements get the caller's allocator or none.
 */
template <typename T>
struct has_get_allocator
    : std::bool_constant<has_member_get_allocator<T>::value && !has_static_get_allocator<T>::value> {};

template <typename T>
inline constexpr bool is_char_v =
    std::is_same_v<T, char> || std::is_same_v<T, wchar_t> || std::is_same_v<T, char16_t> ||
    std::is_same_v<T, char32_t> || std::is_same_v<T, decltype(u8'a')>; // char8_t in C++20; signed char is int8_t
template <typename T>
inline constexpr bool is_integer_v = std::is_integral_v<T> && !std::is_same_v<T, bool> && !is_char_v<T>;

#ifdef RELOCO_ENABLE_FLOAT
template <typename T> inline constexpr bool is_float_v = std::is_floating_point_v<T>;
#else
template <typename T> inline constexpr bool is_float_v = false;
#endif

template <typename T, typename = void> struct has_view : std::false_type {};
template <typename T>
struct has_view<T, std::void_t<decltype(string_view(std::declval<const T &>().view()))>> : std::true_type {};

template <typename T, typename = void> struct has_string_fill : std::false_type {};
template <typename T>
struct has_string_fill<
    T, std::void_t<decltype(std::declval<T &>().try_append(string_view())),
                   decltype(std::declval<T &>().try_resize(std::size_t{})), decltype(std::declval<T &>().clear())>>
    : std::true_type {};

template <typename T>
inline constexpr bool is_string_v = !std::is_same_v<T, string_view> && has_view<T>::value && has_string_fill<T>::value;

template <typename T> struct is_optional : std::false_type {};
template <typename U> struct is_optional<optional<U>> : std::true_type {};

template <typename T> struct is_fixed_array : std::false_type {};
template <typename U, std::size_t N> struct is_fixed_array<array<U, N>> : std::true_type {};

template <typename T> struct is_span : std::false_type {};
template <typename U> struct is_span<span<U>> : std::true_type {};

template <typename T, typename = void> struct is_map : std::false_type {};
template <typename T>
struct is_map<T, std::void_t<typename T::key_type, typename T::mapped_type,
                             decltype(std::declval<T &>().try_insert(std::declval<typename T::key_type>(),
                                                                     std::declval<typename T::mapped_type>())),
                             decltype(std::declval<T &>().clear())>>
    : std::bool_constant<is_string_v<typename T::key_type>> {};

template <typename T, typename = void> struct is_sequence : std::false_type {};
template <typename T>
struct is_sequence<T, std::void_t<typename T::value_type,
                                  decltype(std::declval<T &>().try_push_back(std::declval<typename T::value_type>())),
                                  decltype(std::declval<T &>().clear()), decltype(std::declval<const T &>().size()),
                                  decltype(std::declval<const T &>().begin())>>
    : std::bool_constant<!is_string_v<T> && !is_map<T>::value> {};

template <typename T, typename = void> struct element {
  using type = void;
};
template <typename T> struct element<T, std::void_t<typename T::value_type>> {
  using type = std::remove_const_t<typename T::value_type>;
};
template <typename T>
inline constexpr bool is_byte_container_v = (is_sequence<T>::value || is_fixed_array<T>::value || is_span<T>::value) &&
                                            std::is_same_v<typename element<T>::type, std::byte>;

// ---- context ------------------------------------------------------------------------------------------------------

/** @brief Carried through one conversion: where to record a failure, and how deep it is. */
struct context {
  optional<data_path &> path;
  std::size_t depth = 0;
  array<char, 64> key_buf{}; ///< An escaped key, decoded; shared by all levels (a key is done with before its value)

  [[nodiscard]] bool enter() noexcept { return ++depth <= data_max_depth; }
  void leave() noexcept { --depth; }
  void key(string_view k) noexcept {
    if (path) {
      path->prepend_key(k);
    }
  }
  void index(std::size_t i) noexcept {
    if (path) {
      path->prepend_index(i);
    }
  }
  /** @brief Drops a segment recorded ahead of a step that then succeeded (the path is empty until a failure). */
  void forget() noexcept {
    if (path) {
      path->clear();
    }
  }
};

/** @brief Opens a container level for the rest of a scope. */
struct RELOCO_POINTER level {
  context &c;
  bool ok;
  explicit level(context &ctx RELOCO_LIFETIMEBOUND) noexcept : c(ctx), ok(ctx.enter()) {}
  level(const level &) = delete;
  level &operator=(const level &) = delete;
  ~level() { c.leave(); }
};

template <typename E> [[nodiscard]] bool enum_name(E v, string_view &out) noexcept {
  bool found = false;
  reloco_json_enum(static_cast<const E *>(nullptr), [&found, &out, v](E e, string_view name) noexcept {
    if (e == v) {
      out = name;
      found = true;
    }
    return !found;
  });
  return found;
}

template <typename E> [[nodiscard]] bool enum_value(string_view name, E &out) noexcept {
  bool found = false;
  reloco_json_enum(static_cast<const E *>(nullptr), [&found, &out, name](E e, string_view n) noexcept {
    if (n == name) {
      out = e;
      found = true;
    }
    return !found;
  });
  return found;
}

template <typename T> [[nodiscard]] constexpr bool missing_ok() noexcept {
  return reloco_json_missing_ok(static_cast<const T *>(nullptr));
}

template <typename T> [[nodiscard]] string_view key_view(const T &k RELOCO_LIFETIMEBOUND) noexcept {
  return string_view(k.view());
}
template <typename T> [[nodiscard]] string_view as_view(const T &s RELOCO_LIFETIMEBOUND) noexcept {
  if constexpr (std::is_same_v<T, string_view>) {
    return s;
  } else {
    return string_view(s.view());
  }
}

/** @brief Fills a string-like or byte sequence with @p n elements and returns the span to write into. */
/** @brief The allocator a container gives its elements (none when it has no allocator). */
template <typename T> [[nodiscard]] allocator_ref allocator_of(const T &v) noexcept {
  if constexpr (has_get_allocator<T>::value) {
    return allocator_ref(v.get_allocator());
  } else {
    (void)v;
    return allocator_ref();
  }
}

/**
 * @brief Before a string or container is refilled, moves it to the caller's allocator, when one was given and it uses
 * another. Its old contents are about to be replaced anyway.
 */
template <typename T>
[[nodiscard]] result<void> rebind(T &v, allocator_ref mem RELOCO_LIFETIME_CAPTURE_BY(v)) noexcept {
  if constexpr (has_try_allocate_v<T> && !has_fields<T>::value) {
    if (!mem) {
      return {};
    }
    if constexpr (has_get_allocator<T>::value) {
      if (allocator_ref(v.get_allocator()) == mem) {
        return {};
      }
    }
    auto fresh = T::try_allocate(mem);
    if (!fresh) {
      return reloco::unexpected(fresh.error());
    }
    v = std::move(*fresh);
  } else {
    (void)v;
    (void)mem;
  }
  return {};
}

/**
 * @brief A new value to read into (an element, a map entry, an `optional`'s value): allocator-aware types use the
 * caller's allocator, else @p fallback (the container's), else none. Never the default allocator.
 */
template <typename T>
[[nodiscard]] result<T> make(allocator_ref mem RELOCO_LIFETIMEBOUND,
                             allocator_ref fallback RELOCO_LIFETIMEBOUND) noexcept {
  const allocator_ref a = mem ? mem : fallback;
  if constexpr (std::is_same_v<T, json>) {
    return result<T>(json(a));
  } else if constexpr (has_try_allocate_v<T>) {
    return T::try_allocate(a);
  } else {
    (void)a;
    return result<T>(T());
  }
}

template <typename O>
[[nodiscard]] result<void> fill_optional(O &v, allocator_ref mem RELOCO_LIFETIME_CAPTURE_BY(v)) noexcept {
  if (!v.has_value()) {
    auto x = make<typename O::value_type>(mem, allocator_ref());
    if (!x) {
      return reloco::unexpected(x.error());
    }
    v.emplace(std::move(*x));
  }
  return {};
}

/** @brief Stores @p src (a `json` built with @p a) in @p v, which then uses @p a. */
inline void store_json(json &v, json &&src, allocator_ref a RELOCO_LIFETIME_CAPTURE_BY(v)) noexcept {
  json fresh(a);
  fresh = std::move(src);
  swap(v, fresh);
}

/** @brief The allocator a `json` member is read with: the caller's, else its own. */
inline allocator_ref json_target(const json &v, allocator_ref mem RELOCO_LIFETIMEBOUND) noexcept {
  return mem ? mem : v.get_allocator();
}

template <typename S, typename U>
[[nodiscard]] result<span<U>> resize_for(S &s RELOCO_LIFETIMEBOUND, std::size_t n,
                                         allocator_ref mem RELOCO_LIFETIME_CAPTURE_BY(s)) noexcept {
  if constexpr (!is_fixed_array<S>::value) {
    if (auto r = rebind(s, mem); !r) {
      return reloco::unexpected(r.error());
    }
  }
  if constexpr (is_fixed_array<S>::value) {
    if (n != s.size()) {
      return reloco::unexpected(error::invalid_argument);
    }
  } else {
    if (auto r = s.try_resize(n); !r) {
      return reloco::unexpected(r.error());
    }
  }
  if (n == 0) {
    return span<U>(); // data() of an empty container asserts
  }
  RELOCO_UNSAFE("the bytes are aligned for U and hold n of them, as checked above") {
    return span<U>(reinterpret_cast<U *>(s.data()), n);
  }
}

/** @brief The bytes of a byte container; empty without touching `data()`, which asserts on an empty container. */
template <typename T> [[nodiscard]] span<const std::byte> bytes_of(const T &v RELOCO_LIFETIMEBOUND) noexcept {
  if (v.size() == 0) {
    return {};
  }
  return span<const std::byte>(v.data(), v.size());
}

template <typename I> [[nodiscard]] result<void> integer_from_event(const data_event &e, I &out) noexcept {
  if (e.kind == data_kind::integer) {
    const std::int64_t v = e.as_int64();
    if constexpr (std::is_signed_v<I>) {
      if (v < static_cast<std::int64_t>(std::numeric_limits<I>::min()) ||
          v > static_cast<std::int64_t>(std::numeric_limits<I>::max())) {
        return reloco::unexpected(error::out_of_range);
      }
      out = static_cast<I>(v);
      return {};
    } else {
      return reloco::unexpected(error::out_of_range); // negative
    }
  }
  if (e.kind == data_kind::unsigned_integer) {
    if (e.value > static_cast<std::uint64_t>(std::numeric_limits<I>::max())) {
      return reloco::unexpected(error::out_of_range);
    }
    out = static_cast<I>(e.value);
    return {};
  }
  return reloco::unexpected(e.kind == data_kind::number_text ? error::out_of_range : error::invalid_argument);
}

inline result<std::size_t> decode_text(json_reader &, const data_event &e, span<char> out) noexcept {
  return json_reader::decode_string(e, out);
}
inline result<std::size_t> decode_text(cbor_reader &, const data_event &e, span<char> out) noexcept {
  return cbor_reader::decode_string(e, out.as_writable_bytes());
}

inline result<std::size_t> decode_text(msgpack_reader &, const data_event &e, span<char> out) noexcept {
  return msgpack_reader::decode_string(e, out.as_writable_bytes());
}

/** @brief Any other reader of `data_event`s, such as `toml_reader`. */
template <typename R> result<std::size_t> decode_text(R &, const data_event &e, span<char> out) noexcept {
  return R::decode_string(e, out);
}

/** @brief The text of a string event, decoded into @p scratch if needed; empty (matching nothing) if too long. */
template <typename R, std::size_t N>
[[nodiscard]] result<string_view> event_text(R &r, const data_event &e,
                                             array<char, N> &scratch RELOCO_LIFETIMEBOUND) noexcept {
  if (!e.encoded) {
    return e.text();
  }
  if (e.value > N) {
    return string_view();
  }
  auto n = decode_text(r, e, scratch.as_span());
  if (!n) {
    return reloco::unexpected(n.error());
  }
  return string_view(span<const char>(scratch).first(*n));
}

template <typename R> [[nodiscard]] result<void> skip_value(R &r, data_event e) noexcept {
  while (e.kind == data_kind::tag) {
    auto n = r.next();
    if (!n) {
      return reloco::unexpected(n.error());
    }
    e = *n;
  }
  if (e.kind == data_kind::begin_array || e.kind == data_kind::begin_object) {
    return r.skip();
  }
  return {};
}

template <typename R>
[[nodiscard]] result<json> json_from_stream(R &r, const data_event &e, allocator_ref a RELOCO_LIFETIMEBOUND) noexcept {
  if constexpr (std::is_same_v<R, cbor_reader> || std::is_same_v<R, msgpack_reader>) {
    return json::read_from(r, e, a, json_cbor_tags::ignore);
  } else if constexpr (std::is_same_v<R, json_reader>) {
    return json::read_from(r, e, a);
  } else {
    return r.read_json_value(e, a);
  }
}

// ---- fixed_point: exact decimal and binary conversions, integer arithmetic only ------------------------------------

template <typename T> struct is_fixed_point : std::false_type {};
template <typename Rep, unsigned F> struct is_fixed_point<fixed_point<Rep, F>> : std::true_type {};

/** @brief The largest magnitude a `fixed_point<Rep, F>` holds, by sign. */
template <typename Rep> [[nodiscard]] constexpr std::uint64_t fx_limit(bool negative) noexcept {
  if constexpr (std::is_signed_v<Rep>) {
    const auto max = static_cast<std::uint64_t>(std::numeric_limits<Rep>::max());
    return negative ? max + 1 : max;
  } else {
    return negative ? 0 : static_cast<std::uint64_t>(std::numeric_limits<Rep>::max());
  }
}

template <typename Rep>
inline constexpr bool fx_supported_v = std::is_integral_v<Rep> && !std::is_same_v<Rep, bool> && sizeof(Rep) <= 8;

template <typename Rep> [[nodiscard]] Rep fx_from_magnitude(std::uint64_t mag, bool negative) noexcept {
  static_assert(fx_supported_v<Rep>, "reloco: fixed_point converts to and from JSON/CBOR with a native integer Rep of "
                                     "at most 64 bits");
  if constexpr (std::is_signed_v<Rep>) {
    using U = std::make_unsigned_t<Rep>;
    const U u = static_cast<U>(mag);
    return static_cast<Rep>(negative ? static_cast<U>(U{0} - u) : u);
  } else {
    (void)negative;
    return static_cast<Rep>(mag);
  }
}

template <typename Rep> [[nodiscard]] std::uint64_t fx_magnitude(Rep raw, bool &negative) noexcept {
  static_assert(fx_supported_v<Rep>, "reloco: fixed_point converts to and from JSON/CBOR with a native integer Rep of "
                                     "at most 64 bits");
  if constexpr (std::is_signed_v<Rep>) {
    negative = raw < 0;
    using U = std::make_unsigned_t<Rep>;
    const U u = static_cast<U>(raw);
    return static_cast<std::uint64_t>(negative ? static_cast<U>(U{0} - u) : u);
  } else {
    negative = false;
    return static_cast<std::uint64_t>(raw);
  }
}

/** @brief Fraction digits kept when reading: a value halfway between two raw values has at most 64. */
inline constexpr std::size_t fx_frac_digits = 72;

/**
 * @brief The raw value of a JSON number for `F` fraction bits, correctly rounded (half away from zero) however many
 * digits it has. The fraction is converted exactly by doubling its decimal digits, one bit at a time.
 */
template <typename Rep, unsigned F> [[nodiscard]] result<Rep> fx_parse(string_view t) noexcept {
  std::size_t i = 0;
  const bool negative = i < t.size() && t[i] == '-';
  if (negative) {
    ++i;
  }
  const std::size_t digits_begin = i;
  std::size_t int_digits = 0; // digits before the '.'
  for (; i < t.size() && t[i] >= '0' && t[i] <= '9'; ++i) {
    ++int_digits;
  }
  std::size_t frac_begin = i;
  std::size_t frac_count = 0;
  if (i < t.size() && t[i] == '.') {
    frac_begin = ++i;
    for (; i < t.size() && t[i] >= '0' && t[i] <= '9'; ++i) {
      ++frac_count;
    }
  }
  if (int_digits + frac_count == 0) {
    return reloco::unexpected(error::invalid_argument);
  }
  long exp10 = 0;
  if (i < t.size() && (t[i] == 'e' || t[i] == 'E')) {
    ++i;
    const bool eneg = i < t.size() && t[i] == '-';
    if (i < t.size() && (t[i] == '-' || t[i] == '+')) {
      ++i;
    }
    for (; i < t.size() && t[i] >= '0' && t[i] <= '9'; ++i) {
      if (exp10 < 100000) {
        exp10 = exp10 * 10 + (t[i] - '0');
      }
    }
    exp10 = eneg ? -exp10 : exp10;
  }
  // Digit n of the significand, counting int digits then fraction digits; the point sits after `point` of them.
  const std::size_t total = int_digits + frac_count;
  auto digit = [&t, digits_begin, frac_begin, int_digits, total](long n) noexcept -> unsigned {
    if (n < 0 || static_cast<std::size_t>(n) >= total) {
      return 0;
    }
    const auto u = static_cast<std::size_t>(n);
    return static_cast<unsigned>(t[u < int_digits ? digits_begin + u : frac_begin + (u - int_digits)] - '0');
  };
  const long point = static_cast<long>(int_digits) + exp10;
  const std::uint64_t limit = fx_limit<Rep>(negative);
  // Integer part.
  std::uint64_t ip = 0;
  for (long n = 0; n < point; ++n) {
    const unsigned d = digit(n);
    if (n >= static_cast<long>(total) && ip == 0) {
      break; // only zeros remain
    }
    if (ip > (~std::uint64_t{0} - d) / 10) {
      return reloco::unexpected(error::out_of_range);
    }
    ip = ip * 10 + d;
  }
  if ((ip >> (63U - F)) >> 1U != 0) { // ip << F would not fit 64 bits
    return reloco::unexpected(error::out_of_range);
  }
  // Fraction digits, into a buffer that is doubled F + 1 times.
  array<unsigned char, fx_frac_digits> frac{};
  bool any_frac = false;
  for (std::size_t n = 0; n < frac.size(); ++n) {
    frac[n] = static_cast<unsigned char>(digit(point + static_cast<long>(n)));
    any_frac = any_frac || frac[n] != 0;
  }
  std::uint64_t bits = 0;
  bool round_up = false;
  if (any_frac) {
    for (unsigned b = 0; b <= F; ++b) {
      unsigned carry = 0;
      for (std::size_t n = frac.size(); n-- > 0;) {
        const unsigned v = frac[n] * 2U + carry;
        frac[n] = static_cast<unsigned char>(v % 10U);
        carry = v / 10U;
      }
      if (b < F) {
        bits = (bits << 1U) | carry;
      } else {
        round_up = carry != 0; // the fraction left was at least one half
      }
    }
  }
  const std::uint64_t scaled = F > 0 ? ip << F : ip;
  std::uint64_t mag = scaled | bits;
  if (round_up) {
    if (mag == ~std::uint64_t{0}) {
      return reloco::unexpected(error::out_of_range);
    }
    ++mag;
  }
  if (mag > limit) {
    return reloco::unexpected(error::out_of_range);
  }
  return fx_from_magnitude<Rep>(mag, negative);
}

/** @brief The raw value of the `double` with bits @p bits, correctly rounded (half away from zero). */
template <typename Rep, unsigned F> [[nodiscard]] result<Rep> fx_from_double_bits(std::uint64_t bits) noexcept {
  const bool negative = (bits >> 63U) != 0;
  const auto biased = static_cast<int>((bits >> 52U) & 0x7FFU);
  std::uint64_t mant = bits & ((std::uint64_t{1} << 52U) - 1);
  if (biased == 0x7FF) {
    return reloco::unexpected(error::out_of_range); // infinity or NaN
  }
  int exp2 = biased == 0 ? -1074 : biased - 1075; // value = mant * 2^exp2
  if (biased != 0) {
    mant |= std::uint64_t{1} << 52U;
  }
  if (mant == 0) {
    return Rep{0};
  }
  const int shift = exp2 + static_cast<int>(F);
  std::uint64_t mag = 0;
  if (shift >= 0) {
    if (shift > 11 || (mant << static_cast<unsigned>(shift)) >> static_cast<unsigned>(shift) != mant) {
      return reloco::unexpected(error::out_of_range);
    }
    mag = mant << static_cast<unsigned>(shift);
  } else if (-shift <= 53) {
    const auto s = static_cast<unsigned>(-shift);
    mag = (mant >> s) + ((mant >> (s - 1)) & 1U);
  } // else below half of the last bit: 0
  if (mag > fx_limit<Rep>(negative)) {
    return reloco::unexpected(error::out_of_range);
  }
  return fx_from_magnitude<Rep>(mag, negative);
}

/** @brief The bits of the `double` nearest to @p raw with `F` fraction bits (exact up to 53 significant bits) that is
 * in the range of `Rep`. */
template <typename Rep, unsigned F> [[nodiscard]] std::uint64_t fx_to_double_bits(Rep raw) noexcept {
  bool negative = false;
  std::uint64_t mag = fx_magnitude(raw, negative);
  const std::uint64_t sign = negative ? std::uint64_t{1} << 63U : 0;
  if (mag == 0) {
    return 0;
  }
  int top = 63;
  while (((mag >> static_cast<unsigned>(top)) & 1U) == 0) {
    --top;
  }
  if (top > 52) { // round to 53 bits, half to even
    const auto s = static_cast<unsigned>(top - 52);
    const std::uint64_t rest = mag & ((std::uint64_t{1} << s) - 1);
    const std::uint64_t half = std::uint64_t{1} << (s - 1);
    mag >>= s;
    if (rest > half || (rest == half && (mag & 1U) != 0)) {
      ++mag;
    }
    if ((mag >> 53U) != 0) {
      if (!negative && top + 1 == std::numeric_limits<Rep>::digits) {
        --mag; // rounded up it would be past the largest value, and not read back
      } else {
        mag >>= 1U;
        ++top;
      }
    }
  } else {
    mag <<= static_cast<unsigned>(52 - top);
  }
  const auto biased = static_cast<std::uint64_t>(top - static_cast<int>(F) + 1023);
  return sign | (biased << 52U) | (mag & ((std::uint64_t{1} << 52U) - 1));
}

/**
 * @brief @p raw with `F` fraction bits as the shortest decimal that reads back to it (`fx_parse`), always with a
 * fraction or `.0`. Returns the text, at the end of @p buf. 64-bit integer arithmetic only.
 */
template <typename Rep, unsigned F>
[[nodiscard]] string_view fx_format(Rep raw, array<char, 48> &buf RELOCO_LIFETIMEBOUND) noexcept {
  bool negative = false;
  const std::uint64_t mag = fx_magnitude(raw, negative);
  std::uint64_t ip = F > 0 ? mag >> F : mag;
  const std::uint64_t mask = F > 0 ? (std::uint64_t{1} << F) - 1 : 0;
  // After k digits: frac * 10^k = digits * 2^F + rest, rest < 2^F. The k digits read back (rounded half away from
  // zero) when 2 * rest <= 10^k; rounded up, when 2 * (2^F - rest) < 10^k. Both are true by k = 20.
  std::uint64_t rest = mag & mask;
  array<char, 24> frac{};
  std::size_t k = 0;
  std::uint64_t pow = 1; // 10^k while it fits; past that both tests pass
  bool pow_big = false;
  while (true) {
    const std::uint64_t above = wrapping_add(mask - rest, std::uint64_t{1}); // 2^F - rest, at most 2^63
    const bool down = pow_big || rest <= pow / 2;          // 2 * rest <= 10^k (10^k is even for k > 0)
    const bool up = !down && (pow_big || above < pow / 2); // 2 * (2^F - rest) < 10^k
    if (k == 0) {
      if (rest == 0) {
        break; // an integer
      }
    } else if (down || up) {
      if (up) { // round the digits up, carrying into the integer part
        std::size_t n = k;
        while (n > 0 && frac[n - 1] == '9') {
          frac[--n] = '0';
        }
        if (n == 0) {
          ++ip;
        } else {
          ++frac[n - 1];
        }
      }
      break;
    }
    // The next digit: (rest * 10) >> F, without overflowing 64 bits.
    const std::uint64_t lo32 = (rest & 0xFFFFFFFFU) * 10U;
    const std::uint64_t hi32 = (rest >> 32U) * 10U + (lo32 >> 32U);
    const std::uint64_t lo = (hi32 << 32U) | (lo32 & 0xFFFFFFFFU);
    const std::uint64_t hi = hi32 >> 32U;
    const std::uint64_t d = F == 0 ? 0 : (hi << (64U - (F == 0 ? 1U : F))) | (lo >> F);
    frac[k++] = static_cast<char>('0' + d);
    rest = lo & mask;
    if (pow > ~std::uint64_t{0} / 10) {
      pow_big = true;
    } else {
      pow *= 10;
    }
  }
  std::size_t at = buf.size();
  if (k == 0) {
    buf[--at] = '0';
  }
  while (k > 0) {
    buf[--at] = frac[--k];
  }
  buf[--at] = '.';
  do {
    buf[--at] = static_cast<char>('0' + ip % 10);
    ip /= 10;
  } while (ip != 0);
  if (negative && mag != 0) {
    buf[--at] = '-';
  }
  RELOCO_UNSAFE("at never exceeds buf.size(): the digits were written backwards from the end of buf") {
    return string_view(buf.data() + at, buf.size() - at);
  }
}

template <typename T> [[nodiscard]] result<void> fixed_from_event(const data_event &e, T &out) noexcept {
  using Rep = typename T::rep_type;
  constexpr unsigned F = T::frac_bits;
  result<Rep> raw = reloco::unexpected(error::invalid_argument);
  switch (e.kind) {
  case data_kind::integer:
  case data_kind::unsigned_integer: {
    const bool negative = e.kind == data_kind::integer && e.as_int64() < 0;
    const std::uint64_t mag = negative ? std::uint64_t{0} - e.value : e.value;
    if (F < 64 && (mag >> (63U - F)) >> 1U != 0) { // mag << F would not fit 64 bits
      return reloco::unexpected(error::out_of_range);
    }
    const std::uint64_t scaled = mag << F;
    if (scaled > fx_limit<Rep>(negative)) {
      return reloco::unexpected(error::out_of_range);
    }
    raw = fx_from_magnitude<Rep>(scaled, negative);
    break;
  }
  case data_kind::number_text:
    raw = fx_parse<Rep, F>(e.text());
    break;
  case data_kind::float_bits:
    raw = fx_from_double_bits<Rep, F>(e.value);
    break;
  default:
    break;
  }
  if (!raw) {
    return reloco::unexpected(raw.error());
  }
  out = T::from_raw(*raw);
  return {};
}

// ---- json value -> T ----------------------------------------------------------------------------------------------

template <typename T>
result<void> from_dom(const json &j, T &v, context &c, allocator_ref mem RELOCO_LIFETIME_CAPTURE_BY(v)) noexcept;

template <typename T>
result<void> fields_from_dom(const json &j, T &v, context &c,
                             allocator_ref mem RELOCO_LIFETIME_CAPTURE_BY(v)) noexcept {
  if (!j.is_object()) {
    return reloco::unexpected(error::invalid_argument);
  }
  result<void> status{};
  reloco_json_fields(v, [&j, &c, &status, mem](string_view name, auto &m) noexcept {
    using member = std::remove_reference_t<decltype(m)>;
    auto child = j.try_at(name);
    if (!child) {
      if constexpr (is_optional<member>::value) {
        m.reset();
        return true;
      } else {
        if (missing_ok<T>()) {
          return true;
        }
        status = reloco::unexpected(error::not_found);
        c.key(name);
        return false;
      }
    }
    status = from_dom(child.value(), m, c, mem);
    if (!status) {
      c.key(name);
    }
    return static_cast<bool>(status);
  });
  return status;
}

template <typename T> result<void> from_dom(const json &j, T &v, context &c, allocator_ref mem) noexcept {
  if constexpr (std::is_same_v<T, json>) {
    const allocator_ref a = json_target(v, mem);
    auto copy = j.try_clone(a);
    if (!copy) {
      return reloco::unexpected(copy.error());
    }
    store_json(v, std::move(*copy), a);
    return {};
  } else if constexpr (has_adapter<T>::value) {
    if constexpr (has_adapter_alloc_hook<T>::value) {
      return json_adapter<T>::from_json(j, v, mem);
    } else {
      return json_adapter<T>::from_json(j, v);
    }
  } else if constexpr (has_adl_hooks<T>::value) {
    if constexpr (has_adl_alloc_hook<T>::value) {
      return from_json(j, v, mem);
    } else {
      return from_json(j, v);
    }
  } else if constexpr (has_fields<T>::value) {
    level l(c);
    if (!l.ok) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return fields_from_dom(j, v, l.c, mem);
  } else if constexpr (std::is_same_v<T, bool> || is_integer_v<T>) {
    auto r = j.get<T>();
    if (!r) {
      return reloco::unexpected(r.error());
    }
    v = *r;
    return {};
  } else if constexpr (is_fixed_point<T>::value) {
    data_event e{};
    if (j.is_number_integer()) {
      e.kind = j.type() == json_type::number_integer ? data_kind::integer : data_kind::unsigned_integer;
      if (e.kind == data_kind::integer) {
        e.value = static_cast<std::uint64_t>(j.get<std::int64_t>().value());
      } else {
        e.value = j.get<std::uint64_t>().value();
      }
    } else if (j.is_number_float()) {
      e.kind = data_kind::float_bits;
      e.value = j.float_bits().value();
    } else {
      return reloco::unexpected(error::invalid_argument);
    }
    return fixed_from_event(e, v);
  } else if constexpr (is_float_v<T>) {
#ifdef RELOCO_ENABLE_FLOAT
    auto r = j.get<double>();
    if (!r) {
      return reloco::unexpected(r.error());
    }
    v = static_cast<T>(*r);
#endif
    return {};
  } else if constexpr (std::is_enum_v<T>) {
    if constexpr (has_enum_names<T>::value) {
      auto name = j.get<string_view>();
      if (!name) {
        return reloco::unexpected(name.error());
      }
      return enum_value(*name, v) ? result<void>{} : result<void>(reloco::unexpected(error::invalid_argument));
    } else {
      auto r = j.get<std::underlying_type_t<T>>();
      if (!r) {
        return reloco::unexpected(r.error());
      }
      v = static_cast<T>(*r);
      return {};
    }
  } else if constexpr (std::is_same_v<T, string_view>) {
    auto r = j.get<string_view>();
    if (!r) {
      return reloco::unexpected(r.error());
    }
    v = *r;
    return {};
  } else if constexpr (is_string_v<T>) {
    auto r = j.get<string_view>();
    if (!r) {
      return reloco::unexpected(r.error());
    }
    if (auto rb = rebind(v, mem); !rb) {
      return rb;
    }
    v.clear();
    return v.try_append(*r);
  } else if constexpr (is_optional<T>::value) {
    if (j.is_null()) {
      v.reset();
      return {};
    }
    if (auto o = fill_optional(v, mem); !o) {
      return o;
    }
    return from_dom(j, *v, c, mem);
  } else if constexpr (is_byte_container_v<T> && !is_span<T>::value) {
    if (auto bin = j.get<span<const std::byte>>()) {
      auto out = resize_for<T, std::byte>(v, bin->size(), mem);
      if (!out) {
        return reloco::unexpected(out.error());
      }
      for (std::size_t i = 0; i < bin->size(); ++i) {
        (*out)[i] = (*bin)[i];
      }
      return {};
    }
    auto text = j.get<string_view>(); // base64url, as json_writer writes byte strings
    if (!text) {
      return reloco::unexpected(error::invalid_argument);
    }
    const std::size_t max = base64_decoded_max_size(text->size());
    if constexpr (is_fixed_array<T>::value) {
      auto n = base64_decode(*text, v.as_span(), base64_variant::url_unpadded);
      if (!n || *n != v.size()) {
        return reloco::unexpected(error::invalid_argument);
      }
      return {};
    } else {
      auto out = resize_for<T, std::byte>(v, max, mem);
      if (!out) {
        return reloco::unexpected(out.error());
      }
      auto n = base64_decode(*text, *out, base64_variant::url_unpadded);
      if (!n) {
        return reloco::unexpected(n.error());
      }
      return v.try_resize(*n);
    }
  } else if constexpr (is_map<T>::value) {
    if (!j.is_object()) {
      return reloco::unexpected(error::invalid_argument);
    }
    level l(c);
    if (!l.ok) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (auto rb = rebind(v, mem); !rb) {
      return rb;
    }
    v.clear();
    const allocator_ref elements = allocator_of(v);
    for (auto e : j.items()) {
      auto k = make<typename T::key_type>(mem, elements);
      auto m = make<typename T::mapped_type>(mem, elements);
      result<void> r = !k   ? result<void>(reloco::unexpected(k.error()))
                       : !m ? result<void>(reloco::unexpected(m.error()))
                            : result<void>{};
      if (r) {
        r = k->try_append(e.key());
      }
      if (r) {
        r = from_dom(e.value(), *m, l.c, mem);
      }
      if (r) {
        if (auto ins = v.try_insert(std::move(*k), std::move(*m)); !ins) {
          r = reloco::unexpected(ins.error());
        }
      }
      if (!r) {
        l.c.key(e.key());
        return r;
      }
    }
    return {};
  } else if constexpr (is_fixed_array<T>::value || is_sequence<T>::value) {
    if (!j.is_array()) {
      return reloco::unexpected(error::invalid_argument);
    }
    level l(c);
    if (!l.ok) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if constexpr (is_fixed_array<T>::value) {
      if (j.size() != v.size()) {
        return reloco::unexpected(error::invalid_argument);
      }
    } else {
      if (auto rb = rebind(v, mem); !rb) {
        return rb;
      }
      v.clear();
    }
    std::size_t i = 0;
    for (const json &e : j) {
      result<void> r{};
      if constexpr (is_fixed_array<T>::value) {
        r = from_dom(e, v[i], l.c, mem);
      } else {
        auto x = make<typename T::value_type>(mem, allocator_of(v));
        r = x ? from_dom(e, *x, l.c, mem) : result<void>(reloco::unexpected(x.error()));
        if (r) {
          r = v.try_push_back(std::move(*x));
        }
      }
      if (!r) {
        l.c.index(i);
        return r;
      }
      ++i;
    }
    return {};
  } else {
    static_assert(dependent_false_v<T>, "reloco: this type cannot be read from json: describe it with "
                                        "RELOCO_JSON_FIELDS, give it to_json/from_json, or specialize json_adapter");
    return {};
  }
}

// ---- T -> json value ----------------------------------------------------------------------------------------------

template <typename T> result<void> to_dom(json &out, const T &v, context &c) noexcept;

template <typename T> result<void> put(json &out, const T &v, context &c) noexcept {
  json child(out.get_allocator());
  if (auto r = to_dom(child, v, c); !r) {
    return r;
  }
  auto added = out.try_push_back(std::move(child));
  return added ? result<void>{} : result<void>(reloco::unexpected(added.error()));
}

template <typename T> result<void> put(json &out, string_view key, const T &v, context &c) noexcept {
  json child(out.get_allocator());
  if (auto r = to_dom(child, v, c); !r) {
    return r;
  }
  auto added = out.try_append(key, std::move(child));
  return added ? result<void>{} : result<void>(reloco::unexpected(added.error()));
}

template <typename T> result<void> to_dom(json &out, const T &v, context &c) noexcept {
  const allocator_ref a = out.get_allocator();
  if constexpr (std::is_same_v<T, json>) {
    auto copy = v.try_clone(a);
    if (!copy) {
      return reloco::unexpected(copy.error());
    }
    out = std::move(*copy);
    return {};
  } else if constexpr (has_adapter<T>::value) {
    return json_adapter<T>::to_json(out, v);
  } else if constexpr (has_adl_hooks<T>::value) {
    return to_json(out, v);
  } else if constexpr (has_fields<T>::value) {
    level l(c);
    if (!l.ok) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    out = json::object(a);
    result<void> status{};
    reloco_json_fields(v, [&out, &l, &status](string_view name, const auto &m) noexcept {
      status = put(out, name, m, l.c);
      return static_cast<bool>(status);
    });
    return status;
  } else if constexpr (std::is_same_v<T, bool> || is_integer_v<T>) {
    out = json(v);
    return {};
  } else if constexpr (is_fixed_point<T>::value) {
    out = json::from_float_bits(fx_to_double_bits<typename T::rep_type, T::frac_bits>(v.raw()));
    return {};
  } else if constexpr (is_float_v<T>) {
#ifdef RELOCO_ENABLE_FLOAT
    out = json(static_cast<double>(v));
#endif
    return {};
  } else if constexpr (std::is_enum_v<T>) {
    if constexpr (has_enum_names<T>::value) {
      string_view name;
      if (!enum_name(v, name)) {
        return reloco::unexpected(error::invalid_argument); // a value with no listed name
      }
      auto s = json::try_string(name, a);
      if (!s) {
        return reloco::unexpected(s.error());
      }
      out = std::move(*s);
    } else {
      out = json(static_cast<std::underlying_type_t<T>>(v));
    }
    return {};
  } else if constexpr (std::is_same_v<T, string_view> || is_string_v<T>) {
    auto s = json::try_string(as_view(v), a);
    if (!s) {
      return reloco::unexpected(s.error());
    }
    out = std::move(*s);
    return {};
  } else if constexpr (is_optional<T>::value) {
    if (!v.has_value()) {
      out = json(a);
      return {};
    }
    return to_dom(out, *v, c);
  } else if constexpr (is_byte_container_v<T>) {
    auto b = json::try_binary(bytes_of(v), a);
    if (!b) {
      return reloco::unexpected(b.error());
    }
    out = std::move(*b);
    return {};
  } else if constexpr (is_map<T>::value) {
    level l(c);
    if (!l.ok) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    out = json::object(a);
    for (const auto &e : v) {
      if (auto r = put(out, key_view(e.first), e.second, l.c); !r) {
        return r;
      }
    }
    return {};
  } else if constexpr (is_fixed_array<T>::value || is_sequence<T>::value || is_span<T>::value) {
    level l(c);
    if (!l.ok) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    out = json::array(a);
    for (const auto &e : v) {
      if (auto r = put(out, e, l.c); !r) {
        return r;
      }
    }
    return {};
  } else {
    static_assert(dependent_false_v<T>, "reloco: this type cannot be written as json: describe it with "
                                        "RELOCO_JSON_FIELDS, give it to_json/from_json, or specialize json_adapter");
    return {};
  }
}

// ---- T -> writer --------------------------------------------------------------------------------------------------

template <typename W, typename T> result<void> write(W &w, const T &v, context &c, allocator_ref mem) noexcept {
  if constexpr (std::is_same_v<T, json>) {
    return v.write(w);
  } else if constexpr (has_adapter<T>::value || has_adl_hooks<T>::value) {
    json tmp(mem); // the caller's work allocator
    if (auto r = to_dom(tmp, v, c); !r) {
      return r;
    }
    return tmp.write(w);
  } else if constexpr (has_fields<T>::value) {
    w.begin_object(reloco_json_field_count(static_cast<const T *>(nullptr)));
    result<void> status{};
    reloco_json_fields(v, [&w, &c, &status, mem](string_view name, const auto &m) noexcept {
      w.key(name);
      status = write(w, m, c, mem);
      return status && w.status();
    });
    if (!status) {
      return status;
    }
    w.end_object();
  } else if constexpr (std::is_same_v<T, bool> || is_integer_v<T>) {
    w.value(v);
  } else if constexpr (is_fixed_point<T>::value) {
    if constexpr (std::is_same_v<W, json_writer>) {
      array<char, 48> buf{};
      w.number_text(fx_format<typename T::rep_type, T::frac_bits>(v.raw(), buf));
    } else {
      w.float_bits(fx_to_double_bits<typename T::rep_type, T::frac_bits>(v.raw()));
    }
  } else if constexpr (is_float_v<T>) {
#ifdef RELOCO_ENABLE_FLOAT
    w.floating(static_cast<double>(v));
#endif
  } else if constexpr (std::is_enum_v<T>) {
    if constexpr (has_enum_names<T>::value) {
      string_view name;
      if (!enum_name(v, name)) {
        return reloco::unexpected(error::invalid_argument);
      }
      w.string(name);
    } else {
      w.value(static_cast<std::underlying_type_t<T>>(v));
    }
  } else if constexpr (std::is_same_v<T, string_view> || is_string_v<T>) {
    w.string(as_view(v));
  } else if constexpr (is_optional<T>::value) {
    if (!v.has_value()) {
      w.null();
    } else {
      return write(w, *v, c, mem);
    }
  } else if constexpr (is_byte_container_v<T>) {
    w.bytes(bytes_of(v));
  } else if constexpr (is_map<T>::value) {
    w.begin_object(v.size());
    for (const auto &e : v) {
      if (!w.status()) {
        break;
      }
      w.key(key_view(e.first));
      if (auto r = write(w, e.second, c, mem); !r) {
        return r;
      }
    }
    w.end_object();
  } else if constexpr (is_fixed_array<T>::value || is_sequence<T>::value || is_span<T>::value) {
    w.begin_array(v.size());
    for (const auto &e : v) {
      if (!w.status()) {
        break;
      }
      if (auto r = write(w, e, c, mem); !r) {
        return r;
      }
    }
    w.end_array();
  } else {
    static_assert(dependent_false_v<T>, "reloco: this type cannot be written: describe it with "
                                        "RELOCO_JSON_FIELDS, give it to_json/from_json, or specialize json_adapter");
  }
  return w.status();
}

// ---- reader -> T --------------------------------------------------------------------------------------------------

template <typename R, typename T>
result<void> read(R &r, data_event e RELOCO_LIFETIME_CAPTURE_BY(v), T &v, context &c,
                  allocator_ref mem RELOCO_LIFETIME_CAPTURE_BY(v)) noexcept;

template <typename R, typename T> result<void> read_fields(R &r, T &v, context &c, allocator_ref mem) noexcept {
  std::uint64_t seen = 0;
  for (;;) {
    auto k = r.next();
    if (!k) {
      return reloco::unexpected(k.error());
    }
    if (k->kind == data_kind::end_object) {
      break;
    }
    if (k->kind != data_kind::text) {
      return reloco::unexpected(error::unsupported_operation); // CBOR map keys must be text
    }
    auto key = event_text(r, *k, c.key_buf);
    if (!key) {
      return reloco::unexpected(key.error());
    }
    auto val = r.next();
    if (!val) {
      return reloco::unexpected(val.error());
    }
    bool matched = false;
    std::size_t index = 0;
    result<void> status{};
    reloco_json_fields(v, [&](string_view name, auto &m) noexcept {
      if (name != *key) {
        ++index;
        return true;
      }
      matched = true;
      seen |= std::uint64_t{1} << index;
      status = read(r, *val, m, c, mem);
      if (!status) {
        c.key(name);
      }
      return false;
    });
    if (!status) {
      return status;
    }
    if (!matched) {
      if (auto s = skip_value(r, *val); !s) {
        return s;
      }
    }
  }
  std::size_t index = 0;
  result<void> status{};
  reloco_json_fields(v, [&seen, &index, &status, &c](string_view name, auto &m) noexcept {
    using member = std::remove_reference_t<decltype(m)>;
    if ((seen & (std::uint64_t{1} << index++)) != 0) {
      return true;
    }
    if constexpr (is_optional<member>::value) {
      m.reset();
      return true;
    } else {
      if (missing_ok<T>()) {
        return true;
      }
      status = reloco::unexpected(error::not_found);
      c.key(name);
      return false;
    }
  });
  return status;
}

template <typename R, typename S>
result<void> read_string(R &r, const data_event &e, S &s, allocator_ref mem RELOCO_LIFETIME_CAPTURE_BY(s)) noexcept {
  if (e.kind != data_kind::text) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (!e.encoded) {
    if (auto rb = rebind(s, mem); !rb) {
      return rb;
    }
    s.clear();
    return s.try_append(e.text());
  }
  auto out = resize_for<S, char>(s, static_cast<std::size_t>(e.value), mem);
  if (!out) {
    return reloco::unexpected(out.error());
  }
  auto n = decode_text(r, e, *out);
  return n ? result<void>{} : result<void>(reloco::unexpected(n.error()));
}

template <typename R, typename T>
result<void> read(R &r, data_event e RELOCO_LIFETIME_CAPTURE_BY(v), T &v, context &c, allocator_ref mem) noexcept {
  while (e.kind == data_kind::tag) {
    auto n = r.next();
    if (!n) {
      return reloco::unexpected(n.error());
    }
    e = *n;
  }
  if constexpr (std::is_same_v<T, json>) {
    const allocator_ref a = json_target(v, mem);
    auto j = json_from_stream(r, e, a);
    if (!j) {
      return reloco::unexpected(j.error());
    }
    store_json(v, std::move(*j), a);
    return {};
  } else if constexpr (has_adapter<T>::value || has_adl_hooks<T>::value) {
    auto j = json_from_stream(r, e, mem); // a temporary, from the caller's allocator
    if (!j) {
      return reloco::unexpected(j.error());
    }
    return from_dom(*j, v, c, mem);
  } else if constexpr (has_fields<T>::value) {
    if (e.kind != data_kind::begin_object) {
      return reloco::unexpected(error::invalid_argument);
    }
    level l(c);
    if (!l.ok) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return read_fields(r, v, l.c, mem);
  } else if constexpr (std::is_same_v<T, bool>) {
    if (e.kind != data_kind::boolean) {
      return reloco::unexpected(error::invalid_argument);
    }
    v = e.boolean;
    return {};
  } else if constexpr (is_integer_v<T>) {
    return integer_from_event(e, v);
  } else if constexpr (is_fixed_point<T>::value) {
    return fixed_from_event(e, v);
  } else if constexpr (is_float_v<T>) {
#ifdef RELOCO_ENABLE_FLOAT
    switch (e.kind) {
    case data_kind::float_bits:
      v = static_cast<T>(reloco::bit_cast<double>(e.value));
      return {};
    case data_kind::integer:
      v = static_cast<T>(e.as_int64());
      return {};
    case data_kind::unsigned_integer:
      v = static_cast<T>(e.value);
      return {};
    case data_kind::number_text: {
      array<char, 64> scratch{};
      auto bits = json_parse_double(e.text(), scratch.as_span());
      if (!bits) {
        return reloco::unexpected(bits.error());
      }
      v = static_cast<T>(reloco::bit_cast<double>(*bits));
      return {};
    }
    default:
      return reloco::unexpected(error::invalid_argument);
    }
#else
    return {};
#endif
  } else if constexpr (std::is_enum_v<T>) {
    if constexpr (has_enum_names<T>::value) {
      if (e.kind != data_kind::text) {
        return reloco::unexpected(error::invalid_argument);
      }
      auto name = event_text(r, e, c.key_buf);
      if (!name) {
        return reloco::unexpected(name.error());
      }
      return enum_value(*name, v) ? result<void>{} : result<void>(reloco::unexpected(error::invalid_argument));
    } else {
      std::underlying_type_t<T> u{};
      if (auto s = integer_from_event(e, u); !s) {
        return s;
      }
      v = static_cast<T>(u);
      return {};
    }
  } else if constexpr (std::is_same_v<T, string_view>) {
    if (e.kind != data_kind::text) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (e.encoded) {
      return reloco::unexpected(error::unsupported_operation); // nothing to view: use a string member
    }
    v = e.text();
    return {};
  } else if constexpr (is_string_v<T>) {
    return read_string(r, e, v, mem);
  } else if constexpr (is_optional<T>::value) {
    if (e.kind == data_kind::null || e.kind == data_kind::undefined) {
      v.reset();
      return {};
    }
    if (auto o = fill_optional(v, mem); !o) {
      return o;
    }
    return read(r, e, *v, c, mem);
  } else if constexpr (is_byte_container_v<T> && !is_span<T>::value) {
    if (e.kind == data_kind::bytes) {
      auto out = resize_for<T, std::byte>(v, static_cast<std::size_t>(e.value), mem);
      if (!out) {
        return reloco::unexpected(out.error());
      }
      auto n = cbor_reader::decode_string(e, *out);
      return n ? result<void>{} : result<void>(reloco::unexpected(n.error()));
    }
    if (e.kind != data_kind::text || e.encoded) {
      return reloco::unexpected(error::invalid_argument);
    }
    const string_view text = e.text(); // base64url
    if constexpr (is_fixed_array<T>::value) {
      auto n = base64_decode(text, v.as_span(), base64_variant::url_unpadded);
      return n && *n == v.size() ? result<void>{} : result<void>(reloco::unexpected(error::invalid_argument));
    } else {
      auto out = resize_for<T, std::byte>(v, base64_decoded_max_size(text.size()), mem);
      if (!out) {
        return reloco::unexpected(out.error());
      }
      auto n = base64_decode(text, *out, base64_variant::url_unpadded);
      if (!n) {
        return reloco::unexpected(n.error());
      }
      return v.try_resize(*n);
    }
  } else if constexpr (is_map<T>::value) {
    if (e.kind != data_kind::begin_object) {
      return reloco::unexpected(error::invalid_argument);
    }
    level l(c);
    if (!l.ok) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (auto rb = rebind(v, mem); !rb) {
      return rb;
    }
    v.clear();
    const allocator_ref elements = allocator_of(v);
    for (;;) {
      auto k = r.next();
      if (!k) {
        return reloco::unexpected(k.error());
      }
      if (k->kind == data_kind::end_object) {
        return {};
      }
      auto key = make<typename T::key_type>(mem, elements);
      if (!key) {
        return reloco::unexpected(key.error());
      }
      auto m = make<typename T::mapped_type>(mem, elements);
      if (!m) {
        return reloco::unexpected(m.error());
      }
      if (auto s = read_string(r, *k, *key, mem); !s) {
        return reloco::unexpected(k->kind == data_kind::text ? s.error() : error::unsupported_operation);
      }
      auto val = r.next();
      if (!val) {
        return reloco::unexpected(val.error());
      }
      if (auto s = read(r, *val, *m, l.c, mem); !s) {
        l.c.key(as_view(*key));
        return s;
      }
      // The insert consumes the key, so a decoded (escaped) key is recorded first, in case it fails; a plain key's
      // text stays in the reader's input.
      if (k->encoded) {
        l.c.key(as_view(*key));
      }
      if (auto ins = v.try_insert(std::move(*key), std::move(*m)); !ins) {
        if (!k->encoded) {
          l.c.key(k->text());
        }
        return reloco::unexpected(ins.error());
      }
      if (k->encoded) {
        l.c.forget();
      }
    }
  } else if constexpr (is_fixed_array<T>::value || is_sequence<T>::value) {
    if (e.kind != data_kind::begin_array) {
      return reloco::unexpected(error::invalid_argument);
    }
    level l(c);
    if (!l.ok) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if constexpr (!is_fixed_array<T>::value) {
      if (auto rb = rebind(v, mem); !rb) {
        return rb;
      }
      v.clear();
    }
    for (std::size_t i = 0;; ++i) {
      auto x = r.next();
      if (!x) {
        return reloco::unexpected(x.error());
      }
      if (x->kind == data_kind::end_array) {
        if constexpr (is_fixed_array<T>::value) {
          if (i != v.size()) {
            return reloco::unexpected(error::invalid_argument);
          }
        }
        return {};
      }
      result<void> s{};
      if constexpr (is_fixed_array<T>::value) {
        if (i >= v.size()) {
          return reloco::unexpected(error::invalid_argument);
        }
        s = read(r, *x, v[i], l.c, mem);
      } else {
        auto item = make<typename T::value_type>(mem, allocator_of(v));
        if (!item) {
          return reloco::unexpected(item.error());
        }
        s = read(r, *x, *item, l.c, mem);
        if (s) {
          s = v.try_push_back(std::move(*item));
        }
      }
      if (!s) {
        l.c.index(i);
        return s;
      }
    }
  } else {
    static_assert(dependent_false_v<T>, "reloco: this type cannot be read: describe it with "
                                        "RELOCO_JSON_FIELDS, give it to_json/from_json, or specialize json_adapter");
    return {};
  }
}

} // namespace detail::json_ser

// ---- json members -------------------------------------------------------------------------------------------------

namespace detail::json_ser {

template <typename T>
[[nodiscard]] result<void> get_into(const json &j, T &out, optional<data_path &> where, allocator_ref a) noexcept {
  if (where) {
    where->clear();
  }
  context c;
  c.path = where;
  return from_dom(j, out, c, a);
}

template <typename T>
[[nodiscard]] result<T> get_value(const json &j, optional<data_path &> where, allocator_ref a) noexcept {
  auto out = make<T>(a, allocator_ref());
  if (!out) {
    return out;
  }
  if (auto r = get_into(j, *out, where, a); !r) {
    return reloco::unexpected(r.error());
  }
  return out;
}

} // namespace detail::json_ser

template <typename T> result<json> json::try_from(const T &v, allocator_ref alloc) noexcept {
  json out(alloc);
  detail::json_ser::context c;
  if (auto r = detail::json_ser::to_dom(out, v, c); !r) {
    return reloco::unexpected(r.error());
  }
  return out;
}

template <typename T> result<T> json::get(allocator_ref alloc) const & noexcept {
  return detail::json_ser::get_value<T>(*this, nullopt, alloc);
}

template <typename T> result<T> json::get(data_path &where, allocator_ref alloc) const & noexcept {
  return detail::json_ser::get_value<T>(*this, where, alloc);
}

template <typename T> result<void> json::get_to(T &out, allocator_ref alloc) const & noexcept {
  return detail::json_ser::get_into(*this, out, nullopt, alloc);
}

template <typename T> result<void> json::get_to(T &out, data_path &where, allocator_ref alloc) const & noexcept {
  return detail::json_ser::get_into(*this, out, where, alloc);
}

// ---- streams ------------------------------------------------------------------------------------------------------

/**
 * @brief Writes @p v to a `json_writer`, `cbor_writer` or `msgpack_writer`; returns the writer's status. @p work is for
 * the temporary `json` of a type with only `to_json`/`from_json` hooks.
 */
template <typename W, typename T>
[[nodiscard]] result<void> write_data(W &w, const T &v, allocator_ref work = default_allocator()) noexcept {
  detail::json_ser::context c;
  if (auto r = detail::json_ser::write(w, v, c, work); !r) {
    return r;
  }
  return w.status();
}

namespace detail::json_ser {

template <typename R, typename T>
[[nodiscard]] result<void> read_top(R &r, T &v, optional<data_path &> where,
                                    allocator_ref a RELOCO_LIFETIME_CAPTURE_BY(v)) noexcept {
  if (where) {
    where->clear();
  }
  context c;
  c.path = where;
  auto e = r.next();
  if (!e) {
    return reloco::unexpected(e.error());
  }
  return read(r, *e, v, c, a);
}

template <typename T>
[[nodiscard]] result<void> read_json_text(string_view text RELOCO_LIFETIME_CAPTURE_BY(v), T &v,
                                          optional<data_path &> where,
                                          allocator_ref a RELOCO_LIFETIME_CAPTURE_BY(v)) noexcept {
  json_reader r(text);
  if (auto s = read_top(r, v, where, a); !s) {
    return s;
  }
  auto end = r.next(); // only whitespace may follow
  return end ? result<void>{} : result<void>(reloco::unexpected(end.error()));
}

/** @brief With a `cbor_reader` or a `msgpack_reader`. */
template <typename R, typename T>
[[nodiscard]] result<void> read_item(span<const std::byte> bytes RELOCO_LIFETIME_CAPTURE_BY(v), T &v,
                                     optional<data_path &> where,
                                     allocator_ref a RELOCO_LIFETIME_CAPTURE_BY(v)) noexcept {
  R r(bytes);
  if (auto s = read_top(r, v, where, a); !s) {
    return s;
  }
  return r.consumed() == bytes.size() ? result<void>{} : result<void>(reloco::unexpected(error::bad_message));
}

} // namespace detail::json_ser

/**
 * @brief Reads the next value from a `json_reader`, `cbor_reader` or `msgpack_reader` into @p v. Everything the read
 * allocates in @p v comes from @p alloc (see the file comment).
 */
template <typename R, typename T>
[[nodiscard]] result<void> read_data(R &r, T &v,
                                     allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(v) = default_allocator()) noexcept {
  return detail::json_ser::read_top(r, v, nullopt, alloc);
}
/** @brief `read_data`, recording in @p where the JSON Pointer of a failure. */
template <typename R, typename T>
[[nodiscard]] result<void> read_data(R &r, T &v, data_path &where,
                                     allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(v) = default_allocator()) noexcept {
  return detail::json_ser::read_top(r, v, where, alloc);
}

/** @brief Reads the JSON document @p text into @p v (nothing but whitespace may follow). */
template <typename T>
[[nodiscard]] result<void> read_json(string_view text RELOCO_LIFETIME_CAPTURE_BY(v), T &v,
                                     allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(v) = default_allocator()) noexcept {
  return detail::json_ser::read_json_text(text, v, nullopt, alloc);
}
template <typename T>
[[nodiscard]] result<void> read_json(string_view text RELOCO_LIFETIME_CAPTURE_BY(v), T &v, data_path &where,
                                     allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(v) = default_allocator()) noexcept {
  return detail::json_ser::read_json_text(text, v, where, alloc);
}

/** @brief Reads the single CBOR item @p bytes into @p v (trailing bytes are `error::bad_message`). */
template <typename T>
[[nodiscard]] result<void> read_cbor(span<const std::byte> bytes RELOCO_LIFETIME_CAPTURE_BY(v), T &v,
                                     allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(v) = default_allocator()) noexcept {
  return detail::json_ser::read_item<cbor_reader>(bytes, v, nullopt, alloc);
}
template <typename T>
[[nodiscard]] result<void> read_cbor(span<const std::byte> bytes RELOCO_LIFETIME_CAPTURE_BY(v), T &v, data_path &where,
                                     allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(v) = default_allocator()) noexcept {
  return detail::json_ser::read_item<cbor_reader>(bytes, v, where, alloc);
}

/** @brief Reads the single MessagePack item @p bytes into @p v (trailing bytes are `error::bad_message`). */
template <typename T>
[[nodiscard]] result<void>
read_msgpack(span<const std::byte> bytes RELOCO_LIFETIME_CAPTURE_BY(v), T &v,
             allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(v) = default_allocator()) noexcept {
  return detail::json_ser::read_item<msgpack_reader>(bytes, v, nullopt, alloc);
}
template <typename T>
[[nodiscard]] result<void>
read_msgpack(span<const std::byte> bytes RELOCO_LIFETIME_CAPTURE_BY(v), T &v, data_path &where,
             allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(v) = default_allocator()) noexcept {
  return detail::json_ser::read_item<msgpack_reader>(bytes, v, where, alloc);
}

/** @brief Writes @p v as JSON text into @p out; returns its length. @p work: see `write_data`. */
template <typename T>
[[nodiscard]] result<std::size_t> write_json(const T &v, span<char> out, int indent = -1,
                                             allocator_ref work = default_allocator()) noexcept {
  buffer_sink sink(out.as_writable_bytes());
  json_writer w(sink, indent);
  if (auto r = write_data(w, v, work); !r) {
    return reloco::unexpected(r.error());
  }
  if (auto r = w.finish(); !r) {
    return reloco::unexpected(r.error());
  }
  return sink.size();
}

/** @brief Appends @p v as JSON text to @p out. @p work: see `write_data`. */
template <typename T>
[[nodiscard]] result<void> write_json(const T &v, string &out, int indent = -1,
                                      allocator_ref work = default_allocator()) noexcept {
  string_sink sink(out);
  json_writer w(sink, indent);
  if (auto r = write_data(w, v, work); !r) {
    return r;
  }
  return w.finish();
}

/** @brief Writes @p v as CBOR into @p out; returns its length. @p work: see `write_data`. */
template <typename T>
[[nodiscard]] result<std::size_t> write_cbor(const T &v, span<std::byte> out,
                                             allocator_ref work = default_allocator()) noexcept {
  buffer_sink sink(out);
  cbor_writer w(sink);
  if (auto r = write_data(w, v, work); !r) {
    return reloco::unexpected(r.error());
  }
  if (auto r = w.finish(); !r) {
    return reloco::unexpected(r.error());
  }
  return sink.size();
}

/** @brief Writes @p v as MessagePack into @p out; returns its length. @p work: see `write_data`. */
template <typename T>
[[nodiscard]] result<std::size_t> write_msgpack(const T &v, span<std::byte> out,
                                                allocator_ref work = default_allocator()) noexcept {
  buffer_sink sink(out);
  msgpack_writer w(sink);
  if (auto r = write_data(w, v, work); !r) {
    return reloco::unexpected(r.error());
  }
  if (auto r = w.finish(); !r) {
    return reloco::unexpected(r.error());
  }
  return sink.size();
}

} // namespace reloco
