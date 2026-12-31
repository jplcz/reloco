// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lwm2m_content.hpp
 * @brief What LwM2M messages carry: values and their paths, in TLV, SenML (JSON and CBOR), CBOR, plain text or bytes.
 * `lwm2m.hpp` is the device that uses them.
 *
 * @code
 * lwm2m::content_writer w(buffer, coap::content_format::senml_cbor, lwm2m::path(3, 0));
 * w.add(lwm2m::path(3, 0, 9), lwm2m::value::integer(95));
 * w.add(lwm2m::path(3, 0, 13), lwm2m::value::time(now));
 * auto size = w.finish();                                              // result<std::size_t>
 *
 * // `each` gets every value; `scratch` holds texts and bytes that JSON has to decode
 * auto done = lwm2m::read_content(format, base, payload, scratch, [&](const lwm2m::path &p, const lwm2m::value &v)
 * noexcept { return set(p, v);                                                  // coap::code::changed, or what is
 * wrong
 * });
 * @endcode
 *
 * Numbers with a fraction are `value::decimal(2150, 2)`, which is 21.50: there are no floats, unless
 * `RELOCO_ENABLE_FLOAT` is defined, which adds `value::real(double)` and `as_real`. TLV and plain text do not say what
 * they hold, so a value that was read is only given a type when it is asked for one: `as_integer`, `as_text`, ...
 */

#include "array.hpp"
#include "base64.hpp"
#include "bit_ops.hpp"
#include "cbor.hpp"
#include "cbor_item.hpp"
#include "coap.hpp"
#include "data_event.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "function_ref.hpp"
#include "int_ops.hpp"
#include "json_stream.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace reloco::lwm2m {

/** @brief The text of a path, up to "/65534/65534/65534/65534". */
class path_text {
public:
  [[nodiscard]] string_view view() const noexcept RELOCO_LIFETIMEBOUND {
    return string_view(text_.as_span().first(size_));
  }

private:
  friend class path;
  constexpr void put(char c) noexcept { text_[size_++] = c; }
  array<char, 24> text_{};
  std::size_t size_{0};
};

/** @brief Names an object, an instance of it, a resource, or an instance of a resource: /3/0/9. "/" is everything. */
class path {
public:
  static constexpr std::size_t most = 4;
  constexpr path() noexcept = default;
  template <typename... Ids, std::enable_if_t<(sizeof...(Ids) > 0) && (std::is_integral_v<Ids> && ...), int> = 0>
  explicit constexpr path(Ids... ids) noexcept
      : ids_{{static_cast<std::uint16_t>(ids)...}}, depth_(static_cast<std::uint8_t>(sizeof...(Ids))) {
    static_assert(sizeof...(Ids) <= most, "lwm2m::path: at most object, instance, resource and resource instance");
  }
  /** @brief From "/3/0/9". `invalid_argument` if it is none. */
  [[nodiscard]] static result<path> parse(string_view text) noexcept {
    path p;
    if (text.empty() || text == "/") {
      return p;
    }
    if (text[0] != '/') {
      return reloco::unexpected(error::invalid_argument);
    }
    std::uint32_t number = 0;
    bool digits = false;
    for (std::size_t i = 1; i <= text.size(); ++i) {
      const char c = i < text.size() ? text[i] : '/';
      if (c == '/') {
        if (!digits || p.depth_ == most) {
          return reloco::unexpected(error::invalid_argument);
        }
        p.ids_[p.depth_++] = static_cast<std::uint16_t>(number);
        number = 0;
        digits = false;
        continue;
      }
      if (c < '0' || c > '9') {
        return reloco::unexpected(error::invalid_argument);
      }
      number = number * 10U + static_cast<std::uint32_t>(c - '0');
      if (number >= 65535U) { // that one is reserved
        return reloco::unexpected(error::invalid_argument);
      }
      digits = true;
    }
    return p;
  }

  /** @brief How many numbers it has. */
  [[nodiscard]] constexpr std::size_t depth() const noexcept { return depth_; }
  [[nodiscard]] constexpr std::uint16_t operator[](std::size_t i) const noexcept {
    RELOCO_ASSERT(i < depth_, "lwm2m::path: no such number");
    return ids_[i];
  }
  /** @brief The first @p n numbers of it. */
  [[nodiscard]] constexpr path first(std::size_t n) const noexcept {
    path p;
    for (; p.depth_ < n && p.depth_ < depth_; ++p.depth_) {
      p.ids_[p.depth_] = ids_[p.depth_];
    }
    return p;
  }
  /** @brief One level deeper. */
  [[nodiscard]] friend constexpr path operator/(path p, unsigned id) noexcept {
    RELOCO_ASSERT(p.depth_ < most, "lwm2m::path: too deep");
    p.ids_[p.depth_++] = static_cast<std::uint16_t>(id);
    return p;
  }
  /** @brief Whether @p other is this or a part of it. */
  [[nodiscard]] constexpr bool contains(const path &other) const noexcept { return other.first(depth_) == *this; }
  [[nodiscard]] path_text text() const noexcept {
    path_text t;
    if (depth_ == 0) {
      t.put('/');
    }
    for (std::size_t i = 0; i < depth_; ++i) {
      t.put('/');
      unsigned scale = 10000;
      while (scale > 1 && ids_[i] < scale) {
        scale /= 10U;
      }
      for (; scale != 0; scale /= 10U) {
        t.put(static_cast<char>('0' + ids_[i] / scale % 10U));
      }
    }
    return t;
  }

  friend constexpr bool operator==(const path &a, const path &b) noexcept {
    return a.depth_ == b.depth_ && !(a < b) && !(b < a);
  }
  friend constexpr bool operator!=(const path &a, const path &b) noexcept { return !(a == b); }
  /** @brief In the order of the numbers, and what contains something before it. */
  friend constexpr bool operator<(const path &a, const path &b) noexcept {
    for (std::size_t i = 0; i < a.depth_ && i < b.depth_; ++i) {
      if (a.ids_[i] != b.ids_[i]) {
        return a.ids_[i] < b.ids_[i];
      }
    }
    return a.depth_ < b.depth_;
  }

private:
  array<std::uint16_t, most> ids_{};
  std::uint8_t depth_{0};
};

enum class kind : std::uint8_t {
  missing, ///< There is no such resource, or it cannot be read.
  integer,
  boolean,
  decimal, ///< `number` / 10^`places`
  real,    ///< `number` has the bits of a `double`.
  text,
  opaque,
  time, ///< Seconds since 1970, UTC.
  link, ///< `number`: an object, and an instance of it in the lower 16 bits.
  raw,  ///< From TLV: `bytes` of any type.
  plain ///< From plain text, or a number in JSON: `bytes` has its characters.
};

/** @brief A value, or a view of it. */
struct RELOCO_POINTER value {
  kind type{kind::missing};
  std::uint8_t places{0};
  std::int64_t number{0};
  span<const std::byte> bytes{};

  static constexpr unsigned most_places = 9;

  [[nodiscard]] static constexpr value missing() noexcept { return {}; }
  [[nodiscard]] static constexpr value integer(std::int64_t v) noexcept { return {kind::integer, 0, v, {}}; }
  [[nodiscard]] static constexpr value boolean(bool v) noexcept { return {kind::boolean, 0, v ? 1 : 0, {}}; }
  /** @brief @p v / 10^@p places: `decimal(2150, 2)` is 21.50. At most 9 places. */
  [[nodiscard]] static constexpr value decimal(std::int64_t v, unsigned places) noexcept {
    RELOCO_ASSERT(places <= most_places, "lwm2m::value: too many places");
    return {kind::decimal, static_cast<std::uint8_t>(places), v, {}};
  }
  /** @brief The bits of a `double`. */
  [[nodiscard]] static constexpr value real_bits(std::uint64_t bits) noexcept {
    return {kind::real, 0, static_cast<std::int64_t>(bits), {}};
  }
  [[nodiscard]] static value text(string_view v RELOCO_LIFETIMEBOUND) noexcept {
    return {kind::text, 0, 0, v.as_bytes()};
  }
  [[nodiscard]] static constexpr value opaque(span<const std::byte> v RELOCO_LIFETIMEBOUND) noexcept {
    return {kind::opaque, 0, 0, v};
  }
  [[nodiscard]] static constexpr value time(std::int64_t seconds) noexcept { return {kind::time, 0, seconds, {}}; }
  [[nodiscard]] static constexpr value link(std::uint16_t object, std::uint16_t instance) noexcept {
    return {kind::link, 0, std::int64_t{object} * 65536 + instance, {}};
  }
#ifdef RELOCO_ENABLE_FLOAT
  [[nodiscard]] static value real(double v) noexcept { return real_bits(reloco::bit_cast<std::uint64_t>(v)); }
  [[nodiscard]] result<double> as_real() const noexcept {
    const auto bits = as_real_bits();
    return bits ? result<double>(reloco::bit_cast<double>(*bits)) : reloco::unexpected(bits.error());
  }
#endif

  [[nodiscard]] constexpr bool is_missing() const noexcept { return type == kind::missing; }
  /** @brief Its characters, as they are, for text of any kind. */
  [[nodiscard]] string_view characters() const noexcept { return string_view(bytes.as_chars()); }

  /** @brief A whole number, or a time. `bad_message` if it is none. */
  [[nodiscard]] result<std::int64_t> as_integer() const noexcept {
    switch (type) {
    case kind::integer:
    case kind::time:
      return number;
    case kind::raw: {
      const std::size_t n = bytes.size();
      if (n != 1 && n != 2 && n != 4 && n != 8) {
        return reloco::unexpected(error::bad_message);
      }
      std::uint64_t v = (bytes[0] & std::byte{0x80}) != std::byte{} ? ~std::uint64_t{0} : 0;
      for (const std::byte b : bytes) {
        v = v << 8U | std::to_integer<std::uint64_t>(b);
      }
      return static_cast<std::int64_t>(v);
    }
    default: {
      const auto v = as_decimal(0, true);
      return v;
    }
    }
  }
  [[nodiscard]] result<bool> as_boolean() const noexcept {
    if (type == kind::boolean) {
      return number != 0;
    }
    if (type == kind::plain && (characters() == "true" || characters() == "false")) {
      return characters() == "true";
    }
    const auto v = as_integer();
    if (!v || (*v != 0 && *v != 1)) {
      return reloco::unexpected(error::bad_message);
    }
    return *v == 1;
  }
  /** @brief The number times 10^@p to, rounded: 21.5 is 2150 with 2 places. `out_of_range` if it does not fit;
   * `bad_message` if it is no number, or, with @p exact, not a whole one. */
  [[nodiscard]] result<std::int64_t> as_decimal(unsigned to, bool exact = false) const noexcept {
    RELOCO_ASSERT(to <= most_places, "lwm2m::value: too many places");
    switch (type) {
    case kind::integer:
    case kind::time:
      return scaled(number < 0, magnitude(number), 0, to, exact);
    case kind::decimal:
      return scaled(number < 0, magnitude(number), places, to, exact);
    case kind::real:
      return from_bits(static_cast<std::uint64_t>(number), to, exact);
    case kind::raw: {
      const auto bits = as_real_bits();
      return bits ? from_bits(*bits, to, exact) : reloco::unexpected(bits.error());
    }
    case kind::plain:
      return from_text(characters(), to, exact);
    default:
      return reloco::unexpected(error::bad_message);
    }
  }
  /** @brief The bits of the nearest `double`. */
  [[nodiscard]] result<std::uint64_t> as_real_bits() const noexcept {
    if (type == kind::real) {
      return static_cast<std::uint64_t>(number);
    }
    if (type == kind::raw) {
      std::uint64_t v = 0;
      for (const std::byte b : bytes.first(std::min<std::size_t>(bytes.size(), 8))) {
        v = v << 8U | std::to_integer<std::uint64_t>(b);
      }
      return bytes.size() == 8 ? result<std::uint64_t>(v)
             : bytes.size() == 4
                 ? result<std::uint64_t>(reloco::detail::cbor_single_to_double(static_cast<std::uint32_t>(v)))
                 : reloco::unexpected(error::bad_message);
    }
    if (type == kind::integer || type == kind::time || type == kind::decimal) {
      return to_bits(number, type == kind::decimal ? places : 0U);
    }
    if (type == kind::plain) {
      const auto v = from_text(characters(), most_places, false);
      if (v) {
        return to_bits(*v, most_places);
      }
      const auto whole = from_text(characters(), 0, false); // too large for that many places
      return whole ? result<std::uint64_t>(to_bits(*whole, 0)) : reloco::unexpected(whole.error());
    }
    return reloco::unexpected(error::bad_message);
  }
  /** @brief Text; `bad_message` if it is none, or not UTF-8. */
  [[nodiscard]] result<string_view> as_text() const noexcept {
    if ((type != kind::text && type != kind::raw && type != kind::plain) || !characters().is_valid_utf8()) {
      return reloco::unexpected(error::bad_message);
    }
    return characters();
  }
  /** @brief Bytes. In plain text they would be base64, which is refused. */
  [[nodiscard]] result<span<const std::byte>> as_opaque() const noexcept {
    if (type != kind::opaque && type != kind::raw) {
      return reloco::unexpected(error::bad_message);
    }
    return bytes;
  }
  /** @brief The path of the instance to which it links. */
  [[nodiscard]] result<path> as_link() const noexcept {
    if (type == kind::link) {
      return path(number >> 16U & 0xFFFF, number & 0xFFFF);
    }
    if (type == kind::raw && bytes.size() == 4) {
      return path(std::to_integer<unsigned>(bytes[0]) << 8U | std::to_integer<unsigned>(bytes[1]),
                  std::to_integer<unsigned>(bytes[2]) << 8U | std::to_integer<unsigned>(bytes[3]));
    }
    if (type == kind::plain || type == kind::text) {
      const string_view all = characters();
      const std::size_t colon = all.find(':');
      if (colon != string_view::npos) {
        const auto object = from_text(all.substr(0, colon), 0, true);
        const auto instance = from_text(all.substr(colon + 1), 0, true);
        if (object && instance && *object >= 0 && *object <= 65535 && *instance >= 0 && *instance <= 65535) {
          return path(*object, *instance);
        }
      }
    }
    return reloco::unexpected(error::bad_message);
  }

  /** @brief @p v / 10^@p places as the bits of the nearest `double`. */
  [[nodiscard]] static constexpr std::uint64_t to_bits(std::int64_t v, unsigned places) noexcept {
    const std::uint64_t all = magnitude(v);
    if (all == 0) {
      return 0;
    }
    const std::uint64_t by = power(places);
    std::uint64_t digits = all / by; // binary ones, of which there are 55 in the end, and the lowest is "or more"
    std::uint64_t rest = all % by;
    int exponent = 0;
    bool more = false;
    while (digits >= (std::uint64_t{1} << 55U)) {
      more = more || (digits & 1U) != 0;
      digits >>= 1U;
      ++exponent;
    }
    while (digits < (std::uint64_t{1} << 54U)) {
      rest *= 2U; // below 2^31
      digits = digits * 2U + (rest >= by ? 1U : 0U);
      rest = rest >= by ? rest - by : rest;
      --exponent;
    }
    digits |= more || rest != 0 ? 1U : 0U;
    const std::uint64_t low = digits & 3U;
    digits >>= 2U;
    exponent += 2;
    if (low == 3U || (low == 2U && (digits & 1U) != 0)) {
      ++digits;
    }
    // 1.x * 2^(exponent + 52); a carry out of the digits goes on into the exponent, as it should
    return (v < 0 ? std::uint64_t{1} << 63U : 0U) + (static_cast<std::uint64_t>(exponent + 52 + 1023 - 1) << 52U) +
           digits;
  }

private:
  [[nodiscard]] static constexpr std::uint64_t magnitude(std::int64_t v) noexcept {
    return v < 0 ? ~static_cast<std::uint64_t>(v) + 1U : static_cast<std::uint64_t>(v);
  }
  [[nodiscard]] static constexpr std::uint64_t power(unsigned places) noexcept {
    std::uint64_t p = 1;
    for (; places != 0; --places) {
      p *= 10U;
    }
    return p;
  }
  [[nodiscard]] static result<std::int64_t> with_sign(bool minus, std::uint64_t v) noexcept {
    if (v > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())) {
      return reloco::unexpected(error::out_of_range);
    }
    return minus ? -static_cast<std::int64_t>(v) : static_cast<std::int64_t>(v);
  }
  /** @brief @p v / 10^@p from, times 10^@p to. */
  [[nodiscard]] static result<std::int64_t> scaled(bool minus, std::uint64_t v, unsigned from, unsigned to,
                                                   bool exact) noexcept {
    if (from <= to) {
      const std::uint64_t by = power(to - from);
      if (v > (std::numeric_limits<std::uint64_t>::max)() / by) {
        return reloco::unexpected(error::out_of_range);
      }
      return with_sign(minus, v * by);
    }
    const std::uint64_t by = power(from - to);
    if (exact && v % by != 0) {
      return reloco::unexpected(error::bad_message);
    }
    return with_sign(minus, v / by + (v % by >= by - by / 2U ? 1U : 0U));
  }
  [[nodiscard]] static result<std::int64_t> from_bits(std::uint64_t bits, unsigned to, bool exact) noexcept {
    const bool minus = (bits >> 63U) != 0;
    const int exponent = static_cast<int>(bits >> 52U & 0x7FFU) - 1023 - 52;
    const std::uint64_t digits = (bits & ((std::uint64_t{1} << 52U) - 1U)) | std::uint64_t{1} << 52U;
    if (exponent > 10) { // from 2^63; also infinity and what is no number
      return reloco::unexpected(error::out_of_range);
    }
    if (exponent >= 0) {
      return scaled(minus, digits << static_cast<unsigned>(exponent), 0, to, exact);
    }
    const auto below = static_cast<unsigned>(-exponent);
    std::uint64_t whole = below < 64 ? digits >> below : 0;
    std::uint64_t part = below < 64 ? digits & ((std::uint64_t{1} << below) - 1U) : digits;
    if (exact && part != 0 && (bits << 1U) != 0) {
      return reloco::unexpected(error::bad_message);
    }
    // part / 2^below, as 34 bits: with 30 for the power of ten they fit, and 9 places need no more
    part = below > 97 ? 0 : below > 34 ? part >> std::min(below - 34U, 63U) : part << (34U - below);
    const std::uint64_t by = power(to);
    part = (part * by + (std::uint64_t{1} << 33U)) >> 34U;
    if (part >= by) {
      ++whole;
      part = 0;
    }
    const auto high = scaled(false, whole, 0, to, false);
    if (!high) {
      return high;
    }
    return with_sign(minus, static_cast<std::uint64_t>(*high) + part); // each below 2^63
  }
  /** @brief "-21.5e3". */
  [[nodiscard]] static result<std::int64_t> from_text(string_view text, unsigned to, bool exact) noexcept {
    const bool minus = !text.empty() && text[0] == '-';
    std::uint64_t v = 0;
    int places = 0; // of v
    std::size_t i = minus ? 1 : 0;
    bool any = false;
    bool point = false;
    bool lost = false; // digits that are not in v
    bool half = false; // the first of them was at least 5
    for (; i < text.size(); ++i) {
      const char c = text[i];
      if (c == '.' && !point) {
        point = true;
        continue;
      }
      if (c < '0' || c > '9') {
        break;
      }
      any = true;
      const auto digit = static_cast<std::uint64_t>(c - '0');
      if (v > (std::numeric_limits<std::uint64_t>::max)() / 10U - 1U) {
        if (!point) {
          return reloco::unexpected(error::out_of_range);
        }
        lost = lost || digit != 0;
        continue; // of no importance after 19 others
      }
      v = v * 10U + digit;
      places += point ? 1 : 0;
    }
    if (any && i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
      ++i;
      const bool down = i < text.size() && text[i] == '-';
      i += i < text.size() && (down || text[i] == '+') ? 1U : 0U;
      int by = 0;
      any = false;
      for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i) {
        any = true;
        by = std::min(by * 10 + (text[i] - '0'), 1000);
      }
      places += down ? by : -by;
    }
    if (!any || i != text.size()) {
      return reloco::unexpected(error::bad_message);
    }
    for (; places > static_cast<int>(to) && v != 0; --places) { // rounds once, at the last one
      half = v % 10U >= 5U;
      lost = lost || v % 10U != 0;
      v /= 10U;
    }
    if (v == 0 && places > static_cast<int>(to)) {
      half = false;
    }
    if (exact && lost) {
      return reloco::unexpected(error::bad_message);
    }
    if (v == 0 || half) {
      return with_sign(minus, half ? v + 1U : v);
    }
    for (; places < static_cast<int>(to); ++places) {
      if (v > (std::numeric_limits<std::uint64_t>::max)() / 10U) {
        return reloco::unexpected(error::out_of_range);
      }
      v *= 10U;
    }
    return with_sign(minus, v);
  }
};

namespace detail {

/** @brief Characters into a buffer; whether all of them had room is seen at the end. */
class RELOCO_POINTER text_writer {
public:
  explicit text_writer(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}
  text_writer &operator<<(string_view text) noexcept RELOCO_LIFETIMEBOUND {
    if (text.size() > out_.size() - size_) {
      ok_ = false;
    }
    if (ok_) {
      out_.subspan(size_, text.size()).copy_from(text.as_bytes());
      size_ += text.size();
    }
    return *this;
  }
  text_writer &number(std::int64_t v, unsigned places = 0) noexcept RELOCO_LIFETIMEBOUND {
    array<char, 24> digits{};
    std::size_t at = digits.size();
    std::uint64_t rest = v < 0 ? ~static_cast<std::uint64_t>(v) + 1U : static_cast<std::uint64_t>(v);
    for (unsigned i = 0; rest != 0 || i <= places; ++i) {
      if (i == places && i != 0) {
        digits[--at] = '.';
      }
      digits[--at] = static_cast<char>('0' + rest % 10U);
      rest /= 10U;
    }
    if (v < 0) {
      digits[--at] = '-';
    }
    return *this << string_view(digits.as_span().subspan(at));
  }
  [[nodiscard]] bool ok() const noexcept { return ok_; }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }

private:
  span<std::byte> out_;
  std::size_t size_{0};
  bool ok_{true};
};

/** @brief The digits of a value that is a number, a time or a link. */
class value_text {
public:
  explicit value_text(const value &v) noexcept {
    text_writer w(text_.as_span());
    if (v.type == kind::link) {
      w.number(v.number >> 16U).operator<<(":").number(v.number & 0xFFFF);
    } else {
      w.number(v.number, v.type == kind::decimal ? v.places : 0U);
    }
    size_ = w.size();
  }
  [[nodiscard]] string_view view() const noexcept RELOCO_LIFETIMEBOUND {
    return string_view(text_.as_span().first(size_).as_chars());
  }

private:
  array<std::byte, 24> text_{};
  std::size_t size_{0};
};

} // namespace detail

/** @brief Writes values into a buffer. They must be added in the order of their paths, all of them parts of @p base
 * (or @p base itself). Plain text, bytes and CBOR hold only one, whose path is @p base. */
class RELOCO_POINTER content_writer {
public:
  content_writer(span<std::byte> out RELOCO_LIFETIMEBOUND, coap::content_format format, const path &base) noexcept
      : out_(out), format_(format), base_(base) {
    if (format_ == coap::content_format::senml_json) {
      put_byte(static_cast<std::byte>('['));
    }
  }

  /** @brief Whether @p f is a format that holds many values. */
  [[nodiscard]] static constexpr bool holds_many(coap::content_format f) noexcept {
    return f == coap::content_format::lwm2m_tlv || f == coap::content_format::senml_json ||
           f == coap::content_format::senml_cbor;
  }

  void add(const path &p, const value &v) noexcept {
    RELOCO_ASSERT(base_.contains(p) && !v.is_missing(), "lwm2m: a value in the wrong place");
    ++count_;
    switch (format_) {
    case coap::content_format::lwm2m_tlv:
      add_tlv(p, v);
      break;
    case coap::content_format::senml_json:
      add_json(p, v);
      break;
    case coap::content_format::senml_cbor:
      add_cbor(p, v);
      break;
    default:
      if (count_ != 1) {
        fail(error::invalid_state);
        return;
      }
      add_single(v);
    }
  }
  /** @brief The size of what was written. `capacity_exceeded` if it did not fit; `unsupported_operation` if the format
   * cannot hold a value of that type. */
  [[nodiscard]] result<std::size_t> finish() noexcept {
    switch (format_) {
    case coap::content_format::lwm2m_tlv:
      close(0);
      break;
    case coap::content_format::senml_json:
      put_byte(static_cast<std::byte>(']'));
      break;
    case coap::content_format::senml_cbor:
      insert(0, cbor_head(cbor_kind::array, count_).as_span());
      break;
    default:
      break;
    }
    return status_ ? result<std::size_t>(size_) : reloco::unexpected(status_.error());
  }

private:
  void fail(error e) noexcept {
    if (status_) {
      status_ = reloco::unexpected(e);
    }
  }
  void put(span<const std::byte> bytes) noexcept { insert(size_, bytes); }
  void put_byte(std::byte b) noexcept {
    const array<std::byte, 1> one{b};
    put(one.as_span());
  }
  /** @brief Puts @p bytes at @p at, before what is there. */
  void insert(std::size_t at, span<const std::byte> bytes) noexcept {
    if (bytes.size() > out_.size() - size_) {
      fail(error::capacity_exceeded);
    }
    if (status_) {
      out_.copy_within(at, size_ - at, at + bytes.size());
      out_.subspan(at, bytes.size()).copy_from(bytes);
      size_ += bytes.size();
    }
  }

  // ---- TLV ----

  enum tlv : unsigned { object_instance = 0x00, resource_instance = 0x40, multiple = 0x80, resource = 0xC0 };
  /** @brief Puts the head of an entry before its content, which begins at @p from. */
  void head(std::size_t from, unsigned type, std::uint16_t id) noexcept {
    const std::size_t n = size_ - from;
    array<std::byte, 6> h{};
    std::size_t at = 1;
    if (id > 255) {
      type |= 0x20U;
      h[at++] = static_cast<std::byte>(id >> 8U);
    }
    h[at++] = static_cast<std::byte>(id & 0xFFU);
    if (n < 8) {
      type |= static_cast<unsigned>(n);
    } else {
      const unsigned bytes = n < 256 ? 1 : n < 65536 ? 2 : 3;
      if (n >= 1U << 24U) {
        fail(error::capacity_exceeded);
      }
      type |= bytes << 3U;
      for (unsigned i = bytes; i != 0; --i) {
        h[at++] = static_cast<std::byte>(n >> (8U * (i - 1U)) & 0xFFU);
      }
    }
    h[0] = static_cast<std::byte>(type);
    insert(from, h.as_span().first(at));
  }
  /** @brief Ends the entries that hold others, down to the first @p keep. */
  void close(std::size_t keep) noexcept {
    for (; open_count_ > keep; --open_count_) {
      const open_entry e = open_[open_count_ - 1];
      head(e.from, e.depth == 2 ? object_instance : multiple, last_[e.depth - 1]);
    }
  }
  void add_tlv(const path &p, const value &v) noexcept {
    if (base_.depth() == 0 || p.depth() < 3) {
      fail(error::unsupported_operation);
      return;
    }
    std::size_t keep = 0;
    while (keep < open_count_ && last_.first(open_[keep].depth).contains(p)) {
      ++keep;
    }
    close(keep);
    last_ = p;
    // An instance holds resources, and a resource with instances holds those, unless they are asked for alone.
    for (const std::size_t depth : {std::size_t{2}, std::size_t{3}}) {
      const bool holds = p.depth() > depth && base_.depth() < depth + (depth == 3 ? 1U : 0U);
      const bool is_open = open_count_ != 0 && open_[open_count_ - 1].depth >= depth;
      if (holds && !is_open) {
        open_[open_count_++] = {size_, depth};
      }
    }
    const std::size_t from = size_;
    put_raw(v);
    head(from, p.depth() == 4 ? resource_instance : resource, p[p.depth() - 1]);
  }
  void put_number(std::uint64_t v, std::size_t bytes) noexcept {
    array<std::byte, 8> all{};
    for (std::size_t i = 0; i < bytes; ++i) {
      all[i] = static_cast<std::byte>(v >> (8U * (bytes - 1U - i)) & 0xFFU);
    }
    put(all.as_span().first(bytes));
  }
  void put_raw(const value &v) noexcept {
    switch (v.type) {
    case kind::integer:
    case kind::time: {
      const std::int64_t n = v.number;
      put_number(static_cast<std::uint64_t>(n), n >= -128 && n < 128                     ? 1
                                                : n >= -32768 && n < 32768               ? 2
                                                : n >= -2147483648LL && n < 2147483648LL ? 4
                                                                                         : 8);
      break;
    }
    case kind::boolean:
      put_number(static_cast<std::uint64_t>(v.number), 1);
      break;
    case kind::link:
      put_number(static_cast<std::uint64_t>(v.number), 4);
      break;
    case kind::decimal:
    case kind::real:
      put_number(v.as_real_bits().value_or(0), 8);
      break;
    default:
      put(v.bytes);
    }
  }

  // ---- SenML ----

  /** @brief What @p p has after the base, without a slash before it if @p base ends with one. */
  [[nodiscard]] static string_view name_in(const path_text &whole RELOCO_LIFETIMEBOUND, const path &base) noexcept {
    const std::size_t skip = base.depth() == 0 ? 1 : base.text().view().size() + 1U;
    return whole.view().size() <= skip ? string_view() : whole.view().substr(skip);
  }
  void add_json(const path &p, const value &v) noexcept {
    if (count_ != 1) {
      put_byte(static_cast<std::byte>(','));
    }
    if (!status_) {
      return;
    }
    buffer_sink sink(out_.subspan(size_));
    json_writer w(sink);
    w.begin_object();
    const path_text name = p.text();
    const string_view rest = name_in(name, base_);
    if (count_ == 1) {
      const path_text base = base_.text();
      w.key("bn");
      if (rest.empty() || base_.depth() == 0) {
        w.string(base.view());
      } else {
        array<std::byte, 25> text{};
        detail::text_writer t(text.as_span());
        t << base.view() << "/";
        const std::size_t size = t.size();
        w.string(string_view(text.as_span().first(size).as_chars()));
      }
    }
    if (!rest.empty()) {
      w.key("n").string(rest);
    }
    switch (v.type) {
    case kind::integer:
    case kind::time:
      w.key("v").integer(v.number);
      break;
    case kind::decimal:
      w.key("v").number_text(detail::value_text(v).view());
      break;
    case kind::real:
      w.key("v").float_bits(static_cast<std::uint64_t>(v.number));
      break;
    case kind::boolean:
      w.key("vb").boolean(v.number != 0);
      break;
    case kind::link:
      w.key("vlo").string(detail::value_text(v).view());
      break;
    case kind::plain:
    case kind::text:
      w.key("vs").string(v.characters());
      break;
    default:
      w.key("vd").bytes(v.bytes);
    }
    w.end_object();
    const auto done = w.finish();
    if (!done) {
      fail(done.error());
      return;
    }
    size_ += sink.size();
  }
  void add_cbor(const path &p, const value &v) noexcept {
    if (!status_) {
      return;
    }
    cbor_item_writer w(out_.subspan(size_));
    const path_text name = p.text();
    const string_view rest = name_in(name, base_);
    w.map(1U + (count_ == 1 ? 1U : 0U) + (rest.empty() ? 0U : 1U));
    if (count_ == 1) {
      const path_text base = base_.text();
      const bool slash = !rest.empty() && base_.depth() != 0;
      w.integer(-2).head(cbor_kind::text, base.view().size() + (slash ? 1U : 0U)).raw(base.view().as_bytes());
      if (slash) {
        w.raw(string_view("/").as_bytes());
      }
    }
    if (!rest.empty()) {
      w.integer(0).text(rest);
    }
    switch (v.type) {
    case kind::integer:
    case kind::time:
    case kind::decimal:
    case kind::real:
      w.integer(2);
      break;
    case kind::boolean:
      w.integer(4);
      break;
    case kind::link:
      w.text("vlo");
      break;
    case kind::plain:
    case kind::text:
      w.integer(3);
      break;
    default:
      w.integer(8);
    }
    put_item(w, v);
    if (const auto done = w.finish(); !done) {
      fail(done.error());
    }
    size_ += status_ ? w.size() : 0U;
  }
  static void put_item(cbor_item_writer &w, const value &v) noexcept {
    switch (v.type) {
    case kind::integer:
    case kind::time:
      w.integer(v.number);
      break;
    case kind::decimal:
    case kind::real: {
      const auto f = reloco::detail::cbor_shortest_float(v.as_real_bits().value_or(0));
      array<std::byte, 9> bytes{};
      bytes[0] = static_cast<std::byte>(f.width == 2 ? 0xF9 : f.width == 4 ? 0xFA : 0xFB);
      for (std::size_t i = 0; i < f.width; ++i) {
        bytes[f.width - i] = static_cast<std::byte>(f.bits >> (8U * i) & 0xFFU);
      }
      w.raw(bytes.as_span().first(saturating_sum(std::size_t{f.width}, 1U)));
      break;
    }
    case kind::boolean:
      w.boolean(v.number != 0);
      break;
    case kind::link:
      w.text(detail::value_text(v).view());
      break;
    case kind::plain:
    case kind::text:
      w.text(v.characters());
      break;
    default:
      w.bytes(v.bytes);
    }
  }

  // ---- one value ----

  void add_single(const value &v) noexcept {
    const bool is_text = v.type == kind::text || v.type == kind::plain;
    const bool is_bytes = v.type == kind::opaque || v.type == kind::raw;
    if (format_ == coap::content_format::cbor) {
      cbor_item_writer w(out_.subspan(size_));
      if (v.type == kind::time) {
        w.tag(1);
      }
      put_item(w, v);
      if (const auto done = w.finish(); !done) {
        fail(done.error());
        return;
      }
      size_ += w.size();
    } else if (format_ == coap::content_format::octet_stream && is_bytes) {
      put(v.bytes);
    } else if (format_ != coap::content_format::text || is_bytes) {
      fail(error::unsupported_operation);
    } else if (is_text) {
      put(v.bytes);
    } else if (v.type == kind::real) {
      buffer_sink sink(out_.subspan(size_));
      json_writer w(sink);
      w.float_bits(static_cast<std::uint64_t>(v.number));
      if (const auto done = w.finish(); !done) {
        fail(done.error());
        return;
      }
      size_ += sink.size();
    } else {
      const detail::value_text digits(v);
      put(digits.view().as_bytes());
    }
  }

  struct open_entry {
    std::size_t from{0};
    std::size_t depth{0}; // of the path that it is
  };
  span<std::byte> out_;
  std::size_t size_{0};
  coap::content_format format_;
  path base_;
  path last_{};
  array<open_entry, 2> open_{};
  std::size_t open_count_{0};
  std::size_t count_{0};
  result<void> status_{};
};

namespace detail {

/** @brief Gets the values of a message one by one, and says `coap::code::changed` to go on, or what is wrong. */
using value_handler = function_ref<coap::code(const path &, const value &)>;

struct RELOCO_POINTER tlv_entry {
  unsigned type{0}; // the two highest bits
  std::uint16_t id{0};
  span<const std::byte> content{};
  span<const std::byte> rest{}; // after it
};
/** @brief The first one of @p in, which is not empty. */
[[nodiscard]] inline result<tlv_entry> next_tlv(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
  const auto type = std::to_integer<unsigned>(in[0]);
  const std::size_t id_size = (type & 0x20U) != 0 ? 2 : 1;
  const std::size_t length_size = type >> 3U & 3U;
  if (in.size() < 1U + id_size + length_size) {
    return reloco::unexpected(error::bad_message);
  }
  const auto number = [&in](std::size_t from, std::size_t n) noexcept {
    std::size_t v = 0;
    for (const std::byte b : in.subspan(from, n)) {
      v = v << 8U | std::to_integer<std::size_t>(b);
    }
    return v;
  };
  tlv_entry e;
  e.type = type & 0xC0U;
  e.id = static_cast<std::uint16_t>(number(1, id_size));
  const std::size_t size = length_size == 0 ? type & 7U : number(1U + id_size, length_size);
  const span<const std::byte> rest = in.subspan(1U + id_size + length_size);
  if (size > rest.size() || e.id == 65535) {
    return reloco::unexpected(error::bad_message);
  }
  e.content = rest.first(size);
  e.rest = rest.subspan(size);
  return e;
}
/** @brief The instances of the resource @p base. */
[[nodiscard]] inline coap::code read_tlv_instances(const path &base, span<const std::byte> in,
                                                   value_handler each) noexcept {
  while (!in.empty()) {
    const auto e = next_tlv(in);
    if (!e || e->type != 0x40U) {
      return coap::code::bad_request;
    }
    in = e->rest;
    if (const coap::code c = each(base / e->id, {kind::raw, 0, 0, e->content}); c != coap::code::changed) {
      return c;
    }
  }
  return coap::code::changed;
}
/** @brief The resources of the instance @p base. */
[[nodiscard]] inline coap::code read_tlv_resources(const path &base, span<const std::byte> in,
                                                   value_handler each) noexcept {
  while (!in.empty()) {
    const auto e = next_tlv(in);
    if (!e || (e->type != 0xC0U && e->type != 0x80U)) {
      return coap::code::bad_request;
    }
    in = e->rest;
    const coap::code c = e->type == 0x80U ? read_tlv_instances(base / e->id, e->content, each)
                                          : each(base / e->id, {kind::raw, 0, 0, e->content});
    if (c != coap::code::changed) {
      return c;
    }
  }
  return coap::code::changed;
}
[[nodiscard]] inline coap::code read_tlv(const path &base, span<const std::byte> in, value_handler each) noexcept {
  switch (base.depth()) {
  case 1:
    while (!in.empty()) {
      const auto e = next_tlv(in);
      if (!e || e->type != 0) {
        return coap::code::bad_request;
      }
      in = e->rest;
      if (const coap::code c = read_tlv_resources(base / e->id, e->content, each); c != coap::code::changed) {
        return c;
      }
    }
    return coap::code::changed;
  case 2:
    return read_tlv_resources(base, in, each);
  case 3: { // the resource, or only its instances
    const bool instances = !in.empty() && (in[0] & std::byte{0xC0}) == std::byte{0x40};
    return instances ? read_tlv_instances(base, in, each) : read_tlv_resources(base.first(2), in, each);
  }
  case 4:
    return read_tlv_instances(base.first(3), in, each);
  default:
    return coap::code::bad_request;
  }
}

/** @brief The names in SenML: a base that stays, and the end of it, which is one record's own. */
class senml_name {
public:
  /** @brief False if it is too long to be a path. */
  [[nodiscard]] bool set_base(string_view text) noexcept {
    size_ = 0;
    return add(text);
  }
  [[nodiscard]] result<path> with(string_view name) const noexcept {
    senml_name whole = *this;
    if (!whole.add(name)) {
      return reloco::unexpected(error::invalid_argument);
    }
    string_view text(whole.text_.as_span().first(whole.size_));
    if (text.size() > 1 && text.ends_with('/')) {
      text = text.substr(0, text.size() - 1U);
    }
    return path::parse(text);
  }

private:
  [[nodiscard]] bool add(string_view text) noexcept {
    if (text.size() > text_.size() - size_) {
      return false;
    }
    text_.as_span().subspan(size_, text.size()).copy_from(span<const char>(text));
    size_ += text.size();
    return true;
  }
  array<char, 32> text_{};
  std::size_t size_{0};
};

[[nodiscard]] inline coap::code read_senml_cbor(span<const std::byte> in, value_handler each) noexcept {
  cbor_item_reader all(in);
  auto records = all.array();
  if (!records || !all.at_end()) {
    return coap::code::bad_request;
  }
  senml_name base;
  while (!records->at_end()) {
    auto record = records->map();
    if (!record) {
      return coap::code::bad_request;
    }
    string_view name;
    value v;
    while (!record->at_end()) {
      const auto pair = record->pair();
      if (!pair) {
        return coap::code::bad_request;
      }
      const cbor_item &key = pair->key;
      const cbor_item &item = pair->value;
      if (key.kind == cbor_kind::text) {
        const string_view label(key.content.as_chars());
        if (label == "vlo" && item.kind == cbor_kind::text) {
          v = {kind::plain, 0, 0, item.content};
        } else if (label.ends_with('_') || label == "vlo") { // whoever does not know it must not go on
          return coap::code::bad_request;
        }
        continue;
      }
      const auto label = key.as_integer();
      if (!label) {
        return coap::code::bad_request;
      }
      const string_view text(item.content.as_chars());
      const bool is_text = item.kind == cbor_kind::text;
      bool good = true;
      switch (*label) {
      case -2:
        good = is_text && base.set_base(text);
        break;
      case 0:
        good = is_text;
        name = text;
        break;
      case 2:
        if (item.kind == cbor_kind::floating) {
          v = value::real_bits(
              item.content.size() == 2   ? reloco::detail::cbor_half_to_double(static_cast<std::uint16_t>(item.value))
              : item.content.size() == 4 ? reloco::detail::cbor_single_to_double(static_cast<std::uint32_t>(item.value))
                                         : item.value);
        } else {
          const auto number = item.as_integer();
          good = number.has_value();
          v = value::integer(number.value_or(0));
        }
        break;
      case 3:
        good = is_text;
        v = {kind::text, 0, 0, item.content};
        break;
      case 4:
        good = item.kind == cbor_kind::simple && (item.value == 20 || item.value == 21);
        v = value::boolean(item.value == 21);
        break;
      case 8:
        good = item.kind == cbor_kind::bytes;
        v = {kind::opaque, 0, 0, item.content};
        break;
      default: // units and times
        break;
      }
      if (!good) {
        return coap::code::bad_request;
      }
    }
    const auto where = base.with(name);
    if (!where) {
      return coap::code::bad_request;
    }
    if (const coap::code c = each(*where, v); c != coap::code::changed) {
      return c;
    }
  }
  return coap::code::changed;
}

/** @brief The text of @p e, which goes to @p scratch if it has escapes. */
[[nodiscard]] inline result<string_view> json_text(data_event e RELOCO_LIFETIMEBOUND,
                                                   span<std::byte> scratch RELOCO_LIFETIMEBOUND) noexcept {
  if (e.kind != data_kind::text) {
    return reloco::unexpected(error::bad_message);
  }
  if (!e.encoded) {
    return e.text();
  }
  const auto n = json_reader::decode_string(e, scratch.as_chars());
  return n ? result<string_view>(string_view(scratch.first(*n).as_chars())) : reloco::unexpected(n.error());
}
[[nodiscard]] inline coap::code read_senml_json(span<const std::byte> in, span<std::byte> scratch,
                                                value_handler each) noexcept {
  json_reader r(string_view(in.as_chars()));
  auto e = r.next();
  if (!e || e->kind != data_kind::begin_array) {
    return coap::code::bad_request;
  }
  senml_name base;
  for (;;) {
    e = r.next();
    if (e && e->kind == data_kind::end_array) {
      return r.next() ? coap::code::changed : coap::code::bad_request;
    }
    if (!e || e->kind != data_kind::begin_object) {
      return coap::code::bad_request;
    }
    // A name is short, so that its escapes go to a place of their own; the value has the scratch buffer.
    array<std::byte, 32> name_room{};
    string_view name;
    value v;
    for (;;) {
      const auto key = r.next();
      if (key && key->kind == data_kind::end_object) {
        break;
      }
      array<std::byte, 16> key_room{};
      const auto label = key ? json_text(*key, key_room.as_span()) : result<string_view>(string_view());
      const auto item = r.next();
      if (!key || !label || !item || label->ends_with('_')) {
        return coap::code::bad_request;
      }
      if (item->kind == data_kind::begin_array || item->kind == data_kind::begin_object) {
        return coap::code::bad_request;
      }
      if (*label == "bn") {
        array<std::byte, 32> room{};
        const auto text = json_text(*item, room.as_span());
        if (!text || !base.set_base(*text)) {
          return coap::code::bad_request;
        }
      } else if (*label == "n") {
        const auto text = json_text(*item, name_room.as_span());
        if (!text) {
          return coap::code::bad_request;
        }
        name = *text;
      } else if (*label == "v") {
        switch (item->kind) {
        case data_kind::integer:
          v = value::integer(item->as_int64());
          break;
        case data_kind::unsigned_integer:
          if (item->as_uint64() > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())) {
            return coap::code::bad_request;
          }
          v = value::integer(static_cast<std::int64_t>(item->as_uint64()));
          break;
        case data_kind::number_text:
          v = {kind::plain, 0, 0, item->raw};
          break;
        default:
          return coap::code::bad_request;
        }
      } else if (*label == "vb") {
        if (item->kind != data_kind::boolean) {
          return coap::code::bad_request;
        }
        v = value::boolean(item->boolean);
      } else if (*label == "vs" || *label == "vlo") {
        const auto text = json_text(*item, scratch);
        if (!text) {
          return text.error() == error::capacity_exceeded ? coap::code::request_entity_too_large
                                                          : coap::code::bad_request;
        }
        v = {*label == "vs" ? kind::text : kind::plain, 0, 0, text->as_bytes()};
      } else if (*label == "vd") {
        if (item->kind != data_kind::text || item->encoded) {
          return coap::code::bad_request;
        }
        const string_view coded = item->text();
        // The standard is the alphabet for URLs, without padding (RFC 8428, 4.3), but some send the other one.
        const bool padded = coded.ends_with('=');
        const bool other = coded.find('+') != string_view::npos || coded.find('/') != string_view::npos;
        const auto n = base64_decode(coded, scratch,
                                     other ? (padded ? base64_variant::standard : base64_variant::standard_unpadded)
                                           : (padded ? base64_variant::url : base64_variant::url_unpadded));
        if (!n) {
          return n.error() == error::capacity_exceeded ? coap::code::request_entity_too_large : coap::code::bad_request;
        }
        v = {kind::opaque, 0, 0, scratch.first(*n)};
      }
    }
    const auto where = base.with(name);
    if (!where) {
      return coap::code::bad_request;
    }
    if (const coap::code c = each(*where, v); c != coap::code::changed) {
      return c;
    }
  }
}

[[nodiscard]] inline coap::code read_values(coap::content_format format, const path &base, span<const std::byte> in,
                                            span<std::byte> scratch, value_handler each) noexcept {
  switch (format) {
  case coap::content_format::lwm2m_tlv:
    return read_tlv(base, in, each);
  case coap::content_format::senml_cbor:
    return read_senml_cbor(in, each);
  case coap::content_format::senml_json:
    return read_senml_json(in, scratch, each);
  case coap::content_format::text:
  case coap::content_format::octet_stream:
  case coap::content_format::cbor:
    break;
  default:
    return coap::code::unsupported_content_format;
  }
  if (base.depth() < 3) {
    return coap::code::bad_request;
  }
  if (format != coap::content_format::cbor) {
    return each(base, {format == coap::content_format::text ? kind::plain : kind::opaque, 0, 0, in});
  }
  cbor_item_reader all(in);
  if (all.next_is(cbor_kind::tag)) { // a time
    if (all.tag().value_or(0) != 1) {
      return coap::code::bad_request;
    }
  }
  const auto item = all.next();
  if (!item || !all.at_end()) {
    return coap::code::bad_request;
  }
  switch (item->kind) {
  case cbor_kind::unsigned_integer:
  case cbor_kind::negative_integer: {
    const auto number = item->as_integer();
    return number ? each(base, value::integer(*number)) : coap::code::bad_request;
  }
  case cbor_kind::text:
    return each(base, {kind::text, 0, 0, item->content});
  case cbor_kind::bytes:
    return each(base, {kind::opaque, 0, 0, item->content});
  case cbor_kind::floating:
    return each(base,
                value::real_bits(item->content.size() == 2
                                     ? reloco::detail::cbor_half_to_double(static_cast<std::uint16_t>(item->value))
                                 : item->content.size() == 4
                                     ? reloco::detail::cbor_single_to_double(static_cast<std::uint32_t>(item->value))
                                     : item->value));
  case cbor_kind::simple:
    return item->value == 20 || item->value == 21 ? each(base, value::boolean(item->value == 21))
                                                  : coap::code::bad_request;
  default:
    return coap::code::bad_request;
  }
}

} // namespace detail

/**
 * @brief Calls @p each for every value in @p in, which has the format @p format and was sent to @p base, until it
 * returns something else than `coap::code::changed`. Returns that, or `bad_request` for what cannot be read, or
 * `unsupported_content_format`. @p scratch has to hold the longest text or bytes in JSON. SenML records without a
 * value, which only name a path, give `kind::missing`. Whether a path belongs to @p base is for @p each to see.
 */
template <typename F>
[[nodiscard]] coap::code read_content(coap::content_format format, const path &base, span<const std::byte> in,
                                      span<std::byte> scratch, F &&each) noexcept {
  static_assert(std::is_nothrow_invocable_r_v<coap::code, F &, const path &, const value &>,
                "lwm2m::read_content: the function must be callable noexcept with a path and a value");
  return detail::read_values(format, base, in, scratch, detail::value_handler(each));
}

} // namespace reloco::lwm2m
