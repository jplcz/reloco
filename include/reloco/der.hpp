// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file der.hpp
 * @brief Reads ASN.1 in DER (X.690), the form of certificates, keys and signatures: no allocation, and views into the
 * input.
 *
 * @code
 * reloco::der::reader all(bytes);                          // SEQUENCE { r INTEGER, s INTEGER }
 * auto pair = all.enter(reloco::der::tag::sequence);       // result<reader>
 * auto r = pair->positive();                               // result<span<const std::byte>>: without leading zeros
 * auto s = pair->positive();
 * if (!pair->finish() || !all.finish()) ...                // nothing may follow
 * @endcode
 *
 * - DER has one way to write each value. Whatever is written in another, as BER allows, is `bad_message`: indefinite
 * and too long lengths, padded integers, a `true` that is not 0xFF. So two different inputs never read the same.
 * - An error leaves the reader where it was, so another type can be tried; or look first, with `next_is`.
 * - Tags have numbers up to 30, which is all that certificates and keys use.
 * - Nothing is recursive: how deep it goes is up to the program that calls `enter`.
 */

#include "array.hpp"
#include "civil_time.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::der {

/** @brief The first byte of a value: its class, whether it consists of others, and its number. */
enum class tag : std::uint8_t {
  boolean = 0x01,
  integer = 0x02,
  bit_string = 0x03,
  octet_string = 0x04,
  null = 0x05,
  object_identifier = 0x06,
  enumerated = 0x0A,
  utf8_string = 0x0C,
  numeric_string = 0x12,
  printable_string = 0x13,
  teletex_string = 0x14,
  ia5_string = 0x16,
  utc_time = 0x17,
  generalized_time = 0x18,
  visible_string = 0x1A,
  universal_string = 0x1C,
  bmp_string = 0x1E,
  sequence = 0x30,
  set = 0x31,
};
/** @brief `[number]` of a type: `constructed` if it is explicit, or stands for a sequence or a set. */
[[nodiscard]] constexpr tag context(unsigned number, bool constructed) noexcept {
  return static_cast<tag>(0x80U | (constructed ? 0x20U : 0U) | (number & 0x1FU));
}

struct RELOCO_POINTER value {
  tag kind{tag::null};
  span<const std::byte> content{};
  span<const std::byte> whole{}; ///< With the tag and the length.
};

/** @brief Bits, of which the first is the highest of the first byte. */
struct RELOCO_POINTER bit_string {
  span<const std::byte> bytes{};
  unsigned unused{0}; ///< So many at the end of the last byte are not part of it; they are 0.

  [[nodiscard]] constexpr std::size_t size() const noexcept { return bytes.size() * 8U - unused; }
  /** @brief Bit @p i; false beyond the end, as for the named bits of a certificate. */
  [[nodiscard]] constexpr bool test(std::size_t i) const noexcept {
    return i < size() && (std::to_integer<unsigned>(bytes[i / 8U]) >> (7U - i % 8U) & 1U) != 0;
  }
};

/** @brief Reads one value after the other; see the file comment. What it gives refers to the input, not to the reader.
 */
class RELOCO_POINTER reader {
public:
  constexpr reader() noexcept = default;
  explicit constexpr reader(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : rest_(in) {}

  [[nodiscard]] constexpr bool at_end() const noexcept { return rest_.empty(); }
  [[nodiscard]] constexpr bool next_is(tag t) const noexcept {
    return !rest_.empty() && std::to_integer<std::uint8_t>(rest_[0]) == static_cast<std::uint8_t>(t);
  }
  /** @brief `bad_message` unless everything was read. */
  [[nodiscard]] result<void> finish() const noexcept {
    return at_end() ? result<void>() : result<void>(reloco::unexpected(error::bad_message));
  }

  /** @brief Whatever comes next. `bad_message` at the end. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<value> next() noexcept {
    auto v = peek();
    if (v) {
      rest_ = rest_.subspan(v->whole.size());
    }
    return v;
  }
  /** @brief The next value, which has to be a @p t. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<value> next(tag t) noexcept {
    if (!next_is(t)) {
      return reloco::unexpected(error::bad_message);
    }
    return next();
  }
  /** @brief The next value if it is a @p t, for what is OPTIONAL. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<optional<value>> maybe(tag t) noexcept {
    if (!next_is(t)) {
      return optional<value>();
    }
    const auto v = next();
    if (!v) {
      return reloco::unexpected(v.error());
    }
    return optional<value>(*v);
  }
  /** @brief The next value, which has to be a @p t, to read what is in it. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<reader> enter(tag t) noexcept {
    const auto v = next(t);
    if (!v) {
      return reloco::unexpected(v.error());
    }
    return reader(v->content);
  }

  [[nodiscard]] result<bool> boolean() noexcept {
    return take<bool>(tag::boolean, [](span<const std::byte> c) noexcept -> optional<bool> {
      if (c.size() != 1 || (c[0] != std::byte{0} && c[0] != std::byte{0xFF})) {
        return nullopt;
      }
      return c[0] != std::byte{0};
    });
  }
  /** @brief A small number: a version, a length. `out_of_range` for one that needs more than 64 bits. */
  [[nodiscard]] result<std::int64_t> integer() noexcept {
    const auto v = peek(tag::integer);
    if (!v || !is_integer(v->content)) {
      return reloco::unexpected(error::bad_message);
    }
    if (v->content.size() > 8) {
      return reloco::unexpected(error::out_of_range);
    }
    std::uint64_t bits = (std::to_integer<unsigned>(v->content[0]) & 0x80U) != 0 ? ~std::uint64_t{0} : 0;
    for (const std::byte b : v->content) {
      bits = bits << 8U | std::to_integer<std::uint64_t>(b);
    }
    rest_ = rest_.subspan(v->whole.size());
    return static_cast<std::int64_t>(bits);
  }
  /** @brief A number that is not negative, however large, highest byte first and without zeros before it. 0 is empty.
   */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<span<const std::byte>> positive() noexcept {
    const auto v = peek(tag::integer);
    if (!v || !is_integer(v->content) || (std::to_integer<unsigned>(v->content[0]) & 0x80U) != 0) {
      return reloco::unexpected(error::bad_message);
    }
    rest_ = rest_.subspan(v->whole.size());
    return v->content.subspan(v->content[0] == std::byte{0} ? 1 : 0);
  }
  [[nodiscard]] RELOCO_LT_RETURN(input) result<bit_string> bits() noexcept {
    const auto v = peek(tag::bit_string);
    if (!v || v->content.empty()) {
      return reloco::unexpected(error::bad_message);
    }
    const auto unused = std::to_integer<unsigned>(v->content[0]);
    const span<const std::byte> bytes = v->content.subspan(1);
    if (unused > 7 || (bytes.empty() && unused != 0) ||
        (!bytes.empty() && (std::to_integer<unsigned>(bytes[bytes.size() - 1U]) & ((1U << unused) - 1U)) != 0)) {
      return reloco::unexpected(error::bad_message);
    }
    rest_ = rest_.subspan(v->whole.size());
    return bit_string{bytes, unused};
  }
  [[nodiscard]] RELOCO_LT_RETURN(input) result<span<const std::byte>> octets() noexcept {
    const auto v = next(tag::octet_string);
    if (!v) {
      return reloco::unexpected(v.error());
    }
    return v->content;
  }
  /** @brief An object identifier, as its bytes: compare it with `is_oid`. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<span<const std::byte>> oid() noexcept {
    const auto v = peek(tag::object_identifier);
    if (!v || !is_oid_content(v->content)) {
      return reloco::unexpected(error::bad_message);
    }
    rest_ = rest_.subspan(v->whole.size());
    return v->content;
  }
  [[nodiscard]] result<void> null() noexcept {
    const auto v = peek(tag::null);
    if (!v || !v->content.empty()) {
      return reloco::unexpected(error::bad_message);
    }
    rest_ = rest_.subspan(v->whole.size());
    return {};
  }
  /** @brief A UTCTime (the years 1950 to 2049) or a GeneralizedTime, in the form of RFC 5280: to the second, and `Z`.
   */
  [[nodiscard]] result<civil_time> time() noexcept {
    const bool brief = next_is(tag::utc_time);
    const auto v = peek(brief ? tag::utc_time : tag::generalized_time);
    if (!v) {
      return reloco::unexpected(v.error());
    }
    const span<const std::byte> c = v->content;
    const std::size_t century = brief ? 0 : 2;
    if (c.size() != century + 13U || c[c.size() - 1U] != std::byte{'Z'}) {
      return reloco::unexpected(error::bad_message);
    }
    array<unsigned, 7> parts{};
    for (std::size_t i = 0; i < century / 2U + 6U; ++i) {
      const unsigned high = std::to_integer<unsigned>(c[2 * i]) - '0';
      const unsigned low = std::to_integer<unsigned>(c[2 * i + 1U]) - '0';
      if (high > 9 || low > 9) {
        return reloco::unexpected(error::bad_message);
      }
      parts[i + (brief ? 1U : 0U)] = high * 10U + low;
    }
    if (brief) {
      parts[0] = parts[1] >= 50 ? 19 : 20;
    }
    const auto t = civil_time::from_parts(static_cast<int>(parts[0] * 100U + parts[1]), parts[2], parts[3], parts[4],
                                          parts[5], parts[6]);
    if (!t) {
      return reloco::unexpected(error::bad_message);
    }
    rest_ = rest_.subspan(v->whole.size());
    return *t;
  }

private:
  template <typename T, typename F> [[nodiscard]] result<T> take(tag t, F read) noexcept {
    const auto v = peek(t);
    if (v) {
      if (const optional<T> got = read(v->content); got.has_value()) {
        rest_ = rest_.subspan(v->whole.size());
        return *got;
      }
    }
    return reloco::unexpected(error::bad_message);
  }
  [[nodiscard]] RELOCO_LT_RETURN(input) result<value> peek(tag t) const noexcept {
    if (!next_is(t)) {
      return reloco::unexpected(error::bad_message);
    }
    return peek();
  }
  [[nodiscard]] RELOCO_LT_RETURN(input) result<value> peek() const noexcept {
    if (rest_.size() < 2) {
      return reloco::unexpected(error::bad_message);
    }
    const auto first = std::to_integer<unsigned>(rest_[0]);
    std::size_t size = std::to_integer<std::size_t>(rest_[1]);
    std::size_t head = 2;
    if ((first & 0x1FU) == 0x1FU) { // a number above 30 follows
      return reloco::unexpected(error::bad_message);
    }
    if (size >= 0x80) {
      const std::size_t n = size & 0x7FU;
      if (n == 0 || n > 4 || n > sizeof(std::size_t) || rest_.size() - head < n || rest_[head] == std::byte{0}) {
        return reloco::unexpected(error::bad_message);
      }
      size = 0;
      for (std::size_t i = 0; i < n; ++i) {
        size = size << 8U | std::to_integer<std::size_t>(rest_[head + i]);
      }
      head += n;
      if (size < 0x80) {
        return reloco::unexpected(error::bad_message);
      }
    }
    if (size > rest_.size() - head) {
      return reloco::unexpected(error::bad_message);
    }
    return value{static_cast<tag>(first), rest_.subspan(head, size), rest_.first(head + size)};
  }
  /** @brief Not empty, and as short as can be. */
  [[nodiscard]] static constexpr bool is_integer(span<const std::byte> c) noexcept {
    if (c.size() < 2) {
      return !c.empty();
    }
    const unsigned sign = std::to_integer<unsigned>(c[1]) >> 7U;
    return c[0] != (sign != 0 ? std::byte{0xFF} : std::byte{0});
  }
  /** @brief Numbers of 7 bits a byte, none with zeros before it, and the last one complete. */
  [[nodiscard]] static constexpr bool is_oid_content(span<const std::byte> c) noexcept {
    bool begins = true;
    for (const std::byte b : c) {
      if (begins && b == std::byte{0x80}) {
        return false;
      }
      begins = (std::to_integer<unsigned>(b) & 0x80U) == 0;
    }
    return !c.empty() && begins;
  }

  span<const std::byte> rest_ RELOCO_LT(input){};
};

/** @brief Whether @p oid is the one with the content @p known: `array<std::uint8_t, 3>{0x55, 0x1D, 0x11}`
 * for 2.5.29.17. */
template <std::size_t N>
[[nodiscard]] constexpr bool is_oid(span<const std::byte> oid, const array<std::uint8_t, N> &known) noexcept {
  if (oid.size() != N) {
    return false;
  }
  for (std::size_t i = 0; i < N; ++i) {
    if (std::to_integer<std::uint8_t>(oid[i]) != known[i]) {
      return false;
    }
  }
  return true;
}

namespace detail {
template <std::size_t Half>
[[nodiscard]] result<array<std::byte, 2 * Half>> read_ecdsa(span<const std::byte> in) noexcept {
  reader all(in);
  auto pair = all.enter(tag::sequence);
  if (!pair || !all.at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  array<std::byte, 2 * Half> out{};
  for (std::size_t half = 0; half < 2; ++half) {
    const auto v = pair->positive();
    if (!v || v->size() > Half) {
      return reloco::unexpected(error::bad_message);
    }
    out.as_span().subspan(half * Half + (Half - v->size()), v->size()).copy_from(*v);
  }
  if (!pair->at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  return out;
}
template <std::size_t Half>
[[nodiscard]] result<std::size_t> write_ecdsa(const array<std::byte, 2 * Half> &signature,
                                              span<std::byte> out) noexcept {
  static_assert(Half <= 48, "a longer one has a longer length");
  array<std::byte, 2 * Half + 8> made{};
  std::size_t at = 2;
  for (std::size_t half = 0; half < 2; ++half) {
    span<const std::byte> v = signature.as_span().subspan(half * Half, Half);
    while (v.size() > 1 && v[0] == std::byte{0}) {
      v = v.subspan(1);
    }
    const std::size_t zero = (std::to_integer<unsigned>(v[0]) & 0x80U) != 0 ? 1 : 0; // or else it were negative
    made[at] = static_cast<std::byte>(tag::integer);
    made[at + 1U] = static_cast<std::byte>(v.size() + zero);
    made.as_span().subspan(at + 2U + zero, v.size()).copy_from(v);
    at += 2U + zero + v.size();
  }
  made[0] = static_cast<std::byte>(tag::sequence);
  made[1] = static_cast<std::byte>(at - 2U);
  if (at > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  out.first(at).copy_from(made.as_span().first(at));
  return at;
}
} // namespace detail

/**
 * @brief The 64 bytes of an ECDSA signature with P-256, as `signature.hpp` takes them, from the DER that X.509, TLS and
 * most tools use: `SEQUENCE { r INTEGER, s INTEGER }`.
 */
[[nodiscard]] inline result<array<std::byte, 64>> read_ecdsa_p256(span<const std::byte> in) noexcept {
  return detail::read_ecdsa<32>(in);
}
/** @brief The same for `ecdsa_p384_verifier`. */
[[nodiscard]] inline result<array<std::byte, 96>> read_ecdsa_p384(span<const std::byte> in) noexcept {
  return detail::read_ecdsa<48>(in);
}

/** @brief The other way: writes @p signature as DER into @p out, which takes up to 72 bytes, or 104 for P-384, and
 * gives how many. */
[[nodiscard]] inline result<std::size_t> write_ecdsa_p256(const array<std::byte, 64> &signature,
                                                          span<std::byte> out) noexcept {
  return detail::write_ecdsa<32>(signature, out);
}
[[nodiscard]] inline result<std::size_t> write_ecdsa_p384(const array<std::byte, 96> &signature,
                                                          span<std::byte> out) noexcept {
  return detail::write_ecdsa<48>(signature, out);
}

} // namespace reloco::der
