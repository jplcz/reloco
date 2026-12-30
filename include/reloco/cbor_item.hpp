// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cbor_item.hpp
 * @brief CBOR in memory, item by item, for formats built on it (`cose.hpp`, `cwt.hpp`, `suit.hpp`): views into the
 * input, and hardly any state.
 *
 * @code
 * reloco::cbor_item_reader all(bytes);                        // {1: 7, 2: h'01'}
 * auto map = all.map();                                       // result<cbor_item_reader>: what is in it
 * auto label = map->integer();                                // result<std::int64_t>: 1
 * auto value = map->next();                                   // result<cbor_item>: 7
 * while (!map->at_end()) { auto p = map->pair(); ... }         // result<cbor_pair>: the others, key and value
 *
 * reloco::cbor_item_writer w(room.as_span());
 * w.map(2).integer(1).integer(7).integer(2).bytes(one);
 * auto written = w.finish();                                  // result<span<const std::byte>>
 * @endcode
 *
 * `cbor.hpp` is the choice for documents: it reads everything that CBOR has, and checks the nesting as it goes. This
 * one takes only definite lengths, which is what deterministic encoding has; indefinite ones are
 * `unsupported_operation`, and whatever is no CBOR is `bad_message`. An error leaves the reader where it was. Text is
 * checked to be UTF-8 when it is asked for. Numbers may be longer than needed.
 */

#include "array.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

enum class cbor_kind : std::uint8_t {
  unsigned_integer, ///< `value`
  negative_integer, ///< -1 - `value`
  bytes,            ///< `content`
  text,             ///< `content`
  array,            ///< `value` items in `content`
  map,              ///< `value` pairs of items in `content`
  tag,              ///< `value` for the item in `content`
  simple,           ///< `value`: 20 false, 21 true, 22 null, 23 undefined
  floating,         ///< `value`: the bits of a number with 2, 4 or 8 bytes, which are `content`
};

/** @brief One item, with everything in it. */
struct RELOCO_POINTER cbor_item {
  cbor_kind kind{cbor_kind::simple};
  std::uint64_t value{0};
  span<const std::byte> content{};
  span<const std::byte> whole{}; ///< As it is in the input.

  [[nodiscard]] constexpr bool is_null() const noexcept { return kind == cbor_kind::simple && value == 22; }
  /** @brief A whole number; `out_of_range` if it needs more than 64 bits, `bad_message` if it is none. */
  [[nodiscard]] result<std::int64_t> as_integer() const noexcept {
    if (kind != cbor_kind::unsigned_integer && kind != cbor_kind::negative_integer) {
      return reloco::unexpected(error::bad_message);
    }
    if ((value >> 63U) != 0) {
      return reloco::unexpected(error::out_of_range);
    }
    return kind == cbor_kind::unsigned_integer ? static_cast<std::int64_t>(value)
                                               : -1 - static_cast<std::int64_t>(value);
  }
};

/** @brief A key and its value. */
struct RELOCO_POINTER cbor_pair {
  cbor_item key{};
  cbor_item value{};
};

/** @brief Reads one item after the other; see `cbor_item.hpp`. What it gives refers to the input, not to the reader. */
class RELOCO_POINTER cbor_item_reader {
public:
  constexpr cbor_item_reader() noexcept = default;
  explicit constexpr cbor_item_reader(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : rest_(in) {}

  [[nodiscard]] constexpr bool at_end() const noexcept { return rest_.empty(); }
  /** @brief What was not read yet. */
  [[nodiscard]] RELOCO_LT_RETURN(input) constexpr span<const std::byte> rest() const noexcept { return rest_; }
  /** @brief `bad_message` unless everything was read. */
  [[nodiscard]] result<void> finish() const noexcept {
    return at_end() ? result<void>() : result<void>(reloco::unexpected(error::bad_message));
  }
  /** @brief Whether the next item is a @p kind. */
  [[nodiscard]] bool next_is(cbor_kind kind) const noexcept {
    const auto h = head_of(rest_);
    return h.has_value() && h->kind == kind;
  }
  [[nodiscard]] bool next_is_null() const noexcept { return !rest_.empty() && rest_[0] == std::byte{0xF6}; }

  /** @brief The next item, whatever it is. `bad_message` at the end. */
  [[nodiscard]] RELOCO_NOINLINE RELOCO_LT_RETURN(input) result<cbor_item> next() noexcept {
    result<cbor_item> out{cbor_item()};
    const auto h = head_of(rest_);
    const auto size = h ? size_of(rest_) : result<std::size_t>(reloco::unexpected(h.error()));
    if (size) {
      out->kind = h->kind;
      out->value = h->value;
      out->whole = rest_.first(*size);
      out->content = out->whole.subspan(h->kind == cbor_kind::floating ? 1 : h->size);
      rest_ = rest_.subspan(*size);
    } else {
      out = reloco::unexpected(size.error());
    }
    return out;
  }
  /** @brief The next key and value of a map. */
  [[nodiscard]] RELOCO_NOINLINE RELOCO_LT_RETURN(input) result<cbor_pair> pair() noexcept {
    result<cbor_pair> out{cbor_pair()};
    const span<const std::byte> before = rest_;
    for (const bool value : {false, true}) {
      const auto i = next();
      if (!i) {
        rest_ = before;
        out = reloco::unexpected(i.error());
        break;
      }
      (value ? out->value : out->key) = *i;
    }
    return out;
  }
  /** @brief The next item, which has to be a @p kind. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<cbor_item> next(cbor_kind kind) noexcept {
    const auto h = head_of(rest_);
    if (h && h->kind != kind) {
      return reloco::unexpected(error::bad_message);
    }
    return next();
  }

  [[nodiscard]] result<std::int64_t> integer() noexcept {
    const auto h = head_of(rest_);
    if (!h) {
      return reloco::unexpected(h.error());
    }
    cbor_item i;
    i.kind = h->kind;
    i.value = h->value;
    const auto v = i.as_integer();
    if (v) {
      rest_ = rest_.subspan(h->size);
    }
    return v;
  }
  [[nodiscard]] result<std::uint64_t> unsigned_integer() noexcept { return number(cbor_kind::unsigned_integer); }
  /** @brief The tag of the item that comes next. */
  [[nodiscard]] result<std::uint64_t> tag() noexcept { return number(cbor_kind::tag); }
  [[nodiscard]] result<bool> boolean() noexcept {
    if (rest_.empty() || (rest_[0] != std::byte{0xF4} && rest_[0] != std::byte{0xF5})) {
      return reloco::unexpected(error::bad_message);
    }
    const bool v = rest_[0] == std::byte{0xF5};
    rest_ = rest_.subspan(1);
    return v;
  }
  [[nodiscard]] RELOCO_LT_RETURN(input) result<span<const std::byte>> bytes() noexcept {
    const auto i = next(cbor_kind::bytes);
    if (!i) {
      return reloco::unexpected(i.error());
    }
    return i->content;
  }
  [[nodiscard]] RELOCO_LT_RETURN(input) result<string_view> text() noexcept {
    const span<const std::byte> before = rest_;
    const auto i = next(cbor_kind::text);
    if (!i) {
      return reloco::unexpected(i.error());
    }
    string_view s;
    RELOCO_UNSAFE("bytes seen as characters, which have the same size and may alias anything") {
      s = string_view(reinterpret_cast<const char *>(i->content.data()), i->content.size());
    }
    if (!s.is_valid_utf8()) {
      rest_ = before;
      return reloco::unexpected(error::bad_message);
    }
    return s;
  }
  /** @brief What is in the next item, which has to be an array. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<cbor_item_reader> array() noexcept { return enter(cbor_kind::array); }
  /** @brief What is in the next item, which has to be a map: keys and values in turn. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<cbor_item_reader> map() noexcept { return enter(cbor_kind::map); }
  /** @brief What is in the next item, which has to be bytes that are CBOR themselves. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<cbor_item_reader> wrapped() noexcept { return enter(cbor_kind::bytes); }

private:
  struct head {
    cbor_kind kind;
    std::size_t size;
    std::uint64_t value;
  };

  [[nodiscard]] static result<head> head_of(span<const std::byte> in) noexcept {
    if (in.empty()) {
      return reloco::unexpected(error::bad_message);
    }
    const auto first = std::to_integer<unsigned>(in[0]);
    const unsigned little = first & 31U;
    head h{static_cast<cbor_kind>(first >> 5U), 1, little};
    if (little == 31) {
      return reloco::unexpected((first >> 5U) >= 2 && (first >> 5U) <= 5 ? error::unsupported_operation
                                                                         : error::bad_message);
    }
    if (little >= 24) {
      const std::size_t n = std::size_t{1} << (little - 24U);
      if (little > 27 || in.size() <= n) {
        return reloco::unexpected(error::bad_message);
      }
      h.value = 0;
      for (std::size_t i = 1; i <= n; ++i) {
        h.value = (h.value << 8U) | std::to_integer<std::uint64_t>(in[i]);
      }
      h.size += n;
    }
    if (h.kind == cbor_kind::simple && little >= 24) {
      if (little > 24) {
        h.kind = cbor_kind::floating;
      } else if (h.value < 32) {
        return reloco::unexpected(error::bad_message);
      }
    }
    return h;
  }

  /** The size of the first item with all that is in it. Counts what is still to come, so nesting needs no memory. */
  [[nodiscard]] RELOCO_NOINLINE static result<std::size_t> size_of(span<const std::byte> in) noexcept {
    std::size_t at = 0;
    for (std::uint64_t left = 1; left != 0; --left) {
      const auto h = head_of(in.subspan(at));
      if (!h) {
        return reloco::unexpected(h.error());
      }
      at += h->size;
      const std::size_t room = in.size() - at;
      std::uint64_t more = 0;
      switch (h->kind) {
      case cbor_kind::bytes:
      case cbor_kind::text:
        if (h->value > room) {
          return reloco::unexpected(error::bad_message);
        }
        at += static_cast<std::size_t>(h->value);
        break;
      case cbor_kind::array:
        more = h->value;
        break;
      case cbor_kind::map:
        more = h->value > room ? h->value : 2 * h->value;
        break;
      case cbor_kind::tag:
        more = 1;
        break;
      default:
        break;
      }
      if (more > room || left - 1 + more > room) { // each needs a byte at least
        return reloco::unexpected(error::bad_message);
      }
      left += more;
    }
    return at;
  }

  [[nodiscard]] result<std::uint64_t> number(cbor_kind kind) noexcept {
    const auto h = head_of(rest_);
    if (!h || h->kind != kind) {
      return reloco::unexpected(h ? error::bad_message : h.error());
    }
    rest_ = rest_.subspan(h->size);
    return h->value;
  }
  [[nodiscard]] RELOCO_LT_RETURN(input) result<cbor_item_reader> enter(cbor_kind kind) noexcept {
    const auto i = next(kind);
    if (!i) {
      return reloco::unexpected(i.error());
    }
    return cbor_item_reader(i->content);
  }

  span<const std::byte> rest_ RELOCO_LT(input){};
};

/** @brief The value for @p label in @p map, which is the content of a map; empty if it has none, also if it is not in
 * order. */
[[nodiscard]] inline optional<cbor_item> cbor_find(span<const std::byte> map RELOCO_LIFETIMEBOUND,
                                                   std::int64_t label) noexcept {
  cbor_item_reader r(map);
  while (!r.at_end()) {
    const auto p = r.pair();
    if (!p) {
      break;
    }
    const auto n = p->key.as_integer();
    if (n && *n == label) {
      return p->value;
    }
  }
  return nullopt;
}

/** @brief The first bytes of an item. */
struct cbor_head {
  /** @brief For @p kind with @p value: the number itself, or how much follows. In the shortest form. */
  constexpr cbor_head(cbor_kind kind, std::uint64_t value) noexcept {
    const auto major = static_cast<std::byte>(static_cast<unsigned>(kind) << 5U);
    if (value < 24) {
      bytes_[0] = major | static_cast<std::byte>(value);
      return;
    }
    const unsigned power = value > 0xFFFFFFFFU ? 3 : value > 0xFFFFU ? 2 : value > 0xFFU ? 1 : 0;
    bytes_[0] = major | static_cast<std::byte>(24 + power);
    const std::size_t n = std::size_t{1} << power;
    for (std::size_t i = 0; i < n; ++i) {
      bytes_[n - i] = static_cast<std::byte>((value >> (8 * i)) & 0xFFU);
    }
    size_ += n;
  }
  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }
  [[nodiscard]] constexpr span<const std::byte> as_span() const noexcept RELOCO_LIFETIMEBOUND {
    return bytes_.as_span().first(size_);
  }

private:
  array<std::byte, 9> bytes_{};
  std::size_t size_{1};
};

/** @brief Writes items into a buffer, in the shortest form; see `cbor_item.hpp`. Whether the counts are right is not
 * checked. */
class RELOCO_POINTER cbor_item_writer {
public:
  explicit constexpr cbor_item_writer(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  template <typename T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>, int> = 0>
  cbor_item_writer &integer(T v) noexcept RELOCO_LIFETIMEBOUND {
    if constexpr (std::is_signed_v<T>) {
      if (v < 0) {
        return head(cbor_kind::negative_integer, static_cast<std::uint64_t>(-1 - static_cast<std::int64_t>(v)));
      }
    }
    return head(cbor_kind::unsigned_integer, static_cast<std::uint64_t>(v));
  }
  cbor_item_writer &boolean(bool v) noexcept RELOCO_LIFETIMEBOUND { return head(cbor_kind::simple, v ? 21 : 20); }
  cbor_item_writer &null() noexcept RELOCO_LIFETIMEBOUND { return head(cbor_kind::simple, 22); }
  cbor_item_writer &bytes(span<const std::byte> v) noexcept RELOCO_LIFETIMEBOUND {
    head(cbor_kind::bytes, v.size());
    return raw(v);
  }
  cbor_item_writer &text(string_view v) noexcept RELOCO_LIFETIMEBOUND {
    head(cbor_kind::text, v.size());
    return raw(v.as_bytes());
  }
  /** @brief So many items follow. */
  cbor_item_writer &array(std::uint64_t count) noexcept RELOCO_LIFETIMEBOUND { return head(cbor_kind::array, count); }
  /** @brief So many keys and values follow. */
  cbor_item_writer &map(std::uint64_t count) noexcept RELOCO_LIFETIMEBOUND { return head(cbor_kind::map, count); }
  cbor_item_writer &tag(std::uint64_t number) noexcept RELOCO_LIFETIMEBOUND { return head(cbor_kind::tag, number); }
  /** @brief What is CBOR already. */
  cbor_item_writer &raw(span<const std::byte> v) noexcept RELOCO_LIFETIMEBOUND {
    const auto to = take(v.size());
    if (to.size() == v.size()) {
      to.copy_from(v);
    }
    return *this;
  }
  /** @brief The place for @p size bytes that are written later; empty if there is no room. */
  [[nodiscard]] span<std::byte> take(std::size_t size) noexcept RELOCO_LIFETIMEBOUND {
    if (!ok_ || size > out_.size() - size_) {
      ok_ = false;
      return {};
    }
    size_ += size;
    return out_.subspan(size_ - size, size);
  }
  cbor_item_writer &head(cbor_kind kind, std::uint64_t value) noexcept RELOCO_LIFETIMEBOUND {
    const cbor_head h(kind, value);
    return raw(h.as_span());
  }

  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  /** @brief Turns what was written since `size()` was @p from into one item, the bytes that it was: CBOR in CBOR. */
  cbor_item_writer &wrap(std::size_t from) noexcept RELOCO_LIFETIMEBOUND {
    if (!ok_ || from > size_) {
      ok_ = false;
      return *this;
    }
    const std::size_t n = size_ - from;
    const cbor_head h(cbor_kind::bytes, n);
    if (take(h.size()).empty()) {
      return *this;
    }
    out_.copy_within(from, n, from + h.size());
    out_.subspan(from, h.size()).copy_from(h.as_span());
    return *this;
  }

  /** @brief What was written; `capacity_exceeded` if it was too much. */
  [[nodiscard]] result<span<const std::byte>> finish() const noexcept {
    if (!ok_) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return span<const std::byte>(out_.first(size_));
  }

private:
  span<std::byte> out_;
  std::size_t size_{0};
  bool ok_{true};
};

} // namespace reloco
