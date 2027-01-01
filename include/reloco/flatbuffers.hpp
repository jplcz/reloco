// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file flatbuffers.hpp
 * @brief FlatBuffers: messages that are read where they are, such as in flash or a received packet, without unpacking
 * them first. By the numbers of the fields; there is no compiler for schemas here.
 *
 * @code
 * // table Monster { pos:Vec3; mana:short = 150; name:string; weapons:[Weapon]; }     fields 0, 1, 2, 3
 * enum monster : std::uint16_t { pos, mana, name, weapons };
 *
 * RELOCO_ASSIGN_OR_RETURN(const auto m, reloco::flatbuffer_table::open(bytes, "MONS"));
 * auto much = m.number<std::int16_t>(mana, 150);              // result: 150 if it is not there
 * auto text = m.text(name);                                   // result<string_view>, into the message
 * RELOCO_ASSIGN_OR_RETURN(const auto all, m.tables(weapons));
 * for (std::uint32_t i = 0; i < all.size(); ++i) use(all.at(i));    // result<flatbuffer_table>
 *
 * reloco::flatbuffer_writer w(buffer);                        // what is inside comes first
 * const auto orc = w.text("Orc");
 * w.begin();
 * w.add<std::int16_t>(mana, 80, 150);                         // the last one: as in the schema; not written if equal
 * w.add(name, orc);
 * const auto root = w.end();
 * auto message = w.finish(root, "MONS");                   // result<span<const std::byte>>, in buffer
 * @endcode
 *
 * | In the schema | To read | To write |
 * |---|---|---|
 * | integers, `bool`, enumerations | `number<T>` | `add<T>` |
 * | `float`, `double` | `number<std::uint32_t>` or 64: the bits; with `RELOCO_ENABLE_FLOAT` also `number<float>` | the
 * same | | `string` | `text` | `text`, then `add` | | a table | `table` | `begin`, `add`..., `end`, then `add` | | a
 * struct | `record(field, size)`, and `number<T>(offset)` of it | `add_record` | | `[ubyte]`, `[int]`, ... |
 * `numbers<T>` | `numbers`, then `add` | | `[string]`, `[Table]` | `texts`, `tables` | `references`, then `add` | |
 * `[Struct]` | `records(field, size)` | `records`, then `add` | | a union | its type: `number<std::uint8_t>(n)`; what
 * it is: `table(n + 1)` | the same |
 *
 * - **Nothing is trusted**: each place is looked at when you go there, so `bad_message` can come from every step, and
 *   nothing outside the bytes is ever read. No pass over all of it is needed before. A hostile message can lead to the
 *   same table twice, or back to one that you have seen: if you follow tables of the same type, count how deep.
 * - A field that is not there has its default. Text and lists are empty then, a table or record is `not_found`.
 *   `has(field)` tells the difference.
 * - Fields have numbers in the order of the schema, from 0, and a union takes two. In a struct, each number is at a
 *   multiple of its size, and the whole has a multiple of its largest: `struct { x:int; y:short; z:long; }` has them at
 *   0, 4 and 8, and 16 bytes.
 * - The bytes need not be aligned. Messages have at most 2^31 - 1 of them.
 * - The writer allocates nothing. It writes from the end of the buffer to its beginning. After an error it ignores all
 *   else, and `finish` tells the first one.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

namespace reloco {

namespace detail {

template <std::size_t Size>
using flatbuffer_bits = std::conditional_t<
    Size == 1, std::uint8_t,
    std::conditional_t<Size == 2, std::uint16_t, std::conditional_t<Size == 4, std::uint32_t, std::uint64_t>>>;

template <typename T> constexpr void flatbuffer_is_number() noexcept {
#if defined(RELOCO_ENABLE_FLOAT)
  static_assert(std::is_integral_v<T> || std::is_enum_v<T> || std::is_floating_point_v<T>,
                "flatbuffers: a number has to be an integer, bool, an enumeration, float or double");
#else
  static_assert(
      std::is_integral_v<T> || std::is_enum_v<T>,
      "flatbuffers: a number has to be an integer, bool or an enumeration; for float and double take their bits "
      "as an unsigned integer, or define RELOCO_ENABLE_FLOAT");
#endif
  static_assert(sizeof(T) <= 8, "flatbuffers: numbers have at most 64 bits");
}
/** @brief The number in the first bytes of @p from, the lowest first. */
template <typename T> [[nodiscard]] T flatbuffer_get(span<const std::byte> from) noexcept {
  flatbuffer_is_number<T>();
  std::uint64_t v = 0;
  for (std::size_t i = sizeof(T); i-- != 0;) {
    v = v << 8U | std::to_integer<std::uint64_t>(from[i]);
  }
  const auto bits = static_cast<flatbuffer_bits<sizeof(T)>>(v);
  if constexpr (std::is_same_v<T, bool>) {
    return bits != 0;
#if defined(RELOCO_ENABLE_FLOAT)
  } else if constexpr (std::is_floating_point_v<T>) {
    T out{};
    RELOCO_UNSAFE("both have the same size") { std::memcpy(&out, &bits, sizeof(out)); }
    return out;
#endif
  } else {
    return static_cast<T>(bits);
  }
}

} // namespace detail

/** @brief Writes @p value at @p offset of a struct that is being made, for `add_record` and `records`. */
template <typename T> void flatbuffer_put(span<std::byte> record, std::size_t offset, T value) noexcept {
  detail::flatbuffer_is_number<T>();
  std::uint64_t bits = 0;
#if defined(RELOCO_ENABLE_FLOAT)
  if constexpr (std::is_floating_point_v<T>) {
    detail::flatbuffer_bits<sizeof(T)> same{};
    RELOCO_UNSAFE("both have the same size") { std::memcpy(&same, &value, sizeof(same)); }
    bits = same;
  } else
#endif
  {
    bits = static_cast<std::uint64_t>(value);
  }
  for (std::byte &b : record.subspan(offset, sizeof(T))) {
    b = static_cast<std::byte>(bits);
    bits >>= 8U;
  }
}

/** @brief A struct in a message: numbers one after the other, all of which are there. */
class RELOCO_POINTER flatbuffer_record {
public:
  explicit flatbuffer_record(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept : bytes_(bytes) {}
  /** @brief The number at @p offset, which has to be within the size that you said the struct has. */
  template <typename T> [[nodiscard]] T number(std::size_t offset) const noexcept {
    return detail::flatbuffer_get<T>(bytes_.subspan(offset, sizeof(T)));
  }
  [[nodiscard]] span<const std::byte> bytes() const noexcept { return bytes_; }

private:
  span<const std::byte> bytes_;
};

/** @brief A list of numbers in a message. */
template <typename T> class RELOCO_POINTER flatbuffer_numbers {
public:
  flatbuffer_numbers() noexcept = default;
  explicit flatbuffer_numbers(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept : bytes_(bytes) {}
  [[nodiscard]] std::uint32_t size() const noexcept { return static_cast<std::uint32_t>(bytes_.size() / sizeof(T)); }
  [[nodiscard]] bool empty() const noexcept { return bytes_.empty(); }
  [[nodiscard]] T operator[](std::size_t i) const noexcept {
    RELOCO_ASSERT(i < size(), "flatbuffer_numbers: no such number");
    return detail::flatbuffer_get<T>(bytes_.subspan(i * sizeof(T), sizeof(T)));
  }
  /** @brief All of them as they are in the message. */
  [[nodiscard]] span<const std::byte> bytes() const noexcept { return bytes_; }

private:
  span<const std::byte> bytes_;
};
/** @brief A list of structs in a message. */
class RELOCO_POINTER flatbuffer_records {
public:
  flatbuffer_records() noexcept = default;
  flatbuffer_records(span<const std::byte> bytes RELOCO_LIFETIMEBOUND, std::size_t size) noexcept
      : bytes_(bytes), size_(size) {}
  [[nodiscard]] std::uint32_t size() const noexcept { return static_cast<std::uint32_t>(bytes_.size() / size_); }
  [[nodiscard]] bool empty() const noexcept { return bytes_.empty(); }
  [[nodiscard]] flatbuffer_record operator[](std::size_t i) const noexcept {
    RELOCO_ASSERT(i < size(), "flatbuffer_records: no such struct");
    return flatbuffer_record(bytes_.subspan(i * size_, size_));
  }

private:
  span<const std::byte> bytes_;
  std::size_t size_{1};
};

class flatbuffer_texts;
class flatbuffer_tables;

/** @brief A table in a message. See the file comment. */
class RELOCO_POINTER flatbuffer_table {
public:
  /**
   * @brief The root of a message. @p identifier: the 4 letters that it has to have (`file_identifier` in the schema),
   * or none to take any. `bad_message` if it has others, or is none.
   */
  [[nodiscard]] static result<flatbuffer_table> open(span<const std::byte> message RELOCO_LIFETIMEBOUND,
                                                     string_view identifier = {}) noexcept {
    if (message.size() < 8 || message.size() > most) {
      return reloco::unexpected(error::bad_message);
    }
    if (!identifier.empty() && identifier_of(message) != identifier) {
      return reloco::unexpected(error::bad_message);
    }
    return follow(message, 0);
  }
  /** @brief The same for a message after its size (`FinishSizePrefixed`). It may be longer; the rest is ignored. */
  [[nodiscard]] static result<flatbuffer_table> open_sized(span<const std::byte> message RELOCO_LIFETIMEBOUND,
                                                           string_view identifier = {}) noexcept {
    if (message.size() < 4 || detail::flatbuffer_get<std::uint32_t>(message) > message.size() - 4U) {
      return reloco::unexpected(error::bad_message);
    }
    return open(message.subspan(4, detail::flatbuffer_get<std::uint32_t>(message)), identifier);
  }
  /** @brief The 4 letters after the first 4 bytes. Not every message has them: then they are anything. */
  [[nodiscard]] static string_view identifier_of(span<const std::byte> message RELOCO_LIFETIMEBOUND) noexcept {
    return message.size() < 8 ? string_view() : string_view(message.subspan(4, 4).as_chars());
  }

  [[nodiscard]] bool has(std::uint16_t field) const noexcept { return offset_of(field) != 0; }

  /** @brief A number, or @p otherwise if it is not there, which should be as in the schema. */
  template <typename T> [[nodiscard]] result<T> number(std::uint16_t field, T otherwise = T{}) const noexcept {
    const std::uint32_t offset = offset_of(field);
    if (offset == 0) {
      return otherwise;
    }
    if (offset > size_ || sizeof(T) > size_ - offset) {
      return reloco::unexpected(error::bad_message);
    }
    return detail::flatbuffer_get<T>(message_.subspan(at_).subspan(offset, sizeof(T)));
  }
  /** @brief A struct of @p size bytes. `not_found` if it is not there. */
  [[nodiscard]] result<flatbuffer_record> record(std::uint16_t field, std::size_t size) const noexcept {
    const std::uint32_t offset = offset_of(field);
    if (offset == 0) {
      return reloco::unexpected(error::not_found);
    }
    if (offset > size_ || size > size_ - offset) {
      return reloco::unexpected(error::bad_message);
    }
    return flatbuffer_record(message_.subspan(at_).subspan(offset, size));
  }
  /** @brief Text, empty if it is not there. It is as it was written, so maybe not UTF-8. */
  [[nodiscard]] result<string_view> text(std::uint16_t field) const noexcept {
    RELOCO_ASSIGN_OR_RETURN(const span<const std::byte> bytes, list(field, 1));
    return string_view(bytes.as_chars());
  }
  /** @brief `not_found` if it is not there. */
  [[nodiscard]] result<flatbuffer_table> table(std::uint16_t field) const noexcept {
    RELOCO_ASSIGN_OR_RETURN(const optional<std::uint32_t> at, place_of(field));
    if (!at) {
      return reloco::unexpected(error::not_found);
    }
    return follow(message_, *at);
  }
  /** @brief A list of numbers; of `[ubyte]`, `bytes()` of it are the bytes, such as a message within this one. */
  template <typename T> [[nodiscard]] result<flatbuffer_numbers<T>> numbers(std::uint16_t field) const noexcept {
    detail::flatbuffer_is_number<T>();
    RELOCO_ASSIGN_OR_RETURN(const span<const std::byte> bytes, list(field, sizeof(T)));
    return flatbuffer_numbers<T>(bytes);
  }
  /** @brief A list of structs of @p size bytes, which is not 0. */
  [[nodiscard]] result<flatbuffer_records> records(std::uint16_t field, std::size_t size) const noexcept {
    RELOCO_ASSERT(size != 0, "flatbuffer_table: a struct without bytes");
    RELOCO_ASSIGN_OR_RETURN(const span<const std::byte> bytes, list(field, size));
    return flatbuffer_records(bytes, size);
  }
  [[nodiscard]] result<flatbuffer_texts> texts(std::uint16_t field) const noexcept;
  [[nodiscard]] result<flatbuffer_tables> tables(std::uint16_t field) const noexcept;

private:
  friend class flatbuffer_texts;
  friend class flatbuffer_tables;

  static constexpr std::size_t most = 0x7FFF'FFFF;

  flatbuffer_table(span<const std::byte> message RELOCO_LIFETIMEBOUND, std::uint32_t at, std::uint16_t size,
                   span<const std::byte> fields RELOCO_LIFETIMEBOUND) noexcept
      : message_(message), fields_(fields), at_(at), size_(size) {}

  /** @brief Where the offset at @p at leads, if that is within the message. */
  [[nodiscard]] static result<std::uint32_t> target(span<const std::byte> message, std::uint32_t at) noexcept {
    if (at > message.size() || message.size() - at < 4) {
      return reloco::unexpected(error::bad_message);
    }
    const auto by = detail::flatbuffer_get<std::uint32_t>(message.subspan(at, 4));
    if (by == 0 || by > message.size() - at) {
      return reloco::unexpected(error::bad_message);
    }
    return at + by;
  }
  /** @brief The table that the offset at @p at leads to. It begins with how far before it the list of its fields is. */
  [[nodiscard]] static result<flatbuffer_table> follow(span<const std::byte> message RELOCO_LIFETIMEBOUND,
                                                       std::uint32_t at) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t begin, target(message, at));
    const span<const std::byte> here = message.subspan(begin);
    if (here.size() < 4) {
      return reloco::unexpected(error::bad_message);
    }
    const std::int64_t where = std::int64_t{begin} - detail::flatbuffer_get<std::int32_t>(here);
    if (where < 0 || where > static_cast<std::int64_t>(message.size()) - 4) {
      return reloco::unexpected(error::bad_message);
    }
    const span<const std::byte> list = message.subspan(static_cast<std::size_t>(where));
    const auto list_size = detail::flatbuffer_get<std::uint16_t>(list);
    const auto size = detail::flatbuffer_get<std::uint16_t>(list.subspan(2));
    if (list_size < 4 || list_size % 2U != 0 || list_size > list.size() || size < 4 || size > here.size()) {
      return reloco::unexpected(error::bad_message);
    }
    return flatbuffer_table(message, begin, size, list.subspan(4, list_size - std::size_t{4}));
  }
  /** @brief From the begin of the table; 0 if it is not there. */
  [[nodiscard]] std::uint32_t offset_of(std::uint16_t field) const noexcept {
    return field < fields_.size() / 2U
               ? detail::flatbuffer_get<std::uint16_t>(fields_.subspan(std::size_t{field} * 2U, 2))
               : std::uint16_t{0};
  }
  /** @brief Where the offset in a field is, if there is one. */
  [[nodiscard]] result<optional<std::uint32_t>> place_of(std::uint16_t field) const noexcept {
    const std::uint32_t offset = offset_of(field);
    if (offset == 0) {
      return optional<std::uint32_t>();
    }
    if (offset > size_ || size_ - offset < 4) {
      return reloco::unexpected(error::bad_message);
    }
    return optional<std::uint32_t>(at_ + offset);
  }
  /** @brief The list that the offset at @p at leads to: its size, then so many things of @p each bytes. */
  [[nodiscard]] static result<span<const std::byte>> list_at(span<const std::byte> message RELOCO_LIFETIMEBOUND,
                                                             std::uint32_t at, std::size_t each) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t begin, target(message, at));
    const span<const std::byte> here = message.subspan(begin);
    if (here.size() < 4 || detail::flatbuffer_get<std::uint32_t>(here) > (here.size() - 4U) / each) {
      return reloco::unexpected(error::bad_message);
    }
    return here.subspan(4, saturating_mul<std::size_t>(detail::flatbuffer_get<std::uint32_t>(here), each));
  }
  [[nodiscard]] result<span<const std::byte>> list(std::uint16_t field, std::size_t each) const noexcept {
    RELOCO_ASSIGN_OR_RETURN(const optional<std::uint32_t> at, place_of(field));
    if (!at) {
      return span<const std::byte>();
    }
    return list_at(message_, *at, each);
  }

  span<const std::byte> message_;
  span<const std::byte> fields_; // the offset of each, 2 bytes
  std::uint32_t at_;
  std::uint16_t size_;
};

/** @brief A list of texts in a message. */
class RELOCO_POINTER flatbuffer_texts {
public:
  flatbuffer_texts() noexcept = default;
  [[nodiscard]] std::uint32_t size() const noexcept { return size_; }
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
  [[nodiscard]] result<string_view> at(std::uint32_t i) const noexcept {
    RELOCO_ASSERT(i < size_, "flatbuffer_texts: no such text");
    RELOCO_ASSIGN_OR_RETURN(const span<const std::byte> bytes, flatbuffer_table::list_at(message_, begin_ + i * 4U, 1));
    return string_view(bytes.as_chars());
  }

private:
  friend class flatbuffer_table;
  flatbuffer_texts(span<const std::byte> message RELOCO_LIFETIMEBOUND, std::uint32_t begin, std::uint32_t size) noexcept
      : message_(message), begin_(begin), size_(size) {}

  span<const std::byte> message_;
  std::uint32_t begin_{0};
  std::uint32_t size_{0};
};
/** @brief A list of tables in a message. */
class RELOCO_POINTER flatbuffer_tables {
public:
  flatbuffer_tables() noexcept = default;
  [[nodiscard]] std::uint32_t size() const noexcept { return size_; }
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
  [[nodiscard]] result<flatbuffer_table> at(std::uint32_t i) const noexcept {
    RELOCO_ASSERT(i < size_, "flatbuffer_tables: no such table");
    return flatbuffer_table::follow(message_, begin_ + i * 4U);
  }
  /** @brief The table whose text @p field is @p key, in log n steps, if the tables are in the order of these texts, as
   * those with a `(key)` in the schema should be. Else `not_found`. */
  [[nodiscard]] result<flatbuffer_table> find(std::uint16_t field, string_view key) const noexcept {
    return find_by([field, key](const flatbuffer_table &t) noexcept -> result<int> {
      RELOCO_ASSIGN_OR_RETURN(const string_view is, t.text(field));
      return is == key ? 0 : is < key ? -1 : 1;
    });
  }
  /** @brief The same for a number. */
  template <typename T, std::enable_if_t<std::is_integral_v<T>, int> = 0>
  [[nodiscard]] result<flatbuffer_table> find(std::uint16_t field, T key) const noexcept {
    return find_by([field, key](const flatbuffer_table &t) noexcept -> result<int> {
      RELOCO_ASSIGN_OR_RETURN(const T is, t.number<T>(field));
      return is == key ? 0 : is < key ? -1 : 1;
    });
  }

private:
  friend class flatbuffer_table;
  flatbuffer_tables(span<const std::byte> message RELOCO_LIFETIMEBOUND, std::uint32_t begin,
                    std::uint32_t size) noexcept
      : message_(message), begin_(begin), size_(size) {}

  template <typename F> [[nodiscard]] result<flatbuffer_table> find_by(F &&compare) const noexcept {
    std::uint32_t low = 0;
    std::uint32_t high = size_;
    while (low < high) {
      const std::uint32_t middle = low + (high - low) / 2U;
      RELOCO_ASSIGN_OR_RETURN(const flatbuffer_table t, at(middle));
      RELOCO_ASSIGN_OR_RETURN(const int is, compare(t));
      if (is == 0) {
        return t;
      }
      if (is < 0) {
        low = middle + 1U;
      } else {
        high = middle;
      }
    }
    return reloco::unexpected(error::not_found);
  }

  span<const std::byte> message_;
  std::uint32_t begin_{0};
  std::uint32_t size_{0};
};

inline result<flatbuffer_texts> flatbuffer_table::texts(std::uint16_t field) const noexcept {
  RELOCO_ASSIGN_OR_RETURN(const optional<std::uint32_t> at, place_of(field));
  if (!at) {
    return flatbuffer_texts();
  }
  RELOCO_ASSIGN_OR_RETURN(const span<const std::byte> all, list_at(message_, *at, 4));
  RELOCO_ASSIGN_OR_RETURN(const std::uint32_t begin, target(message_, *at));
  return flatbuffer_texts(message_, begin + 4U, static_cast<std::uint32_t>(all.size() / 4U));
}
inline result<flatbuffer_tables> flatbuffer_table::tables(std::uint16_t field) const noexcept {
  RELOCO_ASSIGN_OR_RETURN(const optional<std::uint32_t> at, place_of(field));
  if (!at) {
    return flatbuffer_tables();
  }
  RELOCO_ASSIGN_OR_RETURN(const span<const std::byte> all, list_at(message_, *at, 4));
  RELOCO_ASSIGN_OR_RETURN(const std::uint32_t begin, target(message_, *at));
  return flatbuffer_tables(message_, begin + 4U, static_cast<std::uint32_t>(all.size() / 4U));
}

/** @brief Something that a writer has written, to put it into a table or a list. */
class flatbuffer_reference {
public:
  flatbuffer_reference() noexcept = default;

private:
  template <std::size_t> friend class basic_flatbuffer_writer;
  explicit flatbuffer_reference(std::uint32_t at) noexcept : at_(at) {}
  std::uint32_t at_{0}; // how many bytes from here to the end of the message; 0: nothing
};

/** @brief Writes a message whose tables have fields with numbers below @p Fields. See the file comment. */
template <std::size_t Fields> class RELOCO_POINTER basic_flatbuffer_writer {
  static_assert(Fields >= 1 && Fields <= 32000, "flatbuffer_writer: from 1 to 32000 fields");

public:
  explicit basic_flatbuffer_writer(span<std::byte> buffer RELOCO_LIFETIMEBOUND) noexcept : buffer_(buffer) {}

  // ---- What goes into tables and lists. Not between `begin` and `end`.

  [[nodiscard]] flatbuffer_reference text(string_view s) noexcept {
    if (!is_outside()) {
      return {};
    }
    align(s.size() + 1U, 4); // with a zero after it
    push_zeros(1);
    push_bytes(s.as_bytes());
    return push_size(s.size());
  }
  template <typename T> [[nodiscard]] flatbuffer_reference numbers(span<const T> all) noexcept {
    detail::flatbuffer_is_number<T>();
    if (!is_outside()) {
      return {};
    }
    const std::size_t size = saturating_mul(all.size(), sizeof(T));
    align(size, 4);
    align(size, sizeof(T));
    for (std::size_t i = all.size(); i-- != 0 && !wrong_;) {
      push(all[i]);
    }
    return push_size(all.size());
  }
  /** @brief Bytes as they are; such as a message within this one, which needs @p alignment: 8 is enough for all. */
  [[nodiscard]] flatbuffer_reference bytes(span<const std::byte> all, std::size_t alignment = 1) noexcept {
    return records(all, 1, alignment);
  }
  /** @brief Structs of @p size bytes, one after the other in @p all. @p alignment: the size of their largest number. */
  [[nodiscard]] flatbuffer_reference records(span<const std::byte> all, std::size_t size,
                                             std::size_t alignment) noexcept {
    if (!is_outside()) {
      return {};
    }
    if (size == 0 || all.size() % size != 0 || !is_alignment(alignment)) {
      fail(error::invalid_argument);
      return {};
    }
    align(all.size(), 4);
    align(all.size(), alignment);
    push_bytes(all);
    return push_size(all.size() / size);
  }
  /** @brief A list of texts or of tables. */
  [[nodiscard]] flatbuffer_reference references(span<const flatbuffer_reference> all) noexcept {
    if (!is_outside()) {
      return {};
    }
    align(saturating_mul<std::size_t>(all.size(), 4), 4);
    for (std::size_t i = all.size(); i-- != 0 && !wrong_;) {
      push_reference(all[i]);
    }
    return push_size(all.size());
  }

  // ---- A table

  /** @brief Begins a table. Another one within it has to be written before. */
  void begin() noexcept {
    if (is_outside()) {
      fields_.fill(0);
      begun_ = used_;
      count_ = 0;
      in_table_ = true;
    }
  }
  /** @brief A number, which is not written if it is @p otherwise: the default in the schema, which is then what readers
   * take. To have less padding, add the large ones first. */
  template <typename T> void add(std::uint16_t field, T value, T otherwise = T{}) noexcept {
    if (is_inside(field) && !(value == otherwise)) {
      add_always(field, value);
    }
  }
  /** @brief A number that is written even if it is the default. */
  template <typename T> void add_always(std::uint16_t field, T value) noexcept {
    detail::flatbuffer_is_number<T>();
    if (is_inside(field)) {
      align(sizeof(T), sizeof(T));
      push(value);
      note(field);
    }
  }
  /** @brief Something that was written before. */
  void add(std::uint16_t field, flatbuffer_reference what) noexcept {
    if (is_inside(field)) {
      align(4, 4);
      push_reference(what);
      note(field);
    }
  }
  /** @brief A struct, made with `flatbuffer_put`. @p alignment: the size of its largest number. */
  void add_record(std::uint16_t field, span<const std::byte> record, std::size_t alignment) noexcept {
    if (!is_inside(field)) {
      return;
    }
    if (!is_alignment(alignment) || record.size() % alignment != 0 || record.empty()) {
      fail(error::invalid_argument);
      return;
    }
    align(record.size(), alignment);
    push_bytes(record);
    note(field);
  }
  /** @brief Ends the table. Tables with the same fields share the list of them, if it was one of the last few. */
  [[nodiscard]] flatbuffer_reference end() noexcept {
    if (wrong_ || !in_table_) {
      fail(error::invalid_state);
      return {};
    }
    in_table_ = false;
    align(4, 4);
    push(std::uint32_t{0}); // where the list is: later
    const std::uint32_t table = used_;
    for (std::size_t i = count_; i-- != 0;) {
      push_short(fields_[i] == 0 ? 0U : table - fields_[i]);
    }
    push_short(table - begun_);
    push_short(static_cast<std::uint32_t>((count_ + 2U) * 2U));
    if (wrong_) {
      return {};
    }
    const std::uint32_t list = same_as(used_).value_or(used_);
    if (list == used_) {
      lists_[next_list_++ % lists_.size()] = list;
    } else {
      used_ = table;
    }
    flatbuffer_put(buffer_, buffer_.size() - table, static_cast<std::uint32_t>(list - table)); // signed: both ways
    return flatbuffer_reference(table);
  }

  /**
   * @brief The message, at the end of the buffer. To keep it aligned, copy it to where the largest numbers in it are
   * aligned, or give a buffer whose end is. @p identifier: none, or 4 letters. @p sized: with its size before it.
   *
   * `no_space`: the buffer is too small. `invalid_state`: something was within a table that should not be there.
   * `invalid_argument`: a reference to nothing, a field number that is too large, or an impossible size.
   */
  [[nodiscard]] result<span<const std::byte>> finish(flatbuffer_reference root, string_view identifier = {},
                                                     bool sized = false) noexcept RELOCO_LIFETIMEBOUND {
    if (!identifier.empty() && identifier.size() != 4) {
      fail(error::invalid_argument);
    }
    if (in_table_) {
      fail(error::invalid_state);
    }
    align(std::size_t{4} + identifier.size() + (sized ? 4U : 0U), largest_);
    push_bytes(identifier.as_bytes());
    push_reference(root);
    if (sized) {
      push(used_);
    }
    if (wrong_) {
      return reloco::unexpected(*wrong_);
    }
    fail(error::invalid_state); // it is finished
    return span<const std::byte>(buffer_.last(used_));
  }

private:
  static constexpr std::size_t most = 0x7FFF'FFFF;

  [[nodiscard]] static bool is_alignment(std::size_t a) noexcept { return a == 1 || a == 2 || a == 4 || a == 8; }
  void fail(error e) noexcept {
    if (!wrong_) {
      wrong_ = e;
    }
  }
  [[nodiscard]] bool is_outside() noexcept {
    if (in_table_) {
      fail(error::invalid_state);
    }
    return !wrong_;
  }
  [[nodiscard]] bool is_inside(std::uint16_t field) noexcept {
    if (!in_table_) {
      fail(error::invalid_state);
    } else if (field >= Fields) {
      fail(error::invalid_argument);
    }
    return !wrong_;
  }
  void note(std::uint16_t field) noexcept {
    fields_[field] = used_;
    count_ = std::max<std::size_t>(count_, field + std::size_t{1});
  }

  /** @brief Room for @p size bytes before all others. Empty after an error. */
  [[nodiscard]] span<std::byte> take(std::size_t size) noexcept {
    if (!wrong_ && (size > buffer_.size() - used_ || size > most - used_)) {
      fail(error::no_space);
    }
    if (wrong_) {
      return {};
    }
    used_ += static_cast<std::uint32_t>(size);
    return buffer_.subspan(buffer_.size() - used_, size);
  }
  void push_zeros(std::size_t count) noexcept { take(count).fill(std::byte{0}); }
  void push_bytes(span<const std::byte> all) noexcept {
    const span<std::byte> to = take(all.size());
    if (!wrong_) {
      to.copy_from(all);
    }
  }
  template <typename T> void push(T value) noexcept {
    const span<std::byte> to = take(sizeof(T));
    if (!wrong_) {
      flatbuffer_put(to, 0, value);
    }
  }
  /** @brief An offset within a table, which has 16 bits. */
  void push_short(std::uint32_t value) noexcept {
    if (value > 0xFFFFU) {
      fail(error::out_of_range);
    }
    push(static_cast<std::uint16_t>(value));
  }
  /** @brief Zeros, so that after @p size more bytes there is a multiple of @p alignment from there to the end. */
  void align(std::size_t size, std::size_t alignment) noexcept {
    largest_ = std::max(largest_, alignment);
    push_zeros((alignment - (used_ % alignment + size % alignment) % alignment) % alignment);
  }
  void push_reference(flatbuffer_reference r) noexcept {
    if (r.at_ == 0 || r.at_ > used_) {
      fail(error::invalid_argument);
      return;
    }
    push(used_ + 4U - r.at_);
  }
  [[nodiscard]] flatbuffer_reference push_size(std::size_t count) noexcept {
    push(static_cast<std::uint32_t>(count)); // as it all fit, this does too
    return wrong_ ? flatbuffer_reference() : flatbuffer_reference(used_);
  }
  /** @brief A list of fields from before that is the same as the one at @p list. */
  [[nodiscard]] optional<std::uint32_t> same_as(std::uint32_t list) const noexcept {
    const std::size_t size = (count_ + 2U) * 2U;
    const span<const std::byte> is = span<const std::byte>(buffer_).subspan(buffer_.size() - list, size);
    for (const std::uint32_t other : lists_) {
      if (other >= size) {
        const auto was = span<const std::byte>(buffer_).subspan(buffer_.size() - other, size);
        if (std::equal(is.begin(), is.end(), was.begin())) {
          return other;
        }
      }
    }
    return nullopt;
  }

  span<std::byte> buffer_;
  array<std::uint32_t, Fields> fields_{}; // where each one is, as in a reference; 0: not there
  array<std::uint32_t, 8> lists_{};       // of fields, of the last tables
  std::size_t next_list_{0};
  std::size_t count_{0};
  std::size_t largest_{4};
  std::uint32_t used_{0};
  std::uint32_t begun_{0};
  bool in_table_{false};
  optional<error> wrong_{};
};
/** @brief For tables with up to 64 fields. */
using flatbuffer_writer = basic_flatbuffer_writer<64>;

} // namespace reloco
