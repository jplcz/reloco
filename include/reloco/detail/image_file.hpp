// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// What ihex.hpp, srecord.hpp and uf2.hpp have in common: pieces of an image, and records of hexadecimal digits.

#include "../array.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "assert.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief Bytes of an image, and where they belong. */
struct RELOCO_POINTER image_piece {
  std::uint32_t address{0};
  span<const std::byte> data{};
};

/** @brief What a reader of an image file made of some of its text. */
struct RELOCO_POINTER image_read_step {
  std::size_t consumed{0};       ///< Go on after these.
  optional<image_piece> piece{}; ///< Until the next call.
};
/** @brief What a writer of an image file made of some of the data. */
struct RELOCO_POINTER image_write_step {
  std::size_t consumed{0}; ///< Go on after these, with an address that is higher by as much.
  string_view text{};      ///< Until the next call.
};

namespace detail {

[[nodiscard]] constexpr bool is_image_space(std::byte b) noexcept {
  return b == std::byte{' '} || b == std::byte{'\t'} || b == std::byte{'\r'} || b == std::byte{'\n'};
}

/** @brief Two digits for each byte, of which the first says how many follow, and the last makes the sum right. */
class hex_record {
public:
  static constexpr std::size_t max_bytes = 260; // with a count of 255, Intel HEX has four more, and the sum

  /** @brief Begins a record that has @p more bytes than its first one says. */
  constexpr void begin(std::size_t more) noexcept {
    more_ = more;
    size_ = 0;
    has_high_ = false;
  }
  /** @brief Takes a digit; whether it is one. */
  [[nodiscard]] constexpr bool put(std::byte b) noexcept {
    const auto c = std::to_integer<unsigned>(b);
    const unsigned value = c - '0' <= 9U ? c - '0' : (c | 0x20U) - 'a' <= 5U ? (c | 0x20U) - 'a' + 10U : 16U;
    if (value == 16U) {
      return false;
    }
    if (has_high_) {
      bytes_[size_] = static_cast<std::byte>(unsigned{high_} << 4U | value);
      ++size_;
    }
    high_ = static_cast<std::uint8_t>(value);
    has_high_ = !has_high_;
    return true;
  }
  [[nodiscard]] constexpr bool is_whole() const noexcept {
    return size_ != 0 && size_ == std::to_integer<std::size_t>(bytes_[0]) + more_;
  }
  /** @brief The sum of all bytes. */
  [[nodiscard]] constexpr std::uint8_t sum() const noexcept {
    unsigned s = 0;
    for (std::size_t i = 0; i < size_; ++i) {
      s += std::to_integer<unsigned>(bytes_[i]);
    }
    return static_cast<std::uint8_t>(s & 0xFFU);
  }
  [[nodiscard]] constexpr span<const std::byte> bytes() const noexcept RELOCO_LIFETIMEBOUND {
    return bytes_.as_span().first(size_);
  }
  /** @brief The number in @p n bytes from @p at on, the highest first. */
  [[nodiscard]] constexpr std::uint32_t number(std::size_t at, std::size_t n) const noexcept {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < n; ++i) {
      v = v << 8U | std::to_integer<std::uint32_t>(bytes_[at + i]);
    }
    return v;
  }

private:
  array<std::byte, max_bytes> bytes_{};
  std::size_t size_{0};
  std::size_t more_{0};
  std::uint8_t high_{0};
  bool has_high_{false};
};

/** @brief Lines of such records, written into itself. */
template <std::size_t Capacity> class hex_lines {
public:
  constexpr void clear() noexcept { size_ = 0; }
  constexpr void put(char c) noexcept {
    text_[size_] = c;
    ++size_;
  }
  /** @brief The lower 8 bits of @p b, which count for the sum. */
  constexpr void put_byte(std::uint32_t b) noexcept {
    constexpr string_view digits = "0123456789ABCDEF";
    put(digits[b >> 4U & 15U]);
    put(digits[b & 15U]);
    sum_ = sum_ + (b & 0xFFU);
  }
  /** @brief The lowest @p n bytes of @p v, the highest of them first. */
  constexpr void put_number(std::uint32_t v, std::size_t n) noexcept {
    for (std::size_t i = n; i != 0; --i) {
      put_byte(v >> (8U * (i - 1U)));
    }
  }
  constexpr void put_bytes(span<const std::byte> bytes) noexcept {
    for (const std::byte b : bytes) {
      put_byte(std::to_integer<std::uint32_t>(b));
    }
  }
  /** @brief The sum of the bytes since this was called before. */
  [[nodiscard]] constexpr std::uint32_t take_sum() noexcept {
    const std::uint32_t s = sum_ & 0xFFU;
    sum_ = 0;
    return s;
  }
  [[nodiscard]] constexpr string_view text() const noexcept RELOCO_LIFETIMEBOUND {
    return string_view(text_.as_span().first(size_));
  }

private:
  array<char, Capacity> text_{};
  std::size_t size_{0};
  std::uint32_t sum_{0};
};

} // namespace detail

} // namespace reloco
