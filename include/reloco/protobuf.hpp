// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file protobuf.hpp
 * @brief Protocol Buffers, by a list of the fields of your own types; there is no `.proto` compiler and no reflection.
 *
 * @code
 * struct point { std::int32_t x = 0; std::int32_t y = 0; };
 * RELOCO_PROTO_FIELDS(point, (1, x), (2, y))
 *
 * struct route {                                         // message route { string name = 1; repeated point stops = 2;
 *   reloco::string name;                                 //                 sint32 height = 3; }
 *   reloco::vector<point> stops;
 *   reloco::proto_sint<std::int32_t> height;
 * };
 * RELOCO_PROTO_FIELDS(route, (1, name), (2, stops), (3, height))
 *
 * auto size = reloco::proto_size(r);                     // to have room for it
 * auto n = reloco::write_proto(r, buffer);               // result<std::size_t>
 * auto ok = reloco::read_proto(bytes, r, alloc);         // result<void>
 * @endcode
 *
 * | Member                                   | In the `.proto` file                                          |
 * |------------------------------------------|---------------------------------------------------------------|
 * | `bool`, integers, enumerations           | `bool`, `int32`, `int64`, `uint32`, `uint64`, `enum`          |
 * | `proto_sint<T>`                          | `sint32`, `sint64`: shorter for negative numbers              |
 * | `proto_fixed<T>`                         | `fixed32`, `fixed64`, `sfixed32`, `sfixed64`                  |
 * | `proto_float`, `proto_double`            | `float`, `double`, as their bits, so without an FPU           |
 * | `string`, `inline_string`, `string_view` | `string`; must be UTF-8                                       |
 * | `vector<std::byte>`, `span<const byte>`  | `bytes`                                                       |
 * | a type with `RELOCO_PROTO_FIELDS`        | a message                                                     |
 * | `optional<T>`                            | `optional`; one that is not there is not written              |
 * | `vector<T>`                              | `repeated`; numbers are packed, and read either way           |
 *
 * - As in proto3, a member that is zero or empty is not written, and one that is missing keeps the value it has: read
 *   into a new object. Fields that are not in the list are skipped.
 * - `string_view` and `span` members refer to the bytes that were read. The others allocate from `alloc`.
 * - The messages within a message are as deep as your types say, whatever the bytes are, so nobody can make this use
 * more stack. For the same reason a type cannot contain itself.
 * - `proto_reader` and `proto_writer` do the same by hand, for a message that fits no type.
 * - Not here: `map` (use a `vector` of a type with the fields 1 and 2, which is the same on the wire), `oneof` (use
 *   several `optional`s), and groups.
 */

#include "allocator.hpp"
#include "array.hpp"
#include "construction_helpers.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "inline_string.hpp"
#include "json_serialize.hpp" // for the macro that goes through a list
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#define RELOCO_PROTO_FIELD_CALL_2(number, member) f(std::uint32_t{number}, self.member)
#define RELOCO_PROTO_FIELD_CALL(pair) RELOCO_JSON_EXPAND(RELOCO_PROTO_FIELD_CALL_2 pair)
#define RELOCO_PROTO_DESCRIBE(prefix, Type, ...)                                                                       \
  template <typename F> prefix bool reloco_proto_fields(Type &self, F &&f) noexcept {                                  \
    return RELOCO_JSON_FOR_EACH(RELOCO_PROTO_FIELD_CALL, __VA_ARGS__);                                                 \
  }                                                                                                                    \
  template <typename F> prefix bool reloco_proto_fields(const Type &self, F &&f) noexcept {                            \
    return RELOCO_JSON_FOR_EACH(RELOCO_PROTO_FIELD_CALL, __VA_ARGS__);                                                 \
  }

/** @brief Makes @p Type a message, with a `(number, member)` for each field; up to 64. Use at namespace scope. */
#define RELOCO_PROTO_FIELDS(Type, ...) RELOCO_PROTO_DESCRIBE(inline, Type, __VA_ARGS__)
/** @brief The same inside the class body, so private members can be listed. */
#define RELOCO_PROTO_FIELDS_INTRUSIVE(Type, ...) RELOCO_PROTO_DESCRIBE(friend, Type, __VA_ARGS__)

namespace reloco {

/** @brief A `sint32` or `sint64`. */
template <typename T> struct proto_sint {
  static_assert(std::is_signed_v<T> && (sizeof(T) == 4 || sizeof(T) == 8), "proto_sint: 32 or 64 bits, signed");
  T value{0};
  friend bool operator==(proto_sint a, proto_sint b) noexcept { return a.value == b.value; }
  friend bool operator!=(proto_sint a, proto_sint b) noexcept { return a.value != b.value; }
};
/** @brief A `fixed32`, `fixed64`, `sfixed32` or `sfixed64`. */
template <typename T> struct proto_fixed {
  static_assert(std::is_integral_v<T> && (sizeof(T) == 4 || sizeof(T) == 8), "proto_fixed: 32 or 64 bits");
  T value{0};
  friend bool operator==(proto_fixed a, proto_fixed b) noexcept { return a.value == b.value; }
  friend bool operator!=(proto_fixed a, proto_fixed b) noexcept { return a.value != b.value; }
};
/** @brief A `float`, as its 32 bits. */
struct proto_float {
  std::uint32_t bits{0};
  friend bool operator==(proto_float a, proto_float b) noexcept { return a.bits == b.bits; }
  friend bool operator!=(proto_float a, proto_float b) noexcept { return a.bits != b.bits; }
};
/** @brief A `double`, as its 64 bits. */
struct proto_double {
  std::uint64_t bits{0};
  friend bool operator==(proto_double a, proto_double b) noexcept { return a.bits == b.bits; }
  friend bool operator!=(proto_double a, proto_double b) noexcept { return a.bits != b.bits; }
};

/** @brief How the value of a field is written. */
enum class proto_wire : std::uint8_t { varint = 0, fixed64 = 1, bytes = 2, fixed32 = 5 };

/** @brief A field that was read. */
struct RELOCO_POINTER proto_field {
  std::uint32_t number{0};
  proto_wire wire{proto_wire::varint};
  std::uint64_t value{0};        ///< Unless `wire` is `bytes`.
  span<const std::byte> bytes{}; ///< A string, bytes, a message, or packed numbers.
};

/** @brief Reads one field after the other. */
class RELOCO_POINTER proto_reader {
public:
  explicit proto_reader(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : rest_(in) {}

  /** @brief The next field; nothing at the end. `bad_message` for what is none, groups included. */
  [[nodiscard]] result<optional<proto_field>> next() noexcept {
    if (rest_.empty()) {
      return optional<proto_field>();
    }
    const auto key = varint();
    if (!key) {
      return reloco::unexpected(key.error());
    }
    proto_field f;
    f.number = static_cast<std::uint32_t>(*key >> 3U);
    f.wire = static_cast<proto_wire>(*key & 7U);
    if (*key >> 3U == 0 || *key >> 32U != 0) {
      return reloco::unexpected(error::bad_message);
    }
    result<std::uint64_t> v = std::uint64_t{0};
    switch (f.wire) {
    case proto_wire::fixed64:
      v = fixed(8);
      break;
    case proto_wire::fixed32:
      v = fixed(4);
      break;
    case proto_wire::varint:
    case proto_wire::bytes:
      v = varint();
      break;
    default:
      v = reloco::unexpected(error::bad_message);
    }
    if (!v) {
      return reloco::unexpected(v.error());
    }
    f.value = *v;
    if (f.wire == proto_wire::bytes) {
      if (*v > rest_.size()) {
        return reloco::unexpected(error::bad_message);
      }
      f.bytes = rest_.first(static_cast<std::size_t>(*v));
      rest_ = rest_.subspan(static_cast<std::size_t>(*v));
      f.value = 0;
    }
    return optional<proto_field>(f);
  }

  /** @brief The next number of a packed field; check `at_end` first. */
  [[nodiscard]] result<std::uint64_t> varint() noexcept {
    std::uint64_t out = 0;
    for (std::size_t i = 0; i < 10 && i < rest_.size(); ++i) {
      const auto b = std::to_integer<std::uint64_t>(rest_[i]);
      if (i == 9 && b > 1) {
        break;
      }
      out |= (b & 0x7FU) << (7U * i);
      if (b < 0x80) {
        rest_ = rest_.subspan(i + 1U);
        return out;
      }
    }
    return reloco::unexpected(error::bad_message);
  }
  /** @brief The next @p size bytes as a number: 4 or 8. */
  [[nodiscard]] result<std::uint64_t> fixed(std::size_t size) noexcept {
    if (rest_.size() < size) {
      return reloco::unexpected(error::bad_message);
    }
    std::uint64_t out = 0;
    for (std::size_t i = 0; i < size; ++i) {
      out |= std::to_integer<std::uint64_t>(rest_[i]) << (8U * i);
    }
    rest_ = rest_.subspan(size);
    return out;
  }
  [[nodiscard]] bool at_end() const noexcept { return rest_.empty(); }

private:
  span<const std::byte> rest_;
};

/** @brief How many bytes a number takes. */
[[nodiscard]] constexpr std::size_t proto_varint_size(std::uint64_t v) noexcept {
  std::size_t n = 1;
  while (v >= 0x80) {
    v >>= 7U;
    ++n;
  }
  return n;
}
[[nodiscard]] constexpr std::uint64_t proto_zigzag(std::int64_t v) noexcept {
  return static_cast<std::uint64_t>(v) << 1U ^ (v < 0 ? ~std::uint64_t{0} : std::uint64_t{0});
}
[[nodiscard]] constexpr std::int64_t proto_unzigzag(std::uint64_t v) noexcept {
  return static_cast<std::int64_t>(v >> 1U ^ (std::uint64_t{0} - (v & 1U)));
}

/** @brief Writes one field after the other. The first error is kept: `finish` gives it. */
class RELOCO_POINTER proto_writer {
public:
  explicit proto_writer(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  void number(std::uint32_t field, std::uint64_t v) noexcept {
    key(field, proto_wire::varint);
    varint(v);
  }
  void fixed32(std::uint32_t field, std::uint32_t v) noexcept {
    key(field, proto_wire::fixed32);
    fixed(v, 4);
  }
  void fixed64(std::uint32_t field, std::uint64_t v) noexcept {
    key(field, proto_wire::fixed64);
    fixed(v, 8);
  }
  void bytes(std::uint32_t field, span<const std::byte> v) noexcept {
    begin_bytes(field, v.size());
    raw(v);
  }
  void text(std::uint32_t field, string_view v) noexcept { bytes(field, v.as_bytes()); }
  /** @brief Says that a message or packed numbers follow, of @p size bytes. */
  void begin_bytes(std::uint32_t field, std::size_t size) noexcept {
    key(field, proto_wire::bytes);
    varint(size);
  }

  // Without a key: packed numbers.
  void varint(std::uint64_t v) noexcept {
    while (v >= 0x80) {
      put(static_cast<unsigned>(v & 0x7FU) | 0x80U);
      v >>= 7U;
    }
    put(static_cast<unsigned>(v));
  }
  void fixed(std::uint64_t v, std::size_t size) noexcept {
    for (std::size_t i = 0; i < size; ++i) {
      put(static_cast<unsigned>(v >> (8U * i) & 0xFFU));
    }
  }
  void raw(span<const std::byte> v) noexcept {
    if (v.size() > out_.size() - at_) {
      full_ = true;
      return;
    }
    out_.subspan(at_, v.size()).copy_from(v);
    at_ += v.size();
  }

  /** @brief How much was written, or `capacity_exceeded`. */
  [[nodiscard]] result<std::size_t> finish() const noexcept {
    return full_ ? result<std::size_t>(reloco::unexpected(error::capacity_exceeded)) : result<std::size_t>(at_);
  }

private:
  void key(std::uint32_t field, proto_wire w) noexcept {
    varint(std::uint64_t{field} << 3U | static_cast<unsigned>(w));
  }
  void put(unsigned v) noexcept {
    if (at_ == out_.size()) {
      full_ = true;
      return;
    }
    out_[at_] = static_cast<std::byte>(v);
    ++at_;
  }

  span<std::byte> out_;
  std::size_t at_{0};
  bool full_{false};
};

namespace detail::proto {

struct accept_all {
  template <typename T> bool operator()(std::uint32_t, T &) const noexcept { return true; }
};
template <typename T, typename = void> struct is_message : std::false_type {};
template <typename T>
struct is_message<T, std::void_t<decltype(reloco_proto_fields(std::declval<T &>(), std::declval<accept_all>()))>>
    : std::true_type {};

/** @brief How a type is written: `wire`, `packs`, and for numbers `to` and `from`. */
template <typename T, typename = void> struct codec {
  static_assert(is_message<T>::value,
                "protobuf: this type needs RELOCO_PROTO_FIELDS, or another one (see protobuf.hpp)");
  static constexpr proto_wire wire = proto_wire::bytes;
};
template <typename T> struct codec<T, std::enable_if_t<std::is_integral_v<T> || std::is_enum_v<T>>> {
  static constexpr proto_wire wire = proto_wire::varint;
  [[nodiscard]] static constexpr std::uint64_t to(T v) noexcept {
    if constexpr (std::is_enum_v<T>) {
      return static_cast<std::uint64_t>(static_cast<std::int64_t>(v));
    } else if constexpr (std::is_signed_v<T>) {
      return static_cast<std::uint64_t>(std::int64_t{v});
    } else {
      return v;
    }
  }
  [[nodiscard]] static constexpr T from(std::uint64_t v) noexcept { // longer numbers are cut, as the format has it
    if constexpr (std::is_same_v<T, bool>) {
      return v != 0;
    } else {
      return static_cast<T>(v);
    }
  }
};
template <typename T> struct codec<proto_sint<T>> {
  static constexpr proto_wire wire = proto_wire::varint;
  [[nodiscard]] static constexpr std::uint64_t to(proto_sint<T> v) noexcept { return proto_zigzag(v.value); }
  [[nodiscard]] static constexpr proto_sint<T> from(std::uint64_t v) noexcept {
    return {static_cast<T>(proto_unzigzag(sizeof(T) == 4 ? v & 0xFFFFFFFFU : v))};
  }
};
template <typename T> struct codec<proto_fixed<T>> {
  static constexpr proto_wire wire = sizeof(T) == 4 ? proto_wire::fixed32 : proto_wire::fixed64;
  [[nodiscard]] static constexpr std::uint64_t to(proto_fixed<T> v) noexcept {
    return static_cast<std::make_unsigned_t<T>>(v.value);
  }
  [[nodiscard]] static constexpr proto_fixed<T> from(std::uint64_t v) noexcept { return {static_cast<T>(v)}; }
};
template <> struct codec<proto_float> {
  static constexpr proto_wire wire = proto_wire::fixed32;
  [[nodiscard]] static constexpr std::uint64_t to(proto_float v) noexcept { return v.bits; }
  [[nodiscard]] static constexpr proto_float from(std::uint64_t v) noexcept { return {static_cast<std::uint32_t>(v)}; }
};
template <> struct codec<proto_double> {
  static constexpr proto_wire wire = proto_wire::fixed64;
  [[nodiscard]] static constexpr std::uint64_t to(proto_double v) noexcept { return v.bits; }
  [[nodiscard]] static constexpr proto_double from(std::uint64_t v) noexcept { return {v}; }
};
template <> struct codec<string> {
  static constexpr proto_wire wire = proto_wire::bytes;
};
template <> struct codec<string_view> {
  static constexpr proto_wire wire = proto_wire::bytes;
};
template <std::size_t N> struct codec<inline_string<N>> {
  static constexpr proto_wire wire = proto_wire::bytes;
};
template <> struct codec<vector<std::byte>> {
  static constexpr proto_wire wire = proto_wire::bytes;
};
template <> struct codec<span<const std::byte>> {
  static constexpr proto_wire wire = proto_wire::bytes;
};

template <typename T> struct is_text : std::false_type {};
template <> struct is_text<string> : std::true_type {};
template <> struct is_text<string_view> : std::true_type {};
template <std::size_t N> struct is_text<inline_string<N>> : std::true_type {};
template <typename T>
inline constexpr bool is_blob_v = std::is_same_v<T, vector<std::byte>> || std::is_same_v<T, span<const std::byte>>;
template <typename T> struct repeated : std::false_type {};
template <typename T> struct repeated<vector<T>> : std::negation<std::is_same<T, std::byte>> {
  using item = T;
};
template <typename T> struct maybe : std::false_type {};
template <typename T> struct maybe<optional<T>> : std::true_type {
  using item = T;
};

// ---- sizes and writing: the same walk, once with a counter and once with the writer ----

[[nodiscard]] constexpr std::size_t key_size(std::uint32_t field) noexcept {
  return proto_varint_size(std::uint64_t{field} << 3U);
}
[[nodiscard]] constexpr std::size_t number_size(proto_wire w, std::uint64_t v) noexcept {
  return w == proto_wire::fixed32 ? 4 : w == proto_wire::fixed64 ? 8 : proto_varint_size(v);
}

template <typename T> [[nodiscard]] std::size_t message_size(const T &v) noexcept;
template <typename T> void write_message(proto_writer &w, const T &v) noexcept;

template <typename T> [[nodiscard]] span<const std::byte> blob_of(const T &v RELOCO_LIFETIMEBOUND) noexcept {
  if constexpr (std::is_same_v<T, string_view>) {
    return v.as_bytes();
  } else if constexpr (is_text<T>::value) {
    return v.view().as_bytes();
  } else {
    return span<const std::byte>(v);
  }
}
/** @brief The size of the value, without its key. */
template <typename T> [[nodiscard]] std::size_t value_size(const T &v) noexcept {
  if constexpr (codec<T>::wire != proto_wire::bytes) {
    return number_size(codec<T>::wire, codec<T>::to(v));
  } else {
    std::size_t n = 0;
    if constexpr (is_message<T>::value) {
      n = message_size(v);
    } else {
      n = blob_of(v).size();
    }
    return proto_varint_size(n) + n;
  }
}
template <typename T> void write_value(proto_writer &w, std::uint32_t field, const T &v) noexcept {
  if constexpr (codec<T>::wire == proto_wire::varint) {
    w.number(field, codec<T>::to(v));
  } else if constexpr (codec<T>::wire == proto_wire::fixed32) {
    w.fixed32(field, static_cast<std::uint32_t>(codec<T>::to(v)));
  } else if constexpr (codec<T>::wire == proto_wire::fixed64) {
    w.fixed64(field, codec<T>::to(v));
  } else if constexpr (is_message<T>::value) {
    w.begin_bytes(field, message_size(v));
    write_message(w, v);
  } else {
    w.bytes(field, blob_of(v));
  }
}
template <typename T> [[nodiscard]] std::size_t packed_size(const vector<T> &all) noexcept {
  std::size_t n = 0;
  for (std::size_t i = 0; i < all.size(); ++i) {
    n += number_size(codec<T>::wire, codec<T>::to(all[i]));
  }
  return n;
}
/** @brief Whether proto3 leaves the member out. */
template <typename T> [[nodiscard]] bool is_default(const T &v) noexcept {
  if constexpr (codec<T>::wire != proto_wire::bytes) {
    return codec<T>::to(v) == 0;
  } else if constexpr (is_message<T>::value) {
    return message_size(v) == 0;
  } else {
    return blob_of(v).empty();
  }
}

template <typename T> [[nodiscard]] std::size_t field_size(std::uint32_t field, const T &v) noexcept {
  if constexpr (maybe<T>::value) {
    return v.has_value() ? key_size(field) + value_size(*v) : 0;
  } else if constexpr (repeated<T>::value) {
    using item = typename repeated<T>::item;
    if constexpr (codec<item>::wire != proto_wire::bytes) {
      const std::size_t n = packed_size(v);
      return n == 0 ? 0 : key_size(field) + proto_varint_size(n) + n;
    } else {
      std::size_t n = 0;
      for (std::size_t i = 0; i < v.size(); ++i) {
        n += key_size(field) + value_size(v[i]);
      }
      return n;
    }
  } else {
    return is_default(v) ? 0 : key_size(field) + value_size(v);
  }
}
template <typename T> void write_field(proto_writer &w, std::uint32_t field, const T &v) noexcept {
  if constexpr (maybe<T>::value) {
    if (v.has_value()) {
      write_value(w, field, *v);
    }
  } else if constexpr (repeated<T>::value) {
    using item = typename repeated<T>::item;
    if constexpr (codec<item>::wire != proto_wire::bytes) {
      if (v.empty()) {
        return;
      }
      w.begin_bytes(field, packed_size(v));
      for (std::size_t i = 0; i < v.size(); ++i) {
        const std::uint64_t n = codec<item>::to(v[i]);
        if constexpr (codec<item>::wire == proto_wire::varint) {
          w.varint(n);
        } else {
          w.fixed(n, codec<item>::wire == proto_wire::fixed32 ? 4 : 8);
        }
      }
    } else {
      for (std::size_t i = 0; i < v.size(); ++i) {
        write_value(w, field, v[i]);
      }
    }
  } else if (!is_default(v)) {
    write_value(w, field, v);
  }
}
template <typename T> std::size_t message_size(const T &v) noexcept {
  std::size_t n = 0;
  (void)reloco_proto_fields(v, [&n](std::uint32_t field, const auto &member) noexcept {
    n += field_size(field, member);
    return true;
  });
  return n;
}
template <typename T> void write_message(proto_writer &w, const T &v) noexcept {
  (void)reloco_proto_fields(v, [&w](std::uint32_t field, const auto &member) noexcept {
    write_field(w, field, member);
    return true;
  });
}

// ---- reading ----

template <typename T>
[[nodiscard]] result<void> read_message(span<const std::byte> in RELOCO_LIFETIME_CAPTURE_BY(out), T &out,
                                        allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(out)) noexcept;

template <typename T>
[[nodiscard]] result<void> read_value(const proto_field &f RELOCO_LIFETIME_CAPTURE_BY(out), T &out,
                                      allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(out)) noexcept {
  if (f.wire != codec<T>::wire) {
    return reloco::unexpected(error::bad_message);
  }
  if constexpr (codec<T>::wire != proto_wire::bytes) {
    out = codec<T>::from(f.value);
    return {};
  } else if constexpr (is_message<T>::value) {
    return read_message(f.bytes, out, alloc);
  } else if constexpr (is_text<T>::value) {
    const string_view text(f.bytes.as_chars());
    if (!text.is_valid_utf8()) {
      return reloco::unexpected(error::bad_message);
    }
    if constexpr (std::is_same_v<T, string_view>) {
      out = text;
    } else if constexpr (std::is_same_v<T, string>) {
      auto made = string::try_allocate(alloc, text);
      if (!made) {
        return reloco::unexpected(made.error());
      }
      out = std::move(*made);
    } else {
      return out.try_assign(text);
    }
    return {};
  } else if constexpr (std::is_same_v<T, span<const std::byte>>) {
    out = f.bytes;
    return {};
  } else {
    vector<std::byte> made(alloc);
    if (auto r = made.try_resize(f.bytes.size()); !r) {
      return r;
    }
    span<std::byte>(made).copy_from(f.bytes);
    out = std::move(made);
    return {};
  }
}

template <typename T>
[[nodiscard]] result<void> read_item(const proto_field &f RELOCO_LIFETIME_CAPTURE_BY(out), vector<T> &out,
                                     allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(out)) noexcept {
  if constexpr (codec<T>::wire != proto_wire::bytes) {
    if (f.wire == proto_wire::bytes) { // packed
      proto_reader all(f.bytes);
      while (!all.at_end()) {
        const auto v = codec<T>::wire == proto_wire::varint ? all.varint()
                                                            : all.fixed(codec<T>::wire == proto_wire::fixed32 ? 4 : 8);
        if (!v) {
          return reloco::unexpected(v.error());
        }
        if (auto r = out.try_push_back(codec<T>::from(*v)); !r) {
          return r;
        }
      }
      return {};
    }
  }
  T one = reloco::detail::empty_with<T>(alloc);
  if (auto r = read_value(f, one, alloc); !r) {
    return r;
  }
  return out.try_push_back(std::move(one));
}

template <typename T>
[[nodiscard]] result<void> read_field(const proto_field &f RELOCO_LIFETIME_CAPTURE_BY(out), T &out,
                                      allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(out)) noexcept {
  if constexpr (maybe<T>::value) {
    if (!out.has_value()) {
      out.emplace(reloco::detail::empty_with<typename T::value_type>(alloc));
    }
    return read_value(f, *out, alloc);
  } else if constexpr (repeated<T>::value) {
    if (out.empty() && out.capacity() == 0) {
      out = T(alloc);
    }
    return read_item(f, out, alloc);
  } else {
    return read_value(f, out, alloc);
  }
}

template <typename T>
result<void> read_message(span<const std::byte> in RELOCO_LIFETIME_CAPTURE_BY(out), T &out,
                          allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(out)) noexcept {
  proto_reader fields(in);
  for (;;) {
    const auto next = fields.next();
    if (!next) {
      return reloco::unexpected(next.error());
    }
    if (!next->has_value()) {
      return {};
    }
    const proto_field &f = **next;
    result<void> status{};
    (void)reloco_proto_fields(out, [&f, &status, &alloc](std::uint32_t number, auto &member) noexcept {
      if (number != f.number) {
        return true;
      }
      status = read_field(f, member, alloc);
      return false;
    });
    if (!status) {
      return status;
    }
  }
}

} // namespace detail::proto

/** @brief How many bytes `write_proto` needs for @p message. */
template <typename T> [[nodiscard]] std::size_t proto_size(const T &message) noexcept {
  static_assert(detail::proto::is_message<T>::value, "proto_size: the type needs RELOCO_PROTO_FIELDS");
  return detail::proto::message_size(message);
}
/** @brief Writes @p message into @p out; its size, or `capacity_exceeded`. Fields are in the order of the list. */
template <typename T> [[nodiscard]] result<std::size_t> write_proto(const T &message, span<std::byte> out) noexcept {
  static_assert(detail::proto::is_message<T>::value, "write_proto: the type needs RELOCO_PROTO_FIELDS");
  proto_writer w(out);
  detail::proto::write_message(w, message);
  return w.finish();
}
/** @brief Reads a message, which is all of @p bytes, into @p message. After an error it may have changed in part:
 * `bad_message`, `out_of_bounds` for a text that an `inline_string` has no room for, or that of the allocator. */
template <typename T>
[[nodiscard]] result<void> read_proto(span<const std::byte> bytes RELOCO_LIFETIME_CAPTURE_BY(message), T &message,
                                      allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(message)) noexcept {
  static_assert(detail::proto::is_message<T>::value, "read_proto: the type needs RELOCO_PROTO_FIELDS");
  return detail::proto::read_message(bytes, message, alloc);
}

} // namespace reloco
