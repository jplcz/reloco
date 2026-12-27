// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file uuid.hpp
 * @brief Universally unique identifiers (RFC 9562): reading, writing and making them.
 *
 * @code
 * constexpr auto esp = reloco::uuid::literal("c12a7328-f81f-11d2-ba4b-00a0c93ec93b");   // checked by the compiler
 * auto id = reloco::uuid::parse(text);                         // result<uuid>; also with braces or "urn:uuid:"
 * auto text = id->to_chars();                                  // array<char, 36>, lower case
 *
 * auto random = reloco::uuid::from_random(bytes);              // version 4, from 16 random bytes
 * auto sorted = reloco::uuid::from_time(unix_ms, bytes);       // version 7: later ones compare greater
 * auto named = reloco::uuid::from_name(reloco::uuid_namespace::dns, name);  // version 5: the same for the same name
 * @endcode
 *
 * The caller provides the random bytes, since where good ones come from depends on the machine (`posix/entropy.hpp`, or
 * structo's `hw_rng`). If others must not guess the identifiers, the bytes must be from a secure generator.
 *
 * The bytes are in the order of the text. Microsoft's GUIDs, in EFI, GPT partition tables and COM, store the first
 * three groups in little-endian order instead: `from_guid_bytes` and `to_guid_bytes` convert.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "from_str.hpp"
#include "hash.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief 128 bits that name something; all zero unless given. */
class uuid {
public:
  static constexpr std::size_t text_size = 36;

  constexpr uuid() noexcept = default;
  constexpr explicit uuid(const array<std::uint8_t, 16> &bytes) noexcept : bytes_(bytes) {}

  /** @brief All bits set. */
  [[nodiscard]] static constexpr uuid max() noexcept {
    uuid out;
    for (std::uint8_t &b : out.bytes_) {
      b = 0xFF;
    }
    return out;
  }

  /** @brief Reads `xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx` in either case, alone, in braces, or after `urn:uuid:`;
   * `invalid_argument` for anything else. */
  [[nodiscard]] static result<uuid> parse(string_view text) noexcept {
    uuid out;
    if (!out.read(text)) {
      return reloco::unexpected(error::invalid_argument);
    }
    return out;
  }

  /** @brief `parse` for text in the program, which must be right: in a constant expression, the compiler checks it. */
  [[nodiscard]] static constexpr uuid literal(string_view text) noexcept {
    uuid out;
    const bool good = out.read(text);
    RELOCO_ASSERT(good, "uuid::literal: not a UUID");
    return out;
  }

  /** @brief Version 4: @p random, but for the 6 bits that say so. */
  [[nodiscard]] static constexpr uuid from_random(const array<std::byte, 16> &random) noexcept {
    uuid out;
    for (std::size_t i = 0; i < 16; ++i) {
      out.bytes_[i] = std::to_integer<std::uint8_t>(random[i]);
    }
    out.mark(4);
    return out;
  }

  /** @brief Version 7: the milliseconds since 1970, of which 48 bits count, and then @p random. Those made in the same
   * millisecond are in no particular order. */
  [[nodiscard]] static constexpr uuid from_time(std::uint64_t unix_ms, const array<std::byte, 10> &random) noexcept {
    uuid out;
    for (std::size_t i = 0; i < 6; ++i) {
      out.bytes_[i] = static_cast<std::uint8_t>(unix_ms >> (40U - 8U * i) & 0xFFU);
    }
    for (std::size_t i = 0; i < 10; ++i) {
      out.bytes_[6 + i] = std::to_integer<std::uint8_t>(random[i]);
    }
    out.mark(7);
    return out;
  }

  /** @brief Version 5: from the SHA-1 of @p space and @p name, so the same two always give the same. Fails only if the
   * crypto library refuses SHA-1 (`digest.hpp`). */
  [[nodiscard]] static result<uuid> from_name(const uuid &space, string_view name) noexcept {
    sha1_hasher h;
    h.update(space.bytes_.as_span().as_bytes());
    h.update(name.as_bytes());
    const result<sha1_digest> hash = h.finish();
    if (!hash) {
      return reloco::unexpected(hash.error());
    }
    uuid out;
    for (std::size_t i = 0; i < 16; ++i) {
      out.bytes_[i] = std::to_integer<std::uint8_t>((*hash)[i]);
    }
    out.mark(5);
    return out;
  }

  /** @brief From the bytes of a GUID as Microsoft stores it. */
  [[nodiscard]] static constexpr uuid from_guid_bytes(const array<std::uint8_t, 16> &guid) noexcept {
    return uuid(swapped(guid));
  }
  /** @brief The bytes of a GUID as Microsoft stores it. */
  [[nodiscard]] constexpr array<std::uint8_t, 16> to_guid_bytes() const noexcept { return swapped(bytes_); }

  /** @brief In the order of the text. */
  [[nodiscard]] constexpr const array<std::uint8_t, 16> &bytes() const & noexcept RELOCO_LIFETIMEBOUND {
    return bytes_;
  }
  const array<std::uint8_t, 16> &bytes() const && = delete;

  /** @brief The text, in lower case, without a zero at the end. */
  [[nodiscard]] constexpr array<char, text_size> to_chars() const noexcept {
    constexpr string_view digits("0123456789abcdef");
    array<char, text_size> out{};
    std::size_t at = 0;
    for (std::size_t i = 0; i < 16; ++i) {
      if (dash_before(i)) {
        out[at] = '-';
        ++at;
      }
      out[at] = digits[bytes_[i] >> 4U];
      out[at + 1U] = digits[bytes_[i] & 15U];
      at += 2U;
    }
    return out;
  }

  /** @brief How it was made, 1 to 8; without meaning unless `is_standard`. */
  [[nodiscard]] constexpr unsigned version() const noexcept { return bytes_[6] >> 4U; }
  /** @brief Of the variant that RFC 9562 describes, as nearly all are. */
  [[nodiscard]] constexpr bool is_standard() const noexcept { return (bytes_[8] & 0xC0U) == 0x80U; }
  [[nodiscard]] constexpr bool is_nil() const noexcept { return *this == uuid(); }

  [[nodiscard]] friend constexpr bool operator==(const uuid &a, const uuid &b) noexcept { return compare(a, b) == 0; }
  [[nodiscard]] friend constexpr bool operator!=(const uuid &a, const uuid &b) noexcept { return compare(a, b) != 0; }
  /** @brief The order of the text. */
  [[nodiscard]] friend constexpr bool operator<(const uuid &a, const uuid &b) noexcept { return compare(a, b) < 0; }
  [[nodiscard]] friend constexpr bool operator>(const uuid &a, const uuid &b) noexcept { return compare(a, b) > 0; }
  [[nodiscard]] friend constexpr bool operator<=(const uuid &a, const uuid &b) noexcept { return compare(a, b) <= 0; }
  [[nodiscard]] friend constexpr bool operator>=(const uuid &a, const uuid &b) noexcept { return compare(a, b) >= 0; }

private:
  /** @brief `parse`, without a `result`, which constant expressions cannot have in C++17. */
  [[nodiscard]] constexpr bool read(string_view text) noexcept {
    constexpr string_view urn("urn:uuid:");
    if (text.size() == text_size + 2U && text[0] == '{' && text[text.size() - 1U] == '}') {
      text = text.substr(1, text_size);
    } else if (text.size() == urn.size() + text_size) {
      for (std::size_t i = 0; i < urn.size(); ++i) {
        const char c = text[i];
        if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) != urn[i]) {
          return false;
        }
      }
      text = text.substr(urn.size(), text_size);
    }
    if (text.size() != text_size) {
      return false;
    }
    std::size_t at = 0;
    for (std::size_t i = 0; i < 16; ++i) {
      if (dash_before(i)) {
        if (text[at] != '-') {
          return false;
        }
        ++at;
      }
      const unsigned high = digit(text[at]);
      const unsigned low = digit(text[at + 1U]);
      if (high > 15U || low > 15U) {
        return false;
      }
      bytes_[i] = static_cast<std::uint8_t>(high << 4U | low);
      at += 2U;
    }
    return true;
  }
  [[nodiscard]] static constexpr int compare(const uuid &a, const uuid &b) noexcept {
    for (std::size_t i = 0; i < 16; ++i) {
      if (a.bytes_[i] != b.bytes_[i]) {
        return a.bytes_[i] < b.bytes_[i] ? -1 : 1;
      }
    }
    return 0;
  }
  [[nodiscard]] static constexpr bool dash_before(std::size_t byte) noexcept {
    return byte == 4 || byte == 6 || byte == 8 || byte == 10;
  }
  [[nodiscard]] static constexpr unsigned digit(char c) noexcept {
    return c >= '0' && c <= '9'   ? static_cast<unsigned>(c - '0')
           : c >= 'a' && c <= 'f' ? static_cast<unsigned>(c - 'a') + 10U
           : c >= 'A' && c <= 'F' ? static_cast<unsigned>(c - 'A') + 10U
                                  : 16U;
  }
  [[nodiscard]] static constexpr array<std::uint8_t, 16> swapped(const array<std::uint8_t, 16> &from) noexcept {
    constexpr array<std::uint8_t, 16> order{3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
    array<std::uint8_t, 16> out{};
    for (std::size_t i = 0; i < 16; ++i) {
      out[i] = from[order[i]];
    }
    return out;
  }
  constexpr void mark(unsigned version) noexcept {
    bytes_[6] = static_cast<std::uint8_t>((bytes_[6] & 0x0FU) | version << 4U);
    bytes_[8] = static_cast<std::uint8_t>((bytes_[8] & 0x3FU) | 0x80U);
  }

  array<std::uint8_t, 16> bytes_{};
};

/** @brief The namespaces of RFC 9562 for `uuid::from_name`. */
namespace uuid_namespace {
inline constexpr uuid dns = uuid::literal("6ba7b810-9dad-11d1-80b4-00c04fd430c8");
inline constexpr uuid url = uuid::literal("6ba7b811-9dad-11d1-80b4-00c04fd430c8");
inline constexpr uuid oid = uuid::literal("6ba7b812-9dad-11d1-80b4-00c04fd430c8");
inline constexpr uuid x500 = uuid::literal("6ba7b814-9dad-11d1-80b4-00c04fd430c8");
} // namespace uuid_namespace

template <> struct from_str_traits<uuid> {
  static result<uuid> parse(string_view text) noexcept { return uuid::parse(text); }
};

template <> struct hash_traits<uuid> {
  template <typename H> static constexpr void hash(H &hasher, const uuid &value) noexcept {
    hash_value(hasher, value.bytes());
  }
};

} // namespace reloco
